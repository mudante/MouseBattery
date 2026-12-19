// Xbox controllers: battery through Windows.Gaming.Input.

#include <windows.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Devices.Power.h>
#include <winrt/Windows.Gaming.Input.h>
#include <winrt/Windows.System.Power.h>

#include <algorithm>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "decode.h"
#include "winutil.h"
#include "xbox.h"

#pragma comment(lib, "windowsapp.lib")

namespace
{
namespace wgi = winrt::Windows::Gaming::Input;
constexpr wchar_t kPrefix[] = L"xbox:";
constexpr DWORD kCheckMs = 30'000;      // levels: controllers don't announce changes
constexpr DWORD kFirstListMs = 2'000;   // the controller list fills in shortly after first use
constexpr DWORD kAfterChangeMs = 300;   // let the list catch up with an added/removed event

// Short stable id from the controller's NonRoamableId (a long string with odd characters).
std::wstring IdFor(const winrt::hstring& nonRoamableId)
{
    uint32_t h = 2166136261u; // FNV-1a
    for (wchar_t c : nonRoamableId)
    {
        h ^= static_cast<uint32_t>(c);
        h *= 16777619u;
    }
    wchar_t b[16];
    swprintf_s(b, L"%08x", h);
    return kPrefix + std::wstring(b);
}

bool SameLevel(const BatteryReading& a, const BatteryReading& b)
{
    return a.percent == b.percent && a.charging == b.charging && a.full == b.full;
}

class XboxSource : public BatterySource
{
public:
    XboxSource(EventFn onEvent, LogFn log) : onEvent_(std::move(onEvent)), log_(std::move(log))
    {
        thread_ = std::thread([this] { Run(); });
    }
    ~XboxSource() override
    {
        SetEvent(stop_.get());
        if (thread_.joinable()) thread_.join();
    }

    const wchar_t* Prefix() const override { return kPrefix; }

    std::vector<BatteryReading> Scan(const LogFn&) override
    {
        WaitForSingleObject(ready_.get(), kFirstListMs + 2'000); // right after start: wait for the first read
        std::lock_guard lock(mutex_);
        return current_;
    }

    void Rescan() override { SetEvent(wake_.get()); }

    // Controllers send raw input under their own vendor/product id (e.g. 045E/0B12 on the
    // Xbox Wireless Adapter). Two identical controllers can't be told apart: then nothing.
    std::wstring IdForInput(unsigned short vid, unsigned short pid) const override
    {
        std::wstring found;
        std::lock_guard lock(mutex_);
        for (const auto& c : hardware_)
        {
            if (c.vid != vid || c.pid != pid) continue;
            if (!found.empty() && found != c.id) return {};
            found = c.id;
        }
        return found;
    }

private:
    struct Hardware
    {
        unsigned short vid;
        unsigned short pid;
        std::wstring id;
    };

    void Run()
    {
        try { winrt::init_apartment(winrt::apartment_type::multi_threaded); } catch (...) {}
        {
            // Windows reports controllers being switched on or off right away.
            wgi::RawGameController::RawGameControllerAdded_revoker added;
            wgi::RawGameController::RawGameControllerRemoved_revoker removed;
            try
            {
                HANDLE wake = wake_.get();
                added = wgi::RawGameController::RawGameControllerAdded(
                    winrt::auto_revoke, [wake](auto&&, auto&&) { SetEvent(wake); });
                removed = wgi::RawGameController::RawGameControllerRemoved(
                    winrt::auto_revoke, [wake](auto&&, auto&&) { SetEvent(wake); });
                (void)wgi::RawGameController::RawGameControllers();
            }
            catch (...)
            {
                if (log_) log_(L"Xbox: Windows.Gaming.Input not available");
            }

            DWORD wait = kFirstListMs;
            for (;;)
            {
                HANDLE handles[] = {stop_.get(), wake_.get()};
                DWORD w = WaitForMultipleObjects(2, handles, FALSE, wait);
                if (w == WAIT_OBJECT_0) break;
                if (w == WAIT_OBJECT_0 + 1 && WaitForSingleObject(stop_.get(), kAfterChangeMs) == WAIT_OBJECT_0) break;
                Check();
                SetEvent(ready_.get());
                wait = kCheckMs;
            }
        }
        winrt::uninit_apartment();
    }

    // Reads all controllers and reports what changed since the last read.
    void Check()
    {
        std::vector<BatteryReading> now;
        std::vector<Hardware> hardware;
        try
        {
            for (const auto& c : wgi::RawGameController::RawGameControllers())
            {
                auto report = c.TryGetBatteryReport();
                if (!report) continue;
                auto rem = report.RemainingCapacityInMilliwattHours();
                auto full = report.FullChargeCapacityInMilliwattHours();
                BatteryReading r;
                if (!xbox::ToReading(static_cast<xbox::Status>(report.Status()), rem ? rem.Value() : -1,
                                     full ? full.Value() : -1, r))
                    continue;
                r.id = IdFor(c.NonRoamableId());
                r.name = c.HardwareVendorId() == 0x045E ? std::wstring(L"Xbox Controller") : std::wstring(c.DisplayName());
                if (std::none_of(now.begin(), now.end(), [&](const BatteryReading& e) { return e.id == r.id; }))
                {
                    now.push_back(r);
                    hardware.push_back({c.HardwareVendorId(), c.HardwareProductId(), r.id});
                }
            }
        }
        catch (...)
        {
            return; // keep the last state; try again next time
        }

        std::vector<BatteryReading> before;
        {
            std::lock_guard lock(mutex_);
            before = current_;
            current_ = now;
            hardware_ = hardware;
        }
        for (const auto& r : now)
        {
            auto old = std::find_if(before.begin(), before.end(), [&](const BatteryReading& b) { return b.id == r.id; });
            if (old != before.end() && SameLevel(*old, r)) continue;
            if (log_) log_(L"Event: " + r.name + L" battery ~" + std::to_wstring(r.percent) + L"%");
            onEvent_({SourceEvent::Battery, r.id, r});
        }
        for (const auto& b : before)
        {
            if (std::any_of(now.begin(), now.end(), [&](const BatteryReading& r) { return r.id == b.id; })) continue;
            if (log_) log_(L"Event: " + b.name + L" disconnected");
            onEvent_({SourceEvent::Disconnected, b.id, {}});
        }
    }

    EventFn onEvent_;
    LogFn log_;
    UniqueHandle stop_ = MakeEvent(true);
    UniqueHandle wake_ = MakeEvent(false);
    UniqueHandle ready_ = MakeEvent(true);
    mutable std::mutex mutex_;
    std::vector<BatteryReading> current_;
    std::vector<Hardware> hardware_;
    std::thread thread_; // last: starts after everything above is ready
};
} // namespace

std::shared_ptr<BatterySource> MakeXboxSource(EventFn onEvent, LogFn log)
{
    return std::make_shared<XboxSource>(std::move(onEvent), std::move(log));
}
