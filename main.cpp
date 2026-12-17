// MouseBattery: tray icon showing a Logitech mouse's battery level. Pure Win32.

#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <dbt.h>
#include <hidsdi.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "hidpp.h"
#include "resource.h"

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")

namespace
{
constexpr UINT WM_TRAY = WM_APP + 1;
constexpr UINT WM_READING = WM_APP + 2;
constexpr UINT_PTR TIMER_POLL = 1;
constexpr UINT_PTR TIMER_SOON = 2;
constexpr UINT kPollMs = 60'000;
constexpr UINT kAfterPlugMs = 3'000;

enum MenuId : UINT { ID_STATUS = 100, ID_REFRESH, ID_AUTOSTART, ID_QUIT };

constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValue[] = L"MouseBattery";

struct App
{
    HWND hwnd = nullptr;
    NOTIFYICONDATAW nid{};
    HICON icon = nullptr;
    UINT taskbarCreated = 0;
    bool refreshing = false;

    std::optional<BatteryReading> last;
    SYSTEMTIME lastSeen{};

    std::optional<BatteryReading> shown;
    std::wstring text;
} g;

// ---------- settings ----------

bool TaskbarIsLight()
{
    DWORD v = 0, size = sizeof(v);
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                        L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &size) == ERROR_SUCCESS &&
           v == 1;
}

std::wstring ExePath()
{
    std::wstring p(MAX_PATH, L'\0');
    for (;;)
    {
        DWORD n = GetModuleFileNameW(nullptr, p.data(), static_cast<DWORD>(p.size()));
        if (n < p.size()) { p.resize(n); return p; }
        p.resize(p.size() * 2);
    }
}

std::wstring AutostartCommand()
{
    return L"\"" + ExePath() + L"\"";
}

// Enabled only if the startup entry launches *this* exe. An entry left behind by an
// older copy elsewhere shows as unchecked, and ticking it repoints it here.
bool IsAutostartEnabled()
{
    wchar_t value[MAX_PATH * 2];
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, RRF_RT_REG_SZ, nullptr, value, &size) != ERROR_SUCCESS)
        return false;
    return _wcsicmp(value, AutostartCommand().c_str()) == 0;
}

void ToggleAutostart()
{
    if (IsAutostartEnabled())
    {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValue);
    }
    else
    {
        std::wstring cmd = AutostartCommand();
        RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, REG_SZ, cmd.c_str(),
                        static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    }
}

// ---------- icon ----------

// Battery glyph drawn straight into a 32-bit DIB, laid out on a 16x16 grid and scaled.
HICON DrawBatteryIcon(const BatteryReading* r)
{
    const int size = (std::max)(16, GetSystemMetrics(SM_CXSMICON));

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = size;
    bi.bmiHeader.biHeight = -size; // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (!color) return nullptr;

    auto* px = static_cast<uint32_t*>(bits);
    std::fill(px, px + size * size, 0u);

    auto P = [size](double v) { return static_cast<int>(std::lround(v * size / 16.0)); };
    auto Fill = [&](int l, int t, int rgt, int b, uint32_t argb) {
        for (int y = (std::max)(t, 0); y < (std::min)(b, size); ++y)
            for (int x = (std::max)(l, 0); x < (std::min)(rgt, size); ++x)
                px[y * size + x] = argb;
    };

    const uint32_t outline = !r ? 0xFF8C8C8C : TaskbarIsLight() ? 0xFF1E1E1E : 0xFFFFFFFF;
    Fill(0, P(3), P(14), P(13), outline);      // body
    Fill(P(14), P(6), P(16), P(10), outline);  // nub
    Fill(P(1), P(4), P(13), P(12), 0);         // hollow inside

    if (r)
    {
        const uint32_t fill = r->charging || r->full ? 0xFF46A0FF
                            : r->percent <= 15       ? 0xFFEB3C3C
                            : r->percent <= 35       ? 0xFFF5AA1E
                                                     : 0xFF3CC85A;
        const int l = P(2), t = P(5), rgt = P(12), b = P(11);
        const int pct = std::clamp(r->percent, 0, 100);
        int w = static_cast<int>(std::lround((rgt - l) * pct / 100.0));
        if (pct > 0) w = (std::max)(w, 1);
        Fill(l, t, l + w, b, fill);
    }

    // All-zero AND mask; transparency comes from the alpha channel.
    std::vector<BYTE> zeros(((size + 15) / 16) * 2 * size, 0);
    HBITMAP mask = CreateBitmap(size, size, 1, 1, zeros.data());

    ICONINFO ii{TRUE, 0, 0, mask, color};
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(mask);
    DeleteObject(color);
    return icon;
}

// ---------- tray ----------

void AddTrayIcon()
{
    g.nid.cbSize = sizeof(g.nid);
    g.nid.hWnd = g.hwnd;
    g.nid.uID = 1;
    g.nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE | NIF_SHOWTIP;
    g.nid.uCallbackMessage = WM_TRAY;
    Shell_NotifyIconW(NIM_ADD, &g.nid);
    g.nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &g.nid);
}

void SetDisplay(const std::optional<BatteryReading>& r, const std::wstring& text)
{
    g.shown = r;
    g.text = text;

    HICON old = g.icon;
    g.icon = DrawBatteryIcon(r ? &*r : nullptr);
    g.nid.hIcon = g.icon;
    wcsncpy_s(g.nid.szTip, text.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &g.nid);
    if (old) DestroyIcon(old);
}

void OnReading(std::optional<BatteryReading> r)
{
    g.refreshing = false;
    wchar_t buf[256];
    if (r)
    {
        g.last = r;
        GetLocalTime(&g.lastSeen);
        const wchar_t* state = r->full ? L" (fully charged)" : r->charging ? L" (charging)" : L"";
        swprintf_s(buf, L"%s: %s%d%%%s", r->name.c_str(), r->estimated ? L"~" : L"", r->percent, state);
        SetDisplay(r, buf);
    }
    else if (g.last)
    {
        swprintf_s(buf, L"%s: asleep or disconnected\nLast: %d%% at %02d:%02d", g.last->name.c_str(),
                   g.last->percent, g.lastSeen.wHour, g.lastSeen.wMinute);
        SetDisplay(std::nullopt, buf);
    }
    else
    {
        SetDisplay(std::nullopt, L"Mouse not found (asleep, off, or no receiver)");
    }
}

void Refresh()
{
    if (g.refreshing) return;
    g.refreshing = true;
    SetTimer(g.hwnd, TIMER_POLL, kPollMs, nullptr); // restart the 60 s countdown

    HWND hwnd = g.hwnd;
    std::thread([hwnd] {
        auto* result = new std::optional<BatteryReading>();
        try { *result = ReadBattery(); } catch (...) {}
        if (!PostMessageW(hwnd, WM_READING, 0, reinterpret_cast<LPARAM>(result))) delete result;
    }).detach();
}

void ShowMenu(int x, int y)
{
    std::wstring status = g.text;
    std::replace(status.begin(), status.end(), L'\n', L' ');

    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | MF_GRAYED, ID_STATUS, status.c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_REFRESH, L"Refresh now");
    AppendMenuW(m, MF_STRING | (IsAutostartEnabled() ? MF_CHECKED : 0), ID_AUTOSTART, L"Start with Windows");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_QUIT, L"Quit");

    SetForegroundWindow(g.hwnd); // so the menu closes when clicking elsewhere
    UINT cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, x, y, 0, g.hwnd, nullptr);
    PostMessageW(g.hwnd, WM_NULL, 0, 0);
    DestroyMenu(m);

    switch (cmd)
    {
    case ID_REFRESH: Refresh(); break;
    case ID_AUTOSTART: ToggleAutostart(); break;
    case ID_QUIT: DestroyWindow(g.hwnd); break;
    }
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_TRAY:
        switch (LOWORD(lp))
        {
        case NIN_SELECT:
        case NIN_KEYSELECT: Refresh(); break;
        case WM_CONTEXTMENU: ShowMenu(GET_X_LPARAM(wp), GET_Y_LPARAM(wp)); break;
        }
        return 0;

    case WM_READING:
    {
        std::unique_ptr<std::optional<BatteryReading>> r(reinterpret_cast<std::optional<BatteryReading>*>(lp));
        OnReading(std::move(*r));
        return 0;
    }

    case WM_TIMER:
        if (wp == TIMER_SOON) KillTimer(hwnd, TIMER_SOON);
        Refresh();
        return 0;

    case WM_DEVICECHANGE:
        // Receiver or cable plugged/unplugged: check again shortly.
        if (wp == DBT_DEVICEARRIVAL || wp == DBT_DEVICEREMOVECOMPLETE)
            SetTimer(hwnd, TIMER_SOON, kAfterPlugMs, nullptr);
        return TRUE;

    case WM_SETTINGCHANGE:
        // Light/dark taskbar switch: redraw so the outline stays visible.
        if (lp && wcscmp(reinterpret_cast<const wchar_t*>(lp), L"ImmersiveColorSet") == 0)
            SetDisplay(g.shown, g.text);
        return 0;

    case WM_DESTROY:
        Shell_NotifyIconW(NIM_DELETE, &g.nid);
        PostQuitMessage(0);
        return 0;
    }

    if (msg == g.taskbarCreated && msg != 0)
    {
        // Explorer restarted: put the icon back.
        AddTrayIcon();
        SetDisplay(g.shown, g.text);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------- diagnostics ----------

void WriteUtf8File(const std::wstring& path, const std::wstring& text)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), s.data(), n, nullptr, nullptr);
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD written;
    WriteFile(f, s.data(), static_cast<DWORD>(s.size()), &written, nullptr);
    CloseHandle(f);
}

void RunProbe(bool receiversOnly)
{
    std::wstring log;
    auto r = ReadBattery(receiversOnly, [&](const std::wstring& line) { log += line + L"\r\n"; });
    if (r)
    {
        wchar_t buf[256];
        swprintf_s(buf, L"RESULT: name=%s percent=%d charging=%d full=%d estimated=%d voltage=%d\r\n",
                   r->name.c_str(), r->percent, r->charging, r->full, r->estimated, r->voltageMv);
        log += buf;
    }
    else
    {
        log += L"RESULT: no reading\r\n";
    }

    std::wstring path = ExePath();
    path = path.substr(0, path.find_last_of(L'\\') + 1) + L"probe.log";
    WriteUtf8File(path, log);
}
} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int)
{
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool probe = false, receiversOnly = false;
    for (int i = 1; i < argc; ++i)
    {
        if (wcscmp(argv[i], L"--probe") == 0) probe = true;
        if (wcscmp(argv[i], L"--receiver") == 0) receiversOnly = true;
    }
    LocalFree(argv);

    if (probe)
    {
        RunProbe(receiversOnly);
        return 0;
    }

    // Single instance (same name as v1, so the two can't run at the same time).
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"MouseBatteryTray-single-instance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    wc.lpszClassName = L"MouseBatteryTray";
    RegisterClassExW(&wc);

    // Hidden top-level window (not message-only, so it receives broadcasts like TaskbarCreated).
    g.hwnd = CreateWindowExW(0, wc.lpszClassName, L"MouseBattery", WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr,
                             inst, nullptr);
    g.taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    DEV_BROADCAST_DEVICEINTERFACE_W filter{};
    filter.dbcc_size = sizeof(filter);
    filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
    HidD_GetHidGuid(&filter.dbcc_classguid);
    HDEVNOTIFY devNotify = RegisterDeviceNotificationW(g.hwnd, &filter, DEVICE_NOTIFY_WINDOW_HANDLE);

    AddTrayIcon();
    SetDisplay(std::nullopt, L"Looking for mouse…");
    Refresh();

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (devNotify) UnregisterDeviceNotification(devNotify);
    if (g.icon) DestroyIcon(g.icon);
    if (mutex) CloseHandle(mutex);
    return 0;
}
