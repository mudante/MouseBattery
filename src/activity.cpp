// Detecting which mouse or controller was used last.

#include <windows.h>
#include <Xinput.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Gaming.Input.h>

#include <cmath>
#include <map>
#include <string>

#include "activity.h"

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "xinput.lib")
#pragma comment(lib, "windowsapp.lib")

namespace
{
namespace wgi = winrt::Windows::Gaming::Input;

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
    std::wstring up = path;
    for (auto& c : up) c = static_cast<wchar_t>(towupper(c));
    size_t v = up.find(L"VID_"), p = up.find(L"PID_");
    if (v == std::wstring::npos || p == std::wstring::npos) return L"";
    return L"VID " + up.substr(v + 4, 4) + L" PID " + up.substr(p + 4, 4);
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

    // Mice, joysticks and gamepads; INPUTSINK = also while another app has the focus.
    RAWINPUTDEVICE rid[3] = {
        {0x01, 0x02, RIDEV_INPUTSINK, hwnd},
        {0x01, 0x04, RIDEV_INPUTSINK, hwnd},
        {0x01, 0x05, RIDEV_INPUTSINK, hwnd},
    };
    log(RegisterRawInputDevices(rid, 3, sizeof(RAWINPUTDEVICE)) ? L"Raw input registered (mice, joysticks, gamepads)"
                                                                 : L"Raw input registration failed");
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
    for (auto& r : rid) { r.dwFlags = RIDEV_REMOVE; r.hwndTarget = nullptr; }
    RegisterRawInputDevices(rid, 3, sizeof(RAWINPUTDEVICE));
    DestroyWindow(hwnd);
    gProbe = nullptr;
}
