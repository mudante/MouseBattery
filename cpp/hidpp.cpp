// Minimal Logitech HID++ 2.0 client using only Win32 (SetupAPI + hid.dll).
// Uses the 20-byte "long" HID++ collection exclusively.

#include <windows.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <hidpi.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <iterator>
#include <stdexcept>
#include <vector>

#include "hidpp.h"

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "hid.lib")

namespace
{
constexpr USHORT kLogitechVid = 0x046D;
constexpr BYTE kReportLong = 0x11;
constexpr BYTE kSwId = 0x0A;      // arbitrary non-zero software id, echoed in replies
constexpr BYTE kWiredIndex = 0xFF;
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

struct Candidate
{
    std::wstring path;
    USHORT pid;
    bool receiver;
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
        bool ok = HidD_GetAttributes(h, &attr) && attr.VendorID == kLogitechVid;
        if (ok)
        {
            PHIDP_PREPARSED_DATA pp = nullptr;
            ok = false;
            if (HidD_GetPreparsedData(h, &pp))
            {
                HIDP_CAPS caps{};
                ok = HidP_GetCaps(pp, &caps) == HIDP_STATUS_SUCCESS && caps.UsagePage >= 0xFF00 &&
                     caps.InputReportByteLength == 20 && caps.OutputReportByteLength == 20;
                HidD_FreePreparsedData(pp);
            }
        }
        CloseHandle(h);

        if (ok) out.push_back({detail->DevicePath, attr.ProductID, Contains(kReceiverPids, attr.ProductID)});
    }
    SetupDiDestroyDeviceInfoList(set);

    // Prefer a cable connection: it's what's live while the mouse charges.
    std::stable_sort(out.begin(), out.end(), [](const Candidate& a, const Candidate& b) {
        return !a.receiver && b.receiver;
    });
    return out;
}

class Device
{
public:
    explicit Device(const std::wstring& path)
    {
        h_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        ev_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    }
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

        if (Io(true, tx.data(), 1000) != IoResult::Ok) throw std::runtime_error("write failed");

        ULONGLONG deadline = GetTickCount64() + kReplyTimeoutMs;
        std::array<BYTE, 20> rx{};
        for (;;)
        {
            ULONGLONG now = GetTickCount64();
            if (now >= deadline) throw std::runtime_error("no reply (device asleep or off?)");

            switch (Io(false, rx.data(), static_cast<DWORD>(deadline - now)))
            {
            case IoResult::Timeout: throw std::runtime_error("no reply (device asleep or off?)");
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
    enum class IoResult { Ok, Timeout, Error };

    IoResult Io(bool write, BYTE* buf, DWORD timeoutMs)
    {
        OVERLAPPED ov{};
        ov.hEvent = ev_;
        ResetEvent(ev_);
        BOOL started = write ? WriteFile(h_, buf, 20, nullptr, &ov) : ReadFile(h_, buf, 20, nullptr, &ov);
        if (!started && GetLastError() != ERROR_IO_PENDING) return IoResult::Error;

        DWORD got = 0;
        if (WaitForSingleObject(ev_, timeoutMs) != WAIT_OBJECT_0)
        {
            CancelIoEx(h_, &ov);
            GetOverlappedResult(h_, &ov, &got, TRUE); // wait for the cancel to finish
            return IoResult::Timeout;
        }
        return GetOverlappedResult(h_, &ov, &got, FALSE) && got >= 5 ? IoResult::Ok : IoResult::Error;
    }

    HANDLE h_ = INVALID_HANDLE_VALUE;
    HANDLE ev_ = nullptr;
};

BYTE GetFeatureIndex(Device& d, BYTE dev, USHORT feature)
{
    return d.Request(dev, 0, 0, {static_cast<BYTE>(feature >> 8), static_cast<BYTE>(feature)})[0];
}

std::optional<std::wstring> TryGetName(Device& d, BYTE dev)
{
    try
    {
        BYTE idx = GetFeatureIndex(d, dev, kFeatDeviceName);
        if (idx == 0) return std::nullopt;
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
        if (name.empty()) return std::nullopt;
        return name;
    }
    catch (...)
    {
        return std::nullopt;
    }
}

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

std::optional<BatteryReading> ReadFrom(Device& d, BYTE dev, const LogFn& log)
{
    std::wstring name = TryGetName(d, dev).value_or(L"Logitech mouse");

    if (BYTE idx = GetFeatureIndex(d, dev, kFeatUnifiedBattery))
    {
        auto r = d.Request(dev, idx, 1); // get_status
        int st = r[2];
        return BatteryReading{name, r[0], st == 1 || st == 2, st == 3, false, 0};
    }
    if (BYTE idx = GetFeatureIndex(d, dev, kFeatBatteryStatus))
    {
        auto r = d.Request(dev, idx, 0); // GetBatteryLevelStatus
        int st = r[2];
        return BatteryReading{name, r[0], st == 1 || st == 2 || st == 4, st == 3, false, 0};
    }
    if (BYTE idx = GetFeatureIndex(d, dev, kFeatBatteryVoltage))
    {
        auto r = d.Request(dev, idx, 0); // GetBatteryInfo
        int mv = (r[0] << 8) | r[1];
        bool charging = (r[2] & 0x80) != 0;
        bool full = charging && (r[2] & 0x07) == 1;
        return BatteryReading{name, VoltageToPercent(mv), charging && !full, full, true, mv};
    }
    if (log) log(L"    index " + std::to_wstring(dev) + L": no battery feature");
    return std::nullopt;
}

std::wstring Widen(const char* s)
{
    return std::wstring(s, s + strlen(s));
}
} // namespace

std::optional<BatteryReading> ReadBattery(bool receiversOnly, const LogFn& log)
{
    auto candidates = Enumerate();
    if (receiversOnly)
        candidates.erase(std::remove_if(candidates.begin(), candidates.end(),
                                        [](const Candidate& c) { return !c.receiver; }),
                         candidates.end());

    if (log) log(L"Found " + std::to_wstring(candidates.size()) + L" HID++ interface(s)");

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
                if (auto r = ReadFrom(d, idx, log)) return r;
            }
            catch (const std::exception& ex)
            {
                if (log) log(L"    index " + std::to_wstring(idx) + L": " + Widen(ex.what()));
            }
        }
    }
    return std::nullopt;
}
