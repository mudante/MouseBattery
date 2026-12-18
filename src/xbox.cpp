// Xbox controllers: battery through XInput and Windows.Gaming.Input.

#include <windows.h>
#include <Xinput.h>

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
#include "xbox.h"

#pragma comment(lib, "xinput.lib")
#pragma comment(lib, "windowsapp.lib")

namespace
{
namespace wgi = winrt::Windows::Gaming::Input;
namespace power = winrt::Windows::Devices::Power;

std::wstring Hex4(unsigned v)
{
    wchar_t b[8];
    swprintf_s(b, L"%04X", v);
    return b;
}

const wchar_t* BatteryTypeName(BYTE t)
{
    switch (t)
    {
    case BATTERY_TYPE_DISCONNECTED: return L"disconnected";
    case BATTERY_TYPE_WIRED: return L"wired (no battery)";
    case BATTERY_TYPE_ALKALINE: return L"alkaline (AA)";
    case BATTERY_TYPE_NIMH: return L"NiMH (rechargeable)";
    case BATTERY_TYPE_UNKNOWN: return L"unknown";
    default: return L"?";
    }
}

const wchar_t* BatteryLevelName(BYTE l)
{
    switch (l)
    {
    case BATTERY_LEVEL_EMPTY: return L"empty";
    case BATTERY_LEVEL_LOW: return L"low";
    case BATTERY_LEVEL_MEDIUM: return L"medium";
    case BATTERY_LEVEL_FULL: return L"full";
    default: return L"?";
    }
}

std::wstring Opt(const winrt::Windows::Foundation::IReference<int32_t>& v)
{
    return v ? std::to_wstring(v.Value()) : L"(none)";
}

const wchar_t* StatusName(winrt::Windows::System::Power::BatteryStatus s)
{
    using winrt::Windows::System::Power::BatteryStatus;
    switch (s)
    {
    case BatteryStatus::NotPresent: return L"not present";
    case BatteryStatus::Discharging: return L"discharging";
    case BatteryStatus::Idle: return L"idle";
    case BatteryStatus::Charging: return L"charging";
    default: return L"?";
    }
}

void LogReport(const power::BatteryReport& r, const LogFn& log)
{
    if (!r)
    {
        log(L"      battery report: none");
        return;
    }
    log(L"      battery report: status " + std::wstring(StatusName(r.Status())) + L", remaining " +
        Opt(r.RemainingCapacityInMilliwattHours()) + L" mWh, full " + Opt(r.FullChargeCapacityInMilliwattHours()) +
        L" mWh, design " + Opt(r.DesignCapacityInMilliwattHours()) + L" mWh, rate " +
        Opt(r.ChargeRateInMilliwatts()) + L" mW");
    auto rem = r.RemainingCapacityInMilliwattHours();
    auto full = r.FullChargeCapacityInMilliwattHours();
    if (rem && full && full.Value() > 0)
        log(L"      -> " + std::to_wstring(rem.Value() * 100 / full.Value()) + L" %");
}

void ProbeXInput(const LogFn& log)
{
    log(L"XInput:");
    for (DWORD i = 0; i < XUSER_MAX_COUNT; ++i)
    {
        XINPUT_STATE st{};
        DWORD res = XInputGetState(i, &st);
        if (res != ERROR_SUCCESS)
        {
            log(L"  slot " + std::to_wstring(i) + L": not connected");
            continue;
        }
        XINPUT_CAPABILITIES caps{};
        XInputGetCapabilities(i, 0, &caps);
        log(L"  slot " + std::to_wstring(i) + L": connected, type " + std::to_wstring(caps.Type) + L" subtype " +
            std::to_wstring(caps.SubType) + L", flags 0x" + Hex4(caps.Flags) +
            ((caps.Flags & XINPUT_CAPS_WIRELESS) ? L" (wireless)" : L""));
        for (BYTE devType : {static_cast<BYTE>(BATTERY_DEVTYPE_GAMEPAD), static_cast<BYTE>(BATTERY_DEVTYPE_HEADSET)})
        {
            XINPUT_BATTERY_INFORMATION bi{};
            DWORD br = XInputGetBatteryInformation(i, devType, &bi);
            log(std::wstring(L"    battery (") + (devType == BATTERY_DEVTYPE_GAMEPAD ? L"gamepad" : L"headset") +
                L"): " +
                (br == ERROR_SUCCESS ? std::wstring(BatteryTypeName(bi.BatteryType)) + L", level " +
                                           BatteryLevelName(bi.BatteryLevel) + L" (" +
                                           std::to_wstring(bi.BatteryLevel) + L")"
                                     : L"error " + std::to_wstring(br)));
        }
    }
}

void ProbeWgi(const LogFn& log)
{
    log(L"Windows.Gaming.Input:");
    try
    {
        // The lists fill in shortly after first use: touch them, wait, then read.
        (void)wgi::RawGameController::RawGameControllers();
        (void)wgi::Gamepad::Gamepads();
        Sleep(2000);

        auto raws = wgi::RawGameController::RawGameControllers();
        log(L"  raw game controllers: " + std::to_wstring(raws.Size()));
        for (const auto& c : raws)
        {
            log(L"    \"" + std::wstring(c.DisplayName()) + L"\" VID " + Hex4(c.HardwareVendorId()) + L" PID " +
                Hex4(c.HardwareProductId()) + (c.IsWireless() ? L", wireless" : L", wired"));
            log(L"      id: " + std::wstring(c.NonRoamableId()));
            try { LogReport(c.TryGetBatteryReport(), log); }
            catch (const winrt::hresult_error& e) { log(L"      battery report failed: " + std::wstring(e.message())); }
        }

        auto pads = wgi::Gamepad::Gamepads();
        log(L"  gamepads: " + std::to_wstring(pads.Size()));
        for (const auto& p : pads)
        {
            log(std::wstring(L"    gamepad") + (p.IsWireless() ? L", wireless" : L", wired"));
            try { LogReport(p.TryGetBatteryReport(), log); }
            catch (const winrt::hresult_error& e) { log(L"      battery report failed: " + std::wstring(e.message())); }
        }
    }
    catch (const winrt::hresult_error& e)
    {
        log(L"  failed: " + std::wstring(e.message()));
    }
}
} // namespace

void ProbeControllers(const LogFn& log)
{
    try { winrt::init_apartment(winrt::apartment_type::multi_threaded); } catch (...) {}
    ProbeXInput(log);
    ProbeWgi(log);
}

// ---------- source ----------

namespace
{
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
        SetEvent(stop_);
        if (thread_.joinable()) thread_.join();
        CloseHandle(stop_);
        CloseHandle(wake_);
        CloseHandle(ready_);
    }

    const wchar_t* Prefix() const override { return kPrefix; }

    std::vector<BatteryReading> Scan(const LogFn&) override
    {
        WaitForSingleObject(ready_, kFirstListMs + 2'000); // right after start: wait for the first read
        std::lock_guard lock(mutex_);
        return current_;
    }

    void Rescan() override { SetEvent(wake_); }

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
                HANDLE wake = wake_;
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
                HANDLE handles[] = {stop_, wake_};
                DWORD w = WaitForMultipleObjects(2, handles, FALSE, wait);
                if (w == WAIT_OBJECT_0) break;
                if (w == WAIT_OBJECT_0 + 1 && WaitForSingleObject(stop_, kAfterChangeMs) == WAIT_OBJECT_0) break;
                Check();
                SetEvent(ready_);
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
    HANDLE stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE ready_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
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
