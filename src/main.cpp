// MouseBattery: tray icon showing a Logitech mouse's battery level. Pure Win32.

#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <dbt.h>
#include <hidsdi.h>
#include <shellscalingapi.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "autostart.h"
#include "drain.h"
#include "hidpp.h"
#include "icons.h"
#include "resource.h"
#include "settings.h"
#include "update.h"

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shcore.lib")

namespace
{
constexpr UINT WM_TRAY = WM_APP + 1;
constexpr UINT WM_READING = WM_APP + 2;
constexpr UINT WM_HIDPP_EVENT = WM_APP + 3;
constexpr UINT WM_UPDATE_RESULT = WM_APP + 4;
constexpr UINT WM_INSTALL_RESULT = WM_APP + 5;
constexpr wchar_t kMutexName[] = L"MouseBatteryTray-single-instance";
constexpr UINT_PTR TIMER_POLL = 1;
constexpr UINT_PTR TIMER_SOON = 2;
constexpr UINT_PTR TIMER_ICON_SIZE = 3; // re-check the icon size once a display change has settled
constexpr UINT kIconSizeCheckMs = 1'000;
// The listener delivers wake-ups and battery changes as they happen; polling is only a fallback.
constexpr UINT kPollMs = 5 * 60'000;
constexpr UINT kAfterPlugMs = 3'000;
constexpr UINT kAfterWakeMs = 1'000;
constexpr UINT kAfterResumeMs = 3'000; // the PC woke up: USB and the receiver need a moment

constexpr int kCriticalPercent = 5;
constexpr int kWarningResetMargin = 5; // re-arm the warning once the level is this far above it

enum MenuId : UINT
{
    ID_STATUS = 100,
    ID_REFRESH,
    ID_AUTOSTART,
    ID_QUIT,
    ID_STYLE_BATTERY,
    ID_STYLE_NUMBER,
    ID_CHECK_UPDATE,
    ID_TRAY_SETTINGS,
    ID_WARN_BASE = 200, // ID_WARN_BASE + percent (0 = off)
};

struct App
{
    HWND hwnd = nullptr;
    NOTIFYICONDATAW nid{};
    HICON icon = nullptr;
    int iconSize = 0; // pixel size the current icon was drawn at
    UINT taskbarCreated = 0;
    bool refreshing = false;

    std::optional<BatteryReading> last;
    SYSTEMTIME lastSeen{};

    std::optional<BatteryReading> shown;
    std::wstring text;

    DrainTracker drain;
    int warned = 0; // 0 = none this discharge, 1 = low warning shown, 2 = critical shown
    bool checkingUpdate = false; // checking or installing; the menu item is greyed meanwhile
    bool installing = false;
    UpdateCheck pendingUpdate;
    HANDLE mutex = nullptr;
    DWORD displayState = 1; // last GUID_CONSOLE_DISPLAY_STATE: 0 off, 1 on, 2 dimmed

    std::unique_ptr<Listener> listener;
} g;

// ---------- system settings ----------

bool TaskbarIsLight()
{
    DWORD v = 0, size = sizeof(v);
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                        L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &size) == ERROR_SUCCESS &&
           v == 1;
}

// Size of a tray icon right now. The tray is on the primary monitor's taskbar. GetSystemMetrics()
// keeps the scaling from sign-in, so after changing it in Settings the icon would be drawn at the
// old size and stretched by Windows (blurry). Ask for the primary monitor's current scaling instead.
int TrayIconSize()
{
    UINT dpiX = 0, dpiY = 0;
    HMONITOR primary = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    if (FAILED(GetDpiForMonitor(primary, MDT_EFFECTIVE_DPI, &dpiX, &dpiY)) || dpiX == 0) dpiX = GetDpiForSystem();
    return (std::max)(16, GetSystemMetricsForDpi(SM_CXSMICON, dpiX));
}

std::wstring ExeDir()
{
    std::wstring p = ExePath();
    return p.substr(0, p.find_last_of(L'\\') + 1);
}

// Checked only if the startup entry launches *this* exe. An entry left behind by an
// older copy elsewhere shows as unchecked, and ticking it points it here.
void ToggleAutostart()
{
    bool on = !autostart::IsEnabled();
    if (!autostart::SetEnabled(on))
        MessageBoxW(g.hwnd, L"Couldn't turn on Start with Windows.", L"MouseBattery",
                    MB_OK | MB_ICONWARNING | MB_SETFOREGROUND | MB_TOPMOST);
}

// ---------- text ----------

// "About 31 h of use left", "About 4 days of use left", ...
std::wstring TimeLeftText(double hours)
{
    wchar_t buf[64];
    if (hours < 1) return L"Less than 1 h of use left";
    if (hours < 48) swprintf_s(buf, L"About %d h of use left", static_cast<int>(std::lround(hours)));
    else swprintf_s(buf, L"About %d days of use left", static_cast<int>(std::lround(hours / 24)));
    return buf;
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

    g.iconSize = TrayIconSize();
    HICON old = g.icon;
    g.icon = MakeTrayIcon(r ? &*r : nullptr, settings::GetIconStyle(), TaskbarIsLight(), g.iconSize);
    g.nid.hIcon = g.icon;
    wcsncpy_s(g.nid.szTip, text.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &g.nid);
    if (old) DestroyIcon(old);
}

void Redraw()
{
    SetDisplay(g.shown, g.text);
}

// Display scaling or layout may have changed: redraw if the tray icon size is different now.
void CheckIconSize()
{
    if (TrayIconSize() != g.iconSize) Redraw();
}

// Windows notification from the tray icon (shown as a toast on Windows 10/11).
void Notify(const std::wstring& title, const std::wstring& text, bool warning = true)
{
    g.nid.uFlags |= NIF_INFO;
    wcsncpy_s(g.nid.szInfoTitle, title.c_str(), _TRUNCATE);
    wcsncpy_s(g.nid.szInfo, text.c_str(), _TRUNCATE);
    g.nid.dwInfoFlags = (warning ? NIIF_WARNING : NIIF_INFO) | NIIF_RESPECT_QUIET_TIME;
    Shell_NotifyIconW(NIM_MODIFY, &g.nid);
    // Don't repeat it with the next icon update.
    g.nid.uFlags &= ~NIF_INFO;
    g.nid.szInfoTitle[0] = g.nid.szInfo[0] = L'\0';
}

void Show(const std::optional<BatteryReading>& r)
{
    wchar_t buf[256];
    if (r)
    {
        g.last = r;
        GetLocalTime(&g.lastSeen);
        const wchar_t* state = r->full ? L" (fully charged)" : r->charging ? L" (charging)" : L"";
        swprintf_s(buf, L"%s: %s%d%%%s", r->name.c_str(), r->estimated ? L"~" : L"", r->percent, state);
        std::wstring text = buf;
        if (!r->charging && !r->full)
        {
            // Until there's enough data (~2 h of use and a 3 % drop), say so instead of showing nothing.
            auto hours = g.drain.HoursLeft(r->percent);
            text += L"\n" + (hours ? TimeLeftText(*hours) : std::wstring(L"Estimating time left…"));
        }
        SetDisplay(r, text);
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

// Low-battery warnings: once at the chosen level and once at 5%, per discharge.
void CheckLowBattery(const BatteryReading& r)
{
    const int threshold = settings::LowWarningPercent();
    if (r.charging || r.full || threshold == 0 || r.percent > threshold + kWarningResetMargin)
    {
        g.warned = 0;
        if (threshold == 0 || r.charging || r.full) return;
    }

    std::wstring hint = L"Charge it soon.";
    if (auto hours = g.drain.HoursLeft(r.percent)) hint = TimeLeftText(*hours) + L".";

    if (g.warned < 2 && r.percent <= kCriticalPercent && threshold > kCriticalPercent)
    {
        g.warned = 2;
        Notify(L"Mouse battery almost empty",
               r.name + L" is at " + std::to_wstring(r.percent) + L"%. Charge it now.");
    }
    else if (g.warned < 1 && r.percent <= threshold)
    {
        g.warned = 1;
        Notify(L"Mouse battery low", r.name + L" is at " + std::to_wstring(r.percent) + L"%. " + hint);
    }
}

// Every new reading, polled or announced by the mouse, goes through here.
void OnBattery(const std::optional<BatteryReading>& r)
{
    if (r)
    {
        g.drain.OnReading(r->percent, r->charging || r->full);
        CheckLowBattery(*r);
    }
    else
    {
        g.drain.OnDisconnected();
    }
    Show(r);
}

void OnReading(const std::optional<BatteryReading>& r)
{
    g.refreshing = false;
    OnBattery(r);
}

void OnHidppEvent(const HidppEvent& e)
{
    switch (e.kind)
    {
    case HidppEvent::Connected:
        // Mouse woke up or was switched on: give it a moment, then read the battery.
        SetTimer(g.hwnd, TIMER_SOON, kAfterWakeMs, nullptr);
        break;
    case HidppEvent::Disconnected:
        // Asleep or switched off: grey icon right away, keeping the last known level in the tooltip.
        if (!g.refreshing) OnBattery(std::nullopt);
        break;
    case HidppEvent::Battery:
        OnBattery(e.reading);
        SetTimer(g.hwnd, TIMER_POLL, kPollMs, nullptr); // fresh data: restart the fallback countdown
        break;
    }
}

// The PC woke up (or its screen came back on): device handles from before may be dead and the
// shown level is stale. Reopen the listener's connections and read the battery again shortly.
void OnSystemResume()
{
    if (g.listener) g.listener->Rescan();
    SetTimer(g.hwnd, TIMER_SOON, kAfterResumeMs, nullptr);
}

void Refresh()
{
    if (g.refreshing) return;
    g.refreshing = true;
    SetTimer(g.hwnd, TIMER_POLL, kPollMs, nullptr); // restart the fallback countdown

    HWND hwnd = g.hwnd;
    std::thread([hwnd] {
        auto* result = new std::optional<BatteryReading>();
        try { *result = ReadBattery(); } catch (...) {}
        if (!PostMessageW(hwnd, WM_READING, 0, reinterpret_cast<LPARAM>(result))) delete result;
    }).detach();
}

void StartUpdateCheck()
{
    if (g.checkingUpdate) return;
    g.checkingUpdate = true;
    HWND hwnd = g.hwnd;
    std::thread([hwnd] {
        auto* result = new UpdateCheck(CheckForUpdate());
        if (!PostMessageW(hwnd, WM_UPDATE_RESULT, 0, reinterpret_cast<LPARAM>(result))) delete result;
    }).detach();
}

void OnUpdateResult(const UpdateCheck& r)
{
    g.checkingUpdate = false;
    const UINT flags = MB_SETFOREGROUND | MB_TOPMOST;
    if (!r.ok)
    {
        MessageBoxW(g.hwnd, (L"Couldn't check for updates.\n\n" + r.error).c_str(), L"MouseBattery",
                    flags | MB_OK | MB_ICONWARNING);
    }
    else if (r.newer && !r.assetUrl.empty())
    {
        std::wstring text = L"MouseBattery " + r.latest + L" is available (you have " + CurrentVersion() +
                            L").\n\nUpdate now? The app restarts by itself.";
        if (MessageBoxW(g.hwnd, text.c_str(), L"MouseBattery", flags | MB_YESNO | MB_ICONINFORMATION) == IDYES)
        {
            g.checkingUpdate = g.installing = true;
            g.pendingUpdate = r;
            HWND hwnd = g.hwnd;
            std::thread([hwnd, r] {
                auto* result = new InstallResult(InstallUpdate(r));
                if (!PostMessageW(hwnd, WM_INSTALL_RESULT, 0, reinterpret_cast<LPARAM>(result))) delete result;
            }).detach();
        }
    }
    else if (r.newer)
    {
        std::wstring text = L"MouseBattery " + r.latest + L" is available (you have " + CurrentVersion() +
                            L").\n\nOpen the download page?";
        if (MessageBoxW(g.hwnd, text.c_str(), L"MouseBattery", flags | MB_YESNO | MB_ICONINFORMATION) == IDYES)
            ShellExecuteW(nullptr, L"open", kReleasesPage, nullptr, nullptr, SW_SHOWNORMAL);
    }
    else
    {
        MessageBoxW(g.hwnd, (L"You're up to date (version " + CurrentVersion() + L").").c_str(), L"MouseBattery",
                    flags | MB_OK | MB_ICONINFORMATION);
    }
}

void OnInstallResult(const InstallResult& r)
{
    g.checkingUpdate = g.installing = false;
    const UINT flags = MB_SETFOREGROUND | MB_TOPMOST;
    if (!r.ok)
    {
        std::wstring text = L"Couldn't install the update. Your current version is unchanged.\n\n" + r.error +
                            L"\n\nOpen the download page instead?";
        if (MessageBoxW(g.hwnd, text.c_str(), L"MouseBattery", flags | MB_YESNO | MB_ICONWARNING) == IDYES)
            ShellExecuteW(nullptr, L"open", kReleasesPage, nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }

    // Let the new version take over: free the single-instance lock, start it, and exit.
    if (g.mutex)
    {
        ReleaseMutex(g.mutex);
        CloseHandle(g.mutex);
        g.mutex = nullptr;
    }
    std::wstring cmd = L"\"" + ExePath() + L"\" --updated";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
    {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    else
    {
        MessageBoxW(g.hwnd, L"MouseBattery was updated. Start it again to use the new version.", L"MouseBattery",
                    flags | MB_OK | MB_ICONINFORMATION);
    }
    DestroyWindow(g.hwnd);
}

void ShowMenu(int x, int y)
{
    HMENU m = CreatePopupMenu();

    // One greyed line per tooltip line (status, time left / last seen).
    size_t start = 0;
    for (;;)
    {
        size_t nl = g.text.find(L'\n', start);
        std::wstring line = g.text.substr(start, nl == std::wstring::npos ? std::wstring::npos : nl - start);
        AppendMenuW(m, MF_STRING | MF_GRAYED, ID_STATUS, line.c_str());
        if (nl == std::wstring::npos) break;
        start = nl + 1;
    }
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_REFRESH, L"Refresh now");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);

    HMENU warn = CreatePopupMenu();
    const int threshold = settings::LowWarningPercent();
    for (int p : settings::kWarningChoices)
    {
        std::wstring label = p == 0 ? L"Off" : L"At " + std::to_wstring(p) + L"%";
        AppendMenuW(warn, MF_STRING, ID_WARN_BASE + p, label.c_str());
        if (p == threshold)
            CheckMenuRadioItem(warn, ID_WARN_BASE + p, ID_WARN_BASE + p, ID_WARN_BASE + p, MF_BYCOMMAND);
    }
    AppendMenuW(m, MF_POPUP, reinterpret_cast<UINT_PTR>(warn), L"Low battery warning");

    HMENU style = CreatePopupMenu();
    AppendMenuW(style, MF_STRING, ID_STYLE_BATTERY, L"Battery");
    AppendMenuW(style, MF_STRING, ID_STYLE_NUMBER, L"Number");
    UINT current = settings::GetIconStyle() == settings::IconStyle::Number ? ID_STYLE_NUMBER : ID_STYLE_BATTERY;
    CheckMenuRadioItem(style, ID_STYLE_BATTERY, ID_STYLE_NUMBER, current, MF_BYCOMMAND);
    AppendMenuW(m, MF_POPUP, reinterpret_cast<UINT_PTR>(style), L"Icon style");

    AppendMenuW(m, MF_STRING | (autostart::IsEnabled() ? MF_CHECKED : 0), ID_AUTOSTART, L"Start with Windows");
    // Whether the icon sits next to the clock or under the ^ arrow is the user's choice in
    // Windows Settings; apps can't set it, so this opens that page.
    AppendMenuW(m, MF_STRING, ID_TRAY_SETTINGS, L"Show next to the clock…");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g.checkingUpdate ? MF_GRAYED : 0), ID_CHECK_UPDATE,
                g.installing       ? L"Updating…"
                : g.checkingUpdate ? L"Checking for updates…"
                                   : L"Check for updates…");
    AppendMenuW(m, MF_STRING, ID_QUIT, L"Quit");

    SetForegroundWindow(g.hwnd); // so the menu closes when clicking elsewhere
    UINT cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, x, y, 0, g.hwnd, nullptr);
    PostMessageW(g.hwnd, WM_NULL, 0, 0);
    DestroyMenu(m); // also destroys the submenus

    if (cmd >= ID_WARN_BASE && cmd <= ID_WARN_BASE + 100)
    {
        settings::SetLowWarningPercent(static_cast<int>(cmd - ID_WARN_BASE));
        g.warned = 0;
        if (g.shown) CheckLowBattery(*g.shown); // warn right away if already below the new level
        return;
    }
    switch (cmd)
    {
    case ID_REFRESH: Refresh(); break;
    case ID_STYLE_BATTERY: settings::SetIconStyle(settings::IconStyle::Battery); Redraw(); break;
    case ID_STYLE_NUMBER: settings::SetIconStyle(settings::IconStyle::Number); Redraw(); break;
    case ID_AUTOSTART: ToggleAutostart(); break;
    case ID_CHECK_UPDATE: StartUpdateCheck(); break;
    case ID_TRAY_SETTINGS:
        MessageBoxW(g.hwnd,
                    L"Windows decides which icons sit next to the clock.\n\nIn the Settings page that opens, expand "
                    L"\"Other system tray icons\" and switch MouseBattery on (or off to move it under the ^ arrow).",
                    L"MouseBattery", MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND | MB_TOPMOST);
        ShellExecuteW(nullptr, L"open", L"ms-settings:taskbar", nullptr, nullptr, SW_SHOWNORMAL);
        break;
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
        OnReading(*r);
        return 0;
    }

    case WM_HIDPP_EVENT:
    {
        std::unique_ptr<HidppEvent> e(reinterpret_cast<HidppEvent*>(lp));
        OnHidppEvent(*e);
        return 0;
    }

    case WM_UPDATE_RESULT:
    {
        std::unique_ptr<UpdateCheck> r(reinterpret_cast<UpdateCheck*>(lp));
        OnUpdateResult(*r);
        return 0;
    }

    case WM_INSTALL_RESULT:
    {
        std::unique_ptr<InstallResult> r(reinterpret_cast<InstallResult*>(lp));
        OnInstallResult(*r);
        return 0;
    }

    case WM_TIMER:
        if (wp == TIMER_ICON_SIZE)
        {
            KillTimer(hwnd, TIMER_ICON_SIZE);
            CheckIconSize();
            return 0;
        }
        if (wp == TIMER_SOON) KillTimer(hwnd, TIMER_SOON);
        Refresh();
        return 0;

    case WM_DPICHANGED:
    case WM_DISPLAYCHANGE:
        // Scaling or resolution changed: check now, and again once Windows has settled.
        CheckIconSize();
        SetTimer(hwnd, TIMER_ICON_SIZE, kIconSizeCheckMs, nullptr);
        return 0;

    case WM_DEVICECHANGE:
        // Receiver or cable plugged/unplugged: check again shortly.
        if (wp == DBT_DEVICEARRIVAL || wp == DBT_DEVICEREMOVECOMPLETE)
        {
            SetTimer(hwnd, TIMER_SOON, kAfterPlugMs, nullptr);
            if (g.listener) g.listener->Rescan();
        }
        return TRUE;

    case WM_POWERBROADCAST:
        switch (wp)
        {
        case PBT_APMSUSPEND:
            g.drain.OnDisconnected(); // time asleep isn't time in use
            break;
        case PBT_APMRESUMEAUTOMATIC: // classic sleep / hibernate
            OnSystemResume();
            break;
        case PBT_POWERSETTINGCHANGE:
        {
            // Modern Standby PCs don't always send the messages above; the screen coming back on does.
            const auto* ps = reinterpret_cast<const POWERBROADCAST_SETTING*>(lp);
            if (ps && ps->PowerSetting == GUID_CONSOLE_DISPLAY_STATE && ps->DataLength >= sizeof(DWORD))
            {
                DWORD state = *reinterpret_cast<const DWORD*>(ps->Data);
                if (state == 1 && g.displayState == 0) OnSystemResume();
                g.displayState = state;
            }
            break;
        }
        }
        return TRUE;

    case WM_SETTINGCHANGE:
        // Light/dark taskbar switch: redraw so the outline stays visible.
        if (lp && wcscmp(reinterpret_cast<const wchar_t*>(lp), L"ImmersiveColorSet") == 0) Redraw();
        // Scaling changes also arrive here; check the size once things have settled.
        SetTimer(hwnd, TIMER_ICON_SIZE, kIconSizeCheckMs, nullptr);
        return 0;

    case WM_DESTROY:
        g.listener.reset(); // stops and joins the listener thread
        Shell_NotifyIconW(NIM_DELETE, &g.nid);
        PostQuitMessage(0);
        return 0;
    }

    if (msg == g.taskbarCreated && msg != 0)
    {
        // Explorer restarted: put the icon back.
        AddTrayIcon();
        Redraw();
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
        swprintf_s(buf, L"RESULT: name=%s type=%d percent=%d charging=%d full=%d estimated=%d voltage=%d\r\n",
                   r->name.c_str(), r->kind, r->percent, r->charging, r->full, r->estimated, r->voltageMv);
        log += buf;
    }
    else
    {
        log += L"RESULT: no reading\r\n";
    }
    WriteUtf8File(ExeDir() + L"probe.log", log);
}

// Logs listener events with timestamps to listen.log next to the exe for `seconds`.
void RunListen(int seconds)
{
    const std::wstring path = ExeDir() + L"listen.log";

    std::mutex m;
    std::wstring log;
    auto add = [&](const std::wstring& line) {
        SYSTEMTIME t;
        GetLocalTime(&t);
        wchar_t ts[16];
        swprintf_s(ts, L"%02d:%02d:%02d ", t.wHour, t.wMinute, t.wSecond);
        std::lock_guard lock(m);
        log += ts + line + L"\r\n";
        WriteUtf8File(path, log); // rewrite each time so progress is visible while running
    };

    auto r = ReadBattery(false, nullptr); // teaches the listener which battery feature to watch
    add(r ? L"Initial reading: " + std::to_wstring(r->percent) + L"%" : L"Initial reading: none");

    {
        Listener listener([&](const HidppEvent&) {}, add);
        Sleep(static_cast<DWORD>(seconds) * 1000);
    }
    add(L"Done");
}
} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int)
{
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool probe = false, receiversOnly = false, preview = false, checkUpdate = false, updated = false;
    int previewSize = 0; // --preview [size]: 0 = this display's tray icon size
    int listenSeconds = 0;
    const wchar_t* autostartArg = nullptr; // --autostart on|off|status
    for (int i = 1; i < argc; ++i)
    {
        if (wcscmp(argv[i], L"--autostart") == 0)
            autostartArg = (i + 1 < argc) ? argv[i + 1] : L"status";
        if (wcscmp(argv[i], L"--probe") == 0) probe = true;
        if (wcscmp(argv[i], L"--receiver") == 0) receiversOnly = true;
        if (wcscmp(argv[i], L"--preview") == 0)
        {
            preview = true;
            if (i + 1 < argc && _wtoi(argv[i + 1]) > 0) previewSize = std::clamp(_wtoi(argv[i + 1]), 16, 64);
        }
        if (wcscmp(argv[i], L"--check-update") == 0) checkUpdate = true;
        if (wcscmp(argv[i], L"--updated") == 0) updated = true;
        if (wcscmp(argv[i], L"--listen") == 0)
            listenSeconds = (i + 1 < argc) ? (std::max)(1, _wtoi(argv[i + 1])) : 60;
    }
    std::wstring autostartMode = autostartArg ? autostartArg : L"";
    LocalFree(argv);

    if (!autostartMode.empty())
    {
        bool ok = true;
        if (autostartMode == L"on") ok = autostart::SetEnabled(true);
        if (autostartMode == L"off") ok = autostart::SetEnabled(false);
        WriteUtf8File(ExeDir() + L"autostart.log", std::wstring(ok ? L"ok" : L"failed") + L"\r\nstate=" +
                                                       autostart::Describe() + L"\r\n");
        return ok ? 0 : 1;
    }

    if (probe)
    {
        RunProbe(receiversOnly);
        return 0;
    }
    if (listenSeconds)
    {
        RunListen(listenSeconds);
        return 0;
    }
    if (checkUpdate)
    {
        UpdateCheck r = CheckForUpdate();
        std::wstring log = L"current=" + CurrentVersion() + L"\r\n";
        log += r.ok ? L"latest=" + r.latest + L"\r\nnewer=" + (r.newer ? L"yes" : L"no") + L"\r\nasset=" +
                          r.assetUrl + L"\r\nsha256=" + r.sha256 + L"\r\n"
                    : L"error=" + r.error + L"\r\n";
        WriteUtf8File(ExeDir() + L"update.log", log);
        return 0;
    }
    if (preview)
    {
        WriteIconPreview(ExeDir() + L"preview.bmp",
                         previewSize ? previewSize : TrayIconSize());
        return 0;
    }

    // Single instance (same name as v1, so the two can't run at the same time).
    // After a self-update the previous version may still be closing: wait for it briefly.
    g.mutex = CreateMutexW(nullptr, FALSE, kMutexName);
    if (!g.mutex) return 0;
    DWORD wait = WaitForSingleObject(g.mutex, updated ? 10'000 : 0);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED)
    {
        CloseHandle(g.mutex);
        return 0;
    }
    if (updated) std::thread(CleanUpAfterUpdate).detach();
    std::thread(autostart::MigrateToTask).detach(); // older versions used the slower Run entry

    g.drain.Load();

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
    HPOWERNOTIFY displayNotify =
        RegisterPowerSettingNotification(g.hwnd, &GUID_CONSOLE_DISPLAY_STATE, DEVICE_NOTIFY_WINDOW_HANDLE);

    AddTrayIcon();
    SetDisplay(std::nullopt, L"Looking for mouse…");
    if (updated) Notify(L"MouseBattery updated", L"Now running version " + CurrentVersion() + L".", false);
    Refresh();

    HWND hwnd = g.hwnd;
    g.listener = std::make_unique<Listener>([hwnd](const HidppEvent& e) {
        auto* copy = new HidppEvent(e);
        if (!PostMessageW(hwnd, WM_HIDPP_EVENT, 0, reinterpret_cast<LPARAM>(copy))) delete copy;
    });

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (devNotify) UnregisterDeviceNotification(devNotify);
    if (displayNotify) UnregisterPowerSettingNotification(displayNotify);
    if (g.icon) DestroyIcon(g.icon);
    if (g.mutex)
    {
        ReleaseMutex(g.mutex);
        CloseHandle(g.mutex);
    }
    return 0;
}
