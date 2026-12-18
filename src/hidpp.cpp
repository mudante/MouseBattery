// Minimal Logitech HID++ client using only Win32 (SetupAPI + hid.dll).
// Requests use the 20-byte "long" HID++ collection; the listener also watches the
// 7-byte "short" collection, where receivers report devices connecting/disconnecting.

#include <windows.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <hidpi.h>

#include <algorithm>
#include <array>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "decode.h"
#include "hidpp.h"

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "hid.lib")

using hidpp::kFeatBatteryStatus;
using hidpp::kFeatBatteryVoltage;
using hidpp::kFeatUnifiedBattery;

namespace
{
constexpr USHORT kLogitechVid = 0x046D;
constexpr BYTE kReportShort = 0x10;
constexpr BYTE kReportLong = 0x11;
constexpr BYTE kSwId = 0x0A;      // arbitrary non-zero software id, echoed in replies
constexpr BYTE kWiredIndex = 0xFF;
constexpr BYTE kReceiverIndex = 0xFF;
constexpr DWORD kReplyTimeoutMs = 1200;

constexpr USHORT kFeatDeviceInfo = 0x0003;
constexpr USHORT kFeatDeviceName = 0x0005;

constexpr wchar_t kPrefix[] = L"logitech:";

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

const wchar_t* KindName(DeviceKind k)
{
    switch (k)
    {
    case DeviceKind::Unknown: return L"unknown";
    case DeviceKind::Keyboard: return L"keyboard";
    case DeviceKind::Other: return L"other";
    default: return KindNoun(k);
    }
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

    // Cables first: while a mouse charges, the cable is the live connection, and a device that
    // answers both ways is listed with the cable reading.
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
    std::wstring name = L"Logitech device";
    int type = -1; // -1: unknown (feature missing or no answer)
};

// Throws NoReply if the device doesn't answer at all, so the caller skips it right away
// instead of waiting out more timeouts.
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
        try { id.type = d.Request(dev, idx, 2)[0]; } catch (...) {} // older devices may lack it
    }
    catch (...)
    {
    }
    return id;
}

// Stable id: the device's unit ID (DEVICE_INFO 0x0003, function 0, bytes 1-4) is the same over
// receiver and cable. Devices without it get an id from where they're connected.
std::wstring DeviceId(Device& d, BYTE dev, USHORT pid)
{
    try
    {
        if (BYTE idx = GetFeatureIndex(d, dev, kFeatDeviceInfo))
        {
            auto p = d.Request(dev, idx, 0);
            if (p[1] | p[2] | p[3] | p[4])
            {
                wchar_t b[16];
                swprintf_s(b, L"%02x%02x%02x%02x", p[1], p[2], p[3], p[4]);
                return kPrefix + std::wstring(b);
            }
        }
    }
    catch (const NoReply&)
    {
        throw;
    }
    catch (...)
    {
    }
    wchar_t b[24];
    swprintf_s(b, L"%04x-%02x", pid, dev);
    return kPrefix + std::wstring(b);
}

// A device a scan has read, so the listener can tie its events to it: battery events carry
// the battery feature's *index* (not the feature id), connection events the slot number.
struct KnownDevice
{
    USHORT pid = 0;   // receiver (or cable) product id
    BYTE dev = 0;     // receiver slot, or kWiredIndex
    BYTE featIdx = 0;
    USHORT feature = 0;
    std::wstring id;
    std::wstring name;
    DeviceKind kind = DeviceKind::Unknown;
};
std::mutex gKnownMutex;
std::vector<KnownDevice> gKnown;

void Remember(const KnownDevice& k)
{
    std::lock_guard lock(gKnownMutex);
    auto it = std::find_if(gKnown.begin(), gKnown.end(),
                           [&](const KnownDevice& e) { return e.pid == k.pid && e.dev == k.dev; });
    if (it != gKnown.end()) *it = k;
    else gKnown.push_back(k);
}

std::optional<BatteryReading> ReadFrom(Device& d, USHORT pid, BYTE dev, const LogFn& log)
{
    Identity ident = Identify(d, dev);
    const DeviceKind kind = hidpp::KindFromType(ident.type);
    const std::wstring id = DeviceId(d, dev, pid);

    // Same order as before: unified battery, battery status, battery voltage.
    for (USHORT feature : {kFeatUnifiedBattery, kFeatBatteryStatus, kFeatBatteryVoltage})
    {
        BYTE idx = GetFeatureIndex(d, dev, feature);
        if (idx == 0) continue;

        // Function 1 (get_status) for unified battery, function 0 for the other two.
        auto payload = d.Request(dev, idx, feature == kFeatUnifiedBattery ? 1 : 0);
        BatteryReading reading = hidpp::Decode(feature, payload.data(), ident.name);
        reading.id = id;
        reading.kind = kind;
        Remember({pid, dev, idx, feature, id, ident.name, kind});
        if (log)
            log(L"    index " + std::to_wstring(dev) + L": " + ident.name + L", " + KindName(kind) + L" (type " +
                std::to_wstring(ident.type) + L"), id " + id + L", " + (reading.estimated ? L"~" : L"") +
                std::to_wstring(reading.percent) + L"%");
        return reading;
    }
    if (log) log(L"    index " + std::to_wstring(dev) + L": " + ident.name + L", no battery feature");
    return std::nullopt;
}
} // namespace

std::vector<BatteryReading> ScanLogitech(bool receiversOnly, const LogFn& log)
{
    auto candidates = Enumerate();
    candidates.erase(std::remove_if(candidates.begin(), candidates.end(),
                                    [&](const Candidate& c) {
                                        return c.reportLen != 20 || (receiversOnly && !c.receiver);
                                    }),
                     candidates.end());

    if (log) log(L"Found " + std::to_wstring(candidates.size()) + L" HID++ interface(s)");

    std::vector<BatteryReading> out;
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
                auto r = ReadFrom(d, c.pid, idx, log);
                if (!r) continue;
                // Same device over cable and receiver: keep the first (cables come first).
                bool dup = std::any_of(out.begin(), out.end(), [&](const BatteryReading& e) { return e.id == r->id; });
                if (dup)
                {
                    if (log) log(L"    (same device as above)");
                    continue;
                }
                out.push_back(*r);
            }
            catch (const std::exception& ex)
            {
                if (log) log(L"    index " + std::to_wstring(idx) + L": " + Widen(ex.what()));
            }
        }
    }
    return out;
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
    USHORT pid = 0;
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

class Listener
{
public:
    Listener(EventFn onEvent, LogFn log) : onEvent_(std::move(onEvent)), log_(std::move(log))
    {
        thread_ = std::thread([this] { Run(); });
    }
    ~Listener()
    {
        SetEvent(stop_);
        if (thread_.joinable()) thread_.join();
        CloseHandle(stop_);
        CloseHandle(rescan_);
    }
    Listener(const Listener&) = delete;
    Listener& operator=(const Listener&) = delete;

    void Rescan() { SetEvent(rescan_); }

private:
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
                p->pid = c.pid;
                if (p->h == INVALID_HANDLE_VALUE || !p->ev) continue;
                if (log_) log_(L"Listening on PID " + Hex4(c.pid) + (c.reportLen == 7 ? L" short" : L" long"));
                if (c.receiver && c.reportLen == 7) EnableWirelessNotifications(p->h, log_);
                if (p->StartRead()) ports.push_back(std::move(p));
            }

            // Wait for reports, a stop request or a device change (max 62 ports).
            for (;;)
            {
                std::vector<HANDLE> handles{stop_, rescan_};
                for (auto& p : ports)
                    if (handles.size() < MAXIMUM_WAIT_OBJECTS) handles.push_back(p->ev);

                DWORD w = WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), FALSE, INFINITE);
                if (w == WAIT_OBJECT_0) return; // stop (ports clean up via destructors)
                if (w == WAIT_OBJECT_0 + 1)
                {
                    // Devices changed: reopen everything after things settle.
                    ports.clear();
                    if (WaitForSingleObject(stop_, 1500) == WAIT_OBJECT_0) return;
                    break;
                }
                if (w < WAIT_OBJECT_0 + 2 || w >= WAIT_OBJECT_0 + handles.size()) return; // wait failed

                Port& p = *ports[w - WAIT_OBJECT_0 - 2];
                DWORD got = 0;
                bool ok = GetOverlappedResult(p.h, &p.ov, &got, FALSE) != 0;
                p.pending = false;
                if (ok && got >= 5) Handle(p.pid, p.buf.data(), got);
                if (!ok || !p.StartRead())
                {
                    // Device went away; drop this port and wait for the rescan.
                    ports.erase(ports.begin() + (w - WAIT_OBJECT_0 - 2));
                }
            }
        }
    }

    void Handle(USHORT pid, const BYTE* r, DWORD n)
    {
        std::optional<KnownDevice> known;
        {
            std::lock_guard lock(gKnownMutex);
            for (const auto& k : gKnown)
                if (k.pid == pid && k.dev == r[1]) known = k;
        }

        // HID++ 1.0 device connection notification from a receiver.
        if (r[0] == kReportShort && n >= 7 && r[2] == 0x41)
        {
            bool linkLost = (r[4] & 0x40) != 0;
            if (log_)
                log_(L"Event: device " + std::to_wstring(r[1]) + (linkLost ? L" disconnected" : L" connected") +
                     (known ? L" (" + known->name + L")" : L""));
            if (!linkLost) onEvent_({SourceEvent::Connected, known ? known->id : L"", {}});
            else if (known) onEvent_({SourceEvent::Disconnected, known->id, {}});
            return;
        }

        // HID++ 2.0 battery event: feature index of the battery feature, function 0, software id 0.
        if (r[0] == kReportLong && n >= 8 && known && r[2] == known->featIdx && r[3] == 0x00)
        {
            BatteryReading reading = hidpp::Decode(known->feature, r + 4, known->name);
            reading.id = known->id;
            reading.kind = known->kind;
            if (log_) log_(L"Event: " + known->name + L" battery " + std::to_wstring(reading.percent) + L"%");
            onEvent_({SourceEvent::Battery, known->id, reading});
        }
    }

    EventFn onEvent_;
    LogFn log_;
    HANDLE stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE rescan_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::thread thread_; // last: starts after everything above is ready
};

class LogitechSource : public BatterySource
{
public:
    LogitechSource(EventFn onEvent, LogFn log) : listener_(std::move(onEvent), std::move(log)) {}

    const wchar_t* Prefix() const override { return kPrefix; }
    std::vector<BatteryReading> Scan(const LogFn& log) override { return ScanLogitech(false, log); }
    void Rescan() override { listener_.Rescan(); }

    // Input comes from the receiver (or the cable) as a whole: the device behind it is known only
    // if it's the only one there (always so on Lightspeed). Keyboards aren't mice: skipped.
    std::wstring IdForInput(unsigned short vid, unsigned short pid) const override
    {
        if (vid != kLogitechVid) return {};
        std::wstring found;
        std::lock_guard lock(gKnownMutex);
        for (const auto& k : gKnown)
        {
            if (k.pid != pid || !(IsPointing(k.kind) || k.kind == DeviceKind::Unknown)) continue;
            if (!found.empty() && found != k.id) return {}; // two devices on one receiver
            found = k.id;
        }
        return found;
    }

private:
    Listener listener_;
};
} // namespace

std::shared_ptr<BatterySource> MakeLogitechSource(EventFn onEvent, LogFn log)
{
    return std::make_shared<LogitechSource>(std::move(onEvent), std::move(log));
}
