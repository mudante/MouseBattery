// Diagnostics for game controllers and input (--probe-controllers, --probe-input): they log what
// Windows reports, to find out how a device can be supported. The app itself doesn't use them.

#include <windows.h>
#include <Xinput.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Devices.Power.h>
#include <winrt/Windows.Gaming.Input.h>
#include <winrt/Windows.System.Power.h>

#include <cmath>
#include <map>
#include <string>

#include "probes.h"
#include "text.h"
#include "winutil.h"

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "xinput.lib")
#pragma comment(lib, "windowsapp.lib")

namespace
{
namespace wgi = winrt::Windows::Gaming::Input;
namespace power = winrt::Windows::Devices::Power;

// ---------- controllers ----------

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
            std::to_wstring(caps.SubType) + L", flags 0x" + text::Hex4(caps.Flags) +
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
            log(L"    \"" + std::wstring(c.DisplayName()) + L"\" VID " + text::Hex4(c.HardwareVendorId()) + L" PID " +
                text::Hex4(c.HardwareProductId()) + (c.IsWireless() ? L", wireless" : L", wired"));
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

// ---------- input ----------

constexpr UINT_PTR kPollTimer = 1;
constexpr UINT kPollMs = 100;
constexpr ULONGLONG kLogEveryMs = 1000; // per device, so a 1000 Hz mouse doesn't flood the log

// One line per device at most once a second, with how many events came in meanwhile.
struct Throttle
{
    ULONGLONG lastLog = 0;
    int count = 0;
};

struct ProbeState
{
    LogFn log;
    std::map<HANDLE, std::wstring> rawNames;
    std::map<std::wstring, Throttle> throttles;
    DWORD xinputPacket[XUSER_MAX_COUNT] = {};
    bool xinputSeen[XUSER_MAX_COUNT] = {};
    std::map<int, std::wstring> wgiLast; // per gamepad index: last reading signature
};
ProbeState* gProbe = nullptr;

void Note(const std::wstring& key, const std::wstring& what)
{
    Throttle& t = gProbe->throttles[key];
    ++t.count;
    ULONGLONG now = GetTickCount64();
    if (t.lastLog && now - t.lastLog < kLogEveryMs) return;
    gProbe->log(what + L" (" + std::to_wstring(t.count) + L" event" + (t.count == 1 ? L"" : L"s") + L")");
    t.lastLog = now;
    t.count = 0;
}

// "VID 046D PID C547" from a device path like \\?\HID#VID_046D&PID_C547&MI_01...
std::wstring VidPid(const std::wstring& path)
{
    unsigned short vid = 0, pid = 0;
    if (!text::ParseVidPid(path, vid, pid)) return L"";
    return L"VID " + text::Hex4(vid) + L" PID " + text::Hex4(pid);
}

void OnRawInput(HRAWINPUT h)
{
    RAWINPUTHEADER hdr{};
    UINT size = sizeof(hdr);
    if (GetRawInputData(h, RID_HEADER, &hdr, &size, sizeof(RAWINPUTHEADER)) == static_cast<UINT>(-1)) return;

    const wchar_t* type = hdr.dwType == RIM_TYPEMOUSE ? L"mouse" : hdr.dwType == RIM_TYPEHID ? L"HID controller" : L"other";
    if (!hdr.hDevice)
    {
        Note(L"raw:null", std::wstring(L"Raw input: ") + type + L" with no device handle (e.g. injected input)");
        return;
    }
    auto it = gProbe->rawNames.find(hdr.hDevice);
    if (it == gProbe->rawNames.end())
    {
        wchar_t name[512] = L"";
        UINT len = 512;
        GetRawInputDeviceInfoW(hdr.hDevice, RIDI_DEVICENAME, name, &len);
        it = gProbe->rawNames.emplace(hdr.hDevice, name).first;
        gProbe->log(std::wstring(L"Raw input: new ") + type + L" device " + VidPid(name) + L"  " + name);
    }
    Note(L"raw:" + it->second, std::wstring(L"Raw input: ") + type + L" " + VidPid(it->second));
}

void PollXInput()
{
    for (DWORD i = 0; i < XUSER_MAX_COUNT; ++i)
    {
        XINPUT_STATE st{};
        if (XInputGetState(i, &st) != ERROR_SUCCESS)
        {
            gProbe->xinputSeen[i] = false;
            continue;
        }
        if (!gProbe->xinputSeen[i])
        {
            gProbe->xinputSeen[i] = true;
            gProbe->xinputPacket[i] = st.dwPacketNumber;
            gProbe->log(L"XInput: slot " + std::to_wstring(i) + L" connected");
            continue;
        }
        if (st.dwPacketNumber == gProbe->xinputPacket[i]) continue;
        gProbe->xinputPacket[i] = st.dwPacketNumber;
        const auto& p = st.Gamepad;
        bool deliberate = p.wButtons != 0 || p.bLeftTrigger > 30 || p.bRightTrigger > 30 ||
                          std::abs(p.sThumbLX) > 8000 || std::abs(p.sThumbLY) > 8000 ||
                          std::abs(p.sThumbRX) > 8000 || std::abs(p.sThumbRY) > 8000;
        Note(L"xinput:" + std::to_wstring(i),
             L"XInput: slot " + std::to_wstring(i) + L" input" + (deliberate ? L" (button/stick)" : L" (small change, e.g. stick drift)"));
    }
}

void PollWgi()
{
    try
    {
        int index = 0;
        for (const auto& pad : wgi::Gamepad::Gamepads())
        {
            auto r = pad.GetCurrentReading();
            // Signature of the state: buttons, and sticks/triggers rounded so drift doesn't count.
            std::wstring sig = std::to_wstring(static_cast<uint32_t>(r.Buttons));
            for (double v : {r.LeftThumbstickX, r.LeftThumbstickY, r.RightThumbstickX, r.RightThumbstickY,
                             r.LeftTrigger, r.RightTrigger})
                sig += L"," + std::to_wstring(static_cast<int>(std::lround(v * 4)));
            auto& last = gProbe->wgiLast[index];
            if (!last.empty() && last != sig)
                Note(L"wgi:" + std::to_wstring(index), L"Windows.Gaming.Input: gamepad " + std::to_wstring(index) + L" input");
            last = sig;
            ++index;
        }
    }
    catch (...)
    {
    }
}

LRESULT CALLBACK ProbeWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_INPUT:
        OnRawInput(reinterpret_cast<HRAWINPUT>(lp));
        break; // DefWindowProc cleans up
    case WM_TIMER:
        if (wp == kPollTimer)
        {
            PollXInput();
            PollWgi();
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
} // namespace

void ProbeControllers(const LogFn& log)
{
    try { winrt::init_apartment(winrt::apartment_type::multi_threaded); } catch (...) {}
    ProbeXInput(log);
    ProbeWgi(log);
}

void ProbeInput(int seconds, const LogFn& log)
{
    try { winrt::init_apartment(winrt::apartment_type::multi_threaded); } catch (...) {}
    ProbeState state;
    state.log = log;
    gProbe = &state;
    (void)wgi::Gamepad::Gamepads(); // the list fills in shortly after first use

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = ProbeWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"MouseBatteryInputProbe";
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, wc.hInstance, nullptr);

    log(RegisterInputSink(hwnd) ? L"Raw input registered (mice, joysticks, gamepads)" : L"Raw input registration failed");
    SetTimer(hwnd, kPollTimer, kPollMs, nullptr);

    const ULONGLONG end = GetTickCount64() + static_cast<ULONGLONG>(seconds) * 1000;
    MSG msg;
    while (GetTickCount64() < end)
    {
        DWORD left = static_cast<DWORD>(end - GetTickCount64());
        if (MsgWaitForMultipleObjects(0, nullptr, FALSE, left, QS_ALLINPUT) != WAIT_OBJECT_0) break;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    KillTimer(hwnd, kPollTimer);
    RegisterInputSink(nullptr);
    DestroyWindow(hwnd);
    gProbe = nullptr;
}
