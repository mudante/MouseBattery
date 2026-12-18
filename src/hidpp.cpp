// Minimal Logitech HID++ client using only Win32 (SetupAPI + hid.dll).
// Requests use the 20-byte "long" HID++ collection; the listener also watches the
// 7-byte "short" collection, where receivers report devices connecting/disconnecting.

#include <windows.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <hidpi.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <vector>

#include "hidpp.h"
#include "settings.h"

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "hid.lib")

namespace
{
constexpr USHORT kLogitechVid = 0x046D;
constexpr BYTE kReportShort = 0x10;
constexpr BYTE kReportLong = 0x11;
constexpr BYTE kSwId = 0x0A;      // arbitrary non-zero software id, echoed in replies
constexpr BYTE kWiredIndex = 0xFF;
constexpr BYTE kReceiverIndex = 0xFF;
constexpr DWORD kReplyTimeoutMs = 1200;

constexpr USHORT kFeatDeviceName = 0x0005;
constexpr USHORT kFeatBatteryStatus = 0x1000;
constexpr USHORT kFeatBatteryVoltage = 0x1001;
constexpr USHORT kFeatUnifiedBattery = 0x1004;

// Known Logitech receivers (Unifying / Lightspeed / Bolt).
constexpr USHORT kReceiverPids[] = {0xC52B, 0xC532, 0xC534, 0xC539, 0xC53A, 0xC53D, 0xC53F,
                                    0xC541, 0xC545, 0xC547, 0xC548, 0xC54D};
// Lightspeed receivers pair a single device, always at index 1.
constexpr USHORT kLightspeedPids[] = {0xC539, 0xC53A, 0xC53D, 0xC53F, 0xC541, 0xC545, 0xC547, 0xC54D};

template <size_t N>
bool Contains(const USHORT (&arr)[N], USHORT v)
{
    return std::find(std::begin(arr), std::end(arr), v) != std::end(arr);
}

std::wstring Hex4(USHORT v)
{
    wchar_t b[8];
    swprintf_s(b, L"%04X", v);
    return b;
}

std::wstring Widen(const char* s)
{
    return std::wstring(s, s + strlen(s));
}

// ---------- enumeration ----------

struct Candidate
{
    std::wstring path;
    USHORT pid;
    bool receiver;
    USHORT reportLen; // 20 = long HID++ collection, 7 = short
};

std::vector<Candidate> Enumerate()
{
    std::vector<Candidate> out;
    GUID hidGuid;
    HidD_GetHidGuid(&hidGuid);

    HDEVINFO set = SetupDiGetClassDevsW(&hidGuid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return out;

    SP_DEVICE_INTERFACE_DATA ifd{sizeof(ifd)};
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(set, nullptr, &hidGuid, i, &ifd); ++i)
    {
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &ifd, nullptr, 0, &need, nullptr);
        if (need == 0) continue;
        std::vector<BYTE> buf(need);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!SetupDiGetDeviceInterfaceDetailW(set, &ifd, detail, need, nullptr, nullptr)) continue;

        // Zero access rights: enough to query attributes/caps of any HID collection.
        HANDLE h = CreateFileW(detail->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;

        HIDD_ATTRIBUTES attr{sizeof(attr)};
        USHORT len = 0;
        if (HidD_GetAttributes(h, &attr) && attr.VendorID == kLogitechVid)
        {
            PHIDP_PREPARSED_DATA pp = nullptr;
            if (HidD_GetPreparsedData(h, &pp))
            {
                HIDP_CAPS caps{};
                if (HidP_GetCaps(pp, &caps) == HIDP_STATUS_SUCCESS && caps.UsagePage >= 0xFF00 &&
                    caps.InputReportByteLength == caps.OutputReportByteLength &&
                    (caps.InputReportByteLength == 20 || caps.InputReportByteLength == 7))
                    len = caps.InputReportByteLength;
                HidD_FreePreparsedData(pp);
            }
        }
        CloseHandle(h);

        if (len) out.push_back({detail->DevicePath, attr.ProductID, Contains(kReceiverPids, attr.ProductID), len});
    }
    SetupDiDestroyDeviceInfoList(set);

    // Prefer a cable connection: it's what's live while the mouse charges.
    std::stable_sort(out.begin(), out.end(), [](const Candidate& a, const Candidate& b) {
        return !a.receiver && b.receiver;
    });
    return out;
}

HANDLE OpenOverlapped(const std::wstring& path)
{
    return CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                       OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
}

enum class IoResult { Ok, Timeout, Error };

// The device didn't answer in time: asleep, switched off, or an empty receiver slot.
struct NoReply : std::runtime_error
{
    NoReply() : std::runtime_error("no reply (device asleep or off?)") {}
};

// One overlapped read or write with a timeout.
IoResult SyncIo(HANDLE h, HANDLE ev, bool write, BYTE* buf, DWORD len, DWORD timeoutMs)
{
    OVERLAPPED ov{};
    ov.hEvent = ev;
    ResetEvent(ev);
    BOOL started = write ? WriteFile(h, buf, len, nullptr, &ov) : ReadFile(h, buf, len, nullptr, &ov);
    if (!started && GetLastError() != ERROR_IO_PENDING) return IoResult::Error;

    DWORD got = 0;
    if (WaitForSingleObject(ev, timeoutMs) != WAIT_OBJECT_0)
    {
        CancelIoEx(h, &ov);
        GetOverlappedResult(h, &ov, &got, TRUE); // wait for the cancel to finish
        return IoResult::Timeout;
    }
    return GetOverlappedResult(h, &ov, &got, FALSE) && got >= 5 ? IoResult::Ok : IoResult::Error;
}

// ---------- requests ----------

class Device
{
public:
    explicit Device(const std::wstring& path)
        : h_(OpenOverlapped(path)), ev_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~Device()
    {
        if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_);
        if (ev_) CloseHandle(ev_);
    }
    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;

    bool IsOpen() const { return h_ != INVALID_HANDLE_VALUE && ev_; }

    // Sends a long HID++ 2.0 request and returns the 16 payload bytes of the matching reply.
    std::array<BYTE, 16> Request(BYTE dev, BYTE featIdx, BYTE func, std::initializer_list<BYTE> args = {})
    {
        std::array<BYTE, 20> tx{};
        tx[0] = kReportLong;
        tx[1] = dev;
        tx[2] = featIdx;
        tx[3] = static_cast<BYTE>((func << 4) | kSwId);
        size_t i = 4;
        for (BYTE a : args)
            if (i < tx.size()) tx[i++] = a;

        if (SyncIo(h_, ev_, true, tx.data(), 20, 1000) != IoResult::Ok) throw std::runtime_error("write failed");

        ULONGLONG deadline = GetTickCount64() + kReplyTimeoutMs;
        std::array<BYTE, 20> rx{};
        for (;;)
        {
            ULONGLONG now = GetTickCount64();
            if (now >= deadline) throw NoReply();

            switch (SyncIo(h_, ev_, false, rx.data(), 20, static_cast<DWORD>(deadline - now)))
            {
            case IoResult::Timeout: throw NoReply();
            case IoResult::Error: throw std::runtime_error("read failed");
            case IoResult::Ok: break;
            }

            if (rx[0] != kReportLong || rx[1] != dev) continue; // unrelated notification

            if (rx[2] == 0xFF && rx[3] == featIdx && rx[4] == tx[3])
            {
                char msg[32];
                sprintf_s(msg, "HID++ error 0x%02X", rx[5]);
                throw std::runtime_error(msg);
            }
            if (rx[2] == featIdx && rx[3] == tx[3])
            {
                std::array<BYTE, 16> payload{};
                std::copy(rx.begin() + 4, rx.end(), payload.begin());
                return payload;
            }
        }
    }

private:
    HANDLE h_;
    HANDLE ev_;
};

BYTE GetFeatureIndex(Device& d, BYTE dev, USHORT feature)
{
    return d.Request(dev, 0, 0, {static_cast<BYTE>(feature >> 8), static_cast<BYTE>(feature)})[0];
}

// Name and device type, both from the DEVICE_NAME feature (functions 0-1: name, 2: type).
struct Identity
{
    std::wstring name = L"Logitech mouse";
    int kind = -1; // -1: unknown (feature missing or no answer)
};

// Throws NoReply if the device doesn't answer at all, so the caller skips it right away
// instead of waiting out a second timeout on the battery request.
Identity Identify(Device& d, BYTE dev)
{
    Identity id;
    BYTE idx = 0;
    try
    {
        idx = GetFeatureIndex(d, dev, kFeatDeviceName);
    }
    catch (const NoReply&)
    {
        throw;
    }
    catch (...)
    {
        return id; // answered with an error: no name feature, but it's there
    }
    if (idx == 0) return id;
    try
    {
        size_t len = d.Request(dev, idx, 0)[0];
        std::wstring name;
        while (name.size() < len)
        {
            auto chunk = d.Request(dev, idx, 1, {static_cast<BYTE>(name.size())});
            if (chunk[0] == 0) break;
            for (BYTE b : chunk)
            {
                if (b == 0 || name.size() >= len) break;
                name.push_back(static_cast<wchar_t>(b));
            }
        }
        if (!name.empty()) id.name = name;
        try { id.kind = d.Request(dev, idx, 2)[0]; } catch (...) {} // older devices may lack it
    }
    catch (...)
    {
    }
    return id;
}

// 3 mouse, 4 trackpad, 5 trackball.
bool IsPointing(int kind)
{
    return kind == 3 || kind == 4 || kind == 5;
}

// How suitable a reading is: pointing device > unknown type > anything else (keyboard, headset, ...).
int Rank(int kind)
{
    return IsPointing(kind) ? 2 : kind < 0 ? 1 : 0;
}

constexpr wchar_t kPointingSeenValue[] = L"PointingDeviceSeen";

// Li-Po discharge curve approximation (same points Solaar uses for HID++ voltage devices).
int VoltageToPercent(int mv)
{
    static constexpr std::pair<int, int> curve[] = {
        {4186, 100}, {4067, 90}, {3989, 80}, {3922, 70}, {3859, 60}, {3811, 50}, {3778, 40},
        {3751, 30},  {3717, 20}, {3671, 10}, {3646, 5},  {3579, 2},  {3500, 0},
    };
    if (mv >= curve[0].first) return 100;
    for (size_t i = 1; i < std::size(curve); ++i)
    {
        if (mv >= curve[i].first)
        {
            auto [hiMv, hiPct] = curve[i - 1];
            auto [loMv, loPct] = curve[i];
            return loPct + static_cast<int>(std::lround(double(mv - loMv) / (hiMv - loMv) * (hiPct - loPct)));
        }
    }
    return 0;
}

// Battery replies and battery events share the same payload layout per feature.
BatteryReading Decode(USHORT feature, const BYTE* p, const std::wstring& name)
{
    switch (feature)
    {
    case kFeatUnifiedBattery: // get_status / battery event
    {
        // p[0] = percentage, p[1] = level flags (1 critical, 2 low, 4 good, 8 full), p[2] = charging state.
        // Devices that can't measure a percentage report 0 there and only the level: use an
        // approximate value for it (shown with "~") instead of an alarming 0 %.
        BatteryReading r{name, p[0], p[2] == 1 || p[2] == 2, p[2] == 3, false, 0};
        if (p[0] == 0 && p[1] != 0)
        {
            r.percent = (p[1] & 8) ? 100 : (p[1] & 4) ? 60 : (p[1] & 2) ? 20 : 5;
            r.estimated = true;
        }
        return r;
    }
    case kFeatBatteryStatus: // GetBatteryLevelStatus / event
        return {name, p[0], p[2] == 1 || p[2] == 2 || p[2] == 4, p[2] == 3, false, 0};
    default:
    { // kFeatBatteryVoltage: GetBatteryInfo / event
        int mv = (p[0] << 8) | p[1];
        bool charging = (p[2] & 0x80) != 0;
        bool full = charging && (p[2] & 0x07) == 1;
        return {name, VoltageToPercent(mv), charging && !full, full, true, mv};
    }
    }
}

// The device the last successful reading came from, so the listener can recognise
// its battery events (which carry the feature *index*, not the feature id).
struct KnownDevice
{
    BYTE dev = 0;
    BYTE featIdx = 0;
    USHORT feature = 0;
    std::wstring name;
};
std::mutex gKnownMutex;
std::optional<KnownDevice> gKnown;

struct Found
{
    BatteryReading reading;
    KnownDevice known;
};

std::optional<Found> ReadFrom(Device& d, BYTE dev, const LogFn& log)
{
    Identity id = Identify(d, dev);

    // Same order as before: unified battery, battery status, battery voltage.
    for (USHORT feature : {kFeatUnifiedBattery, kFeatBatteryStatus, kFeatBatteryVoltage})
    {
        BYTE idx = GetFeatureIndex(d, dev, feature);
        if (idx == 0) continue;

        // Function 1 (get_status) for unified battery, function 0 for the other two.
        auto payload = d.Request(dev, idx, feature == kFeatUnifiedBattery ? 1 : 0);
        BatteryReading reading = Decode(feature, payload.data(), id.name);
        reading.kind = id.kind;
        if (log)
            log(L"    index " + std::to_wstring(dev) + L": " + id.name + L", type " + std::to_wstring(id.kind) +
                L", " + std::to_wstring(reading.percent) + L"%");
        return Found{reading, KnownDevice{dev, idx, feature, id.name}};
    }
    if (log) log(L"    index " + std::to_wstring(dev) + L": no battery feature");
    return std::nullopt;
}
} // namespace

std::optional<BatteryReading> ReadBattery(bool receiversOnly, const LogFn& log)
{
    auto candidates = Enumerate();
    candidates.erase(std::remove_if(candidates.begin(), candidates.end(),
                                    [&](const Candidate& c) {
                                        return c.reportLen != 20 || (receiversOnly && !c.receiver);
                                    }),
                     candidates.end());

    if (log) log(L"Found " + std::to_wstring(candidates.size()) + L" HID++ interface(s)");

    // A pointing device wins at once. Otherwise keep the best other reading, used only if no
    // mouse has ever answered here (then a keyboard's battery would be mistaken for the mouse's).
    std::optional<Found> best;
    auto choose = [&](const Found& f) {
        {
            std::lock_guard lock(gKnownMutex);
            gKnown = f.known; // lets the listener recognise this device's events
        }
        if (IsPointing(f.reading.kind)) settings::SetQword(kPointingSeenValue, 1);
        return f.reading;
    };

    for (const auto& c : candidates)
    {
        if (log)
            log(L"  PID " + Hex4(c.pid) + (c.receiver ? L" (receiver) " : L" (direct) ") + c.path);

        Device d(c.path);
        if (!d.IsOpen())
        {
            if (log) log(L"    could not open");
            continue;
        }

        std::vector<BYTE> indices;
        if (!c.receiver) indices = {kWiredIndex};
        else if (Contains(kLightspeedPids, c.pid)) indices = {1};
        else indices = {1, 2, 3, 4, 5, 6};

        for (BYTE idx : indices)
        {
            try
            {
                if (auto f = ReadFrom(d, idx, log))
                {
                    if (IsPointing(f->reading.kind)) return choose(*f);
                    if (!best || Rank(f->reading.kind) > Rank(best->reading.kind)) best = f;
                }
            }
            catch (const std::exception& ex)
            {
                if (log) log(L"    index " + std::to_wstring(idx) + L": " + Widen(ex.what()));
            }
        }
    }

    if (!best) return std::nullopt;
    // Unknown type: could be an older mouse, so use it. A keyboard, headset etc. only if this PC
    // has never had a mouse answer (otherwise the mouse is just asleep right now).
    if (Rank(best->reading.kind) == 0 && settings::GetQword(kPointingSeenValue, 0) != 0)
    {
        if (log) log(L"  only non-mouse devices answered; the mouse is probably asleep");
        return std::nullopt;
    }
    return choose(*best);
}

// ---------- listener ----------

namespace
{
// Turns on the receiver's "wireless" notifications (HID++ 1.0 register 0x00, flag 0x000100)
// so it reports devices going on/offline. Read-modify-write keeps any other flags set.
void EnableWirelessNotifications(HANDLE h, const LogFn& log)
{
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ev) return;

    std::array<BYTE, 7> tx{kReportShort, kReceiverIndex, 0x81, 0x00, 0, 0, 0}; // GET_REGISTER 0x00
    std::array<BYTE, 7> rx{};
    bool got = false;
    if (SyncIo(h, ev, true, tx.data(), 7, 1000) == IoResult::Ok)
    {
        ULONGLONG deadline = GetTickCount64() + 1000;
        while (GetTickCount64() < deadline)
        {
            DWORD left = static_cast<DWORD>(deadline - GetTickCount64());
            if (SyncIo(h, ev, false, rx.data(), 7, left) != IoResult::Ok) break;
            if (rx[0] == kReportShort && rx[1] == kReceiverIndex && rx[2] == 0x81 && rx[3] == 0x00) { got = true; break; }
            if (rx[0] == kReportShort && rx[1] == kReceiverIndex && rx[2] == 0x8F && rx[3] == 0x81) break; // error
        }
    }

    if (!got)
    {
        if (log) log(L"  could not read receiver notification flags");
        CloseHandle(ev);
        return;
    }
    if (rx[5] & 0x01)
    {
        if (log) log(L"  receiver notifications already on");
        CloseHandle(ev);
        return;
    }

    tx = {kReportShort, kReceiverIndex, 0x80, 0x00, rx[4], static_cast<BYTE>(rx[5] | 0x01), rx[6]}; // SET_REGISTER
    bool ok = SyncIo(h, ev, true, tx.data(), 7, 1000) == IoResult::Ok;
    if (log) log(ok ? L"  receiver notifications enabled" : L"  could not enable receiver notifications");
    CloseHandle(ev);
}

struct Port
{
    HANDLE h = INVALID_HANDLE_VALUE;
    HANDLE ev = nullptr;
    OVERLAPPED ov{};
    std::array<BYTE, 20> buf{};
    DWORD len = 0;
    bool pending = false;

    ~Port()
    {
        if (h != INVALID_HANDLE_VALUE)
        {
            if (pending)
            {
                DWORD got;
                CancelIoEx(h, &ov);
                GetOverlappedResult(h, &ov, &got, TRUE);
            }
            CloseHandle(h);
        }
        if (ev) CloseHandle(ev);
    }

    bool StartRead()
    {
        ov = {};
        ov.hEvent = ev;
        ResetEvent(ev);
        if (!ReadFile(h, buf.data(), len, nullptr, &ov) && GetLastError() != ERROR_IO_PENDING) return false;
        pending = true;
        return true;
    }
};
} // namespace

struct Listener::Impl
{
    EventFn onEvent;
    LogFn log;
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE rescan = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::thread thread;

    void Run()
    {
        for (;;)
        {
            std::vector<std::unique_ptr<Port>> ports;
            for (const auto& c : Enumerate())
            {
                auto p = std::make_unique<Port>();
                p->h = OpenOverlapped(c.path);
                p->ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                p->len = c.reportLen;
                if (p->h == INVALID_HANDLE_VALUE || !p->ev) continue;
                if (log) log(L"Listening on PID " + Hex4(c.pid) + (c.reportLen == 7 ? L" short" : L" long"));
                if (c.receiver && c.reportLen == 7) EnableWirelessNotifications(p->h, log);
                if (p->StartRead()) ports.push_back(std::move(p));
            }

            // Wait for reports, a stop request or a device change (max 62 ports).
            for (;;)
            {
                std::vector<HANDLE> handles{stop, rescan};
                for (auto& p : ports)
                    if (handles.size() < MAXIMUM_WAIT_OBJECTS) handles.push_back(p->ev);

                DWORD w = WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), FALSE, INFINITE);
                if (w == WAIT_OBJECT_0) return; // stop (ports clean up via destructors)
                if (w == WAIT_OBJECT_0 + 1)
                {
                    // Devices changed: reopen everything after things settle.
                    ports.clear();
                    if (WaitForSingleObject(stop, 1500) == WAIT_OBJECT_0) return;
                    break;
                }
                if (w < WAIT_OBJECT_0 + 2 || w >= WAIT_OBJECT_0 + handles.size()) return; // wait failed

                Port& p = *ports[w - WAIT_OBJECT_0 - 2];
                DWORD got = 0;
                bool ok = GetOverlappedResult(p.h, &p.ov, &got, FALSE) != 0;
                p.pending = false;
                if (ok && got >= 5) Handle(p.buf.data(), got);
                if (!ok || !p.StartRead())
                {
                    // Device went away; drop this port and wait for the rescan.
                    ports.erase(ports.begin() + (w - WAIT_OBJECT_0 - 2));
                }
            }
        }
    }

    void Handle(const BYTE* r, DWORD n)
    {
        std::optional<KnownDevice> known;
        {
            std::lock_guard lock(gKnownMutex);
            known = gKnown;
        }

        // HID++ 1.0 device connection notification from a receiver.
        if (r[0] == kReportShort && n >= 7 && r[2] == 0x41)
        {
            BYTE dev = r[1];
            if (known && known->dev != kWiredIndex && known->dev != dev) return; // some other paired device
            bool linkLost = (r[4] & 0x40) != 0;
            if (log) log(L"Event: device " + std::to_wstring(dev) + (linkLost ? L" disconnected" : L" connected"));
            onEvent({linkLost ? HidppEvent::Disconnected : HidppEvent::Connected, {}});
            return;
        }

        // HID++ 2.0 battery event: feature index of the battery feature, function 0, software id 0.
        if (r[0] == kReportLong && n >= 8 && known && r[1] == known->dev && r[2] == known->featIdx && r[3] == 0x00)
        {
            BatteryReading reading = Decode(known->feature, r + 4, known->name);
            if (log) log(L"Event: battery " + std::to_wstring(reading.percent) + L"%");
            onEvent({HidppEvent::Battery, reading});
        }
    }
};

Listener::Listener(EventFn onEvent, LogFn log) : impl_(std::make_unique<Impl>())
{
    impl_->onEvent = std::move(onEvent);
    impl_->log = std::move(log);
    impl_->thread = std::thread([impl = impl_.get()] { impl->Run(); });
}

Listener::~Listener()
{
    SetEvent(impl_->stop);
    if (impl_->thread.joinable()) impl_->thread.join();
    CloseHandle(impl_->stop);
    CloseHandle(impl_->rescan);
}

void Listener::Rescan()
{
    SetEvent(impl_->rescan);
}
