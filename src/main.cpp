// MouseBattery: tray icon showing the battery level of a wireless mouse (or another device
// picked in the menu). Pure Win32.

#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <dbt.h>
#include <hidsdi.h>

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "activity.h"
#include "autostart.h"
#include "devices.h"
#include "diagnostics.h"
#include "drain.h"
#include "hidpp.h"
#include "icons.h"
#include "resource.h"
#include "settings.h"
#include "text.h"
#include "update.h"
#include "winutil.h"
#include "xbox.h"

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "hid.lib")

namespace
{
constexpr UINT WM_TRAY = WM_APP + 1;
constexpr UINT WM_SCAN_RESULT = WM_APP + 2;
constexpr UINT WM_SOURCE_EVENT = WM_APP + 3;
constexpr UINT WM_UPDATE_RESULT = WM_APP + 4;
constexpr UINT WM_INSTALL_RESULT = WM_APP + 5;
constexpr wchar_t kMutexName[] = L"MouseBatteryTray-single-instance";
constexpr wchar_t kAppName[] = L"MouseBattery";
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
    ID_FORGET_DEVICES,
    ID_WARN_BASE = 200,   // ID_WARN_BASE + percent (0 = off)
    ID_DEVICE_AUTO = 400, // "Automatic"; the devices follow it: ID_DEVICE_AUTO + 1 + index
    ID_DEVICE_LAST = 499,
};
// Menu id ranges must not overlap (2.7.0 read "Automatic" as "warn at 100 %").
static_assert(ID_FORGET_DEVICES < ID_WARN_BASE);
static_assert(ID_WARN_BASE + 100 < ID_DEVICE_AUTO);

// Per-device state that isn't about choosing what to show.
struct PerDevice
{
    DrainTracker drain;
    int warned = 0; // 0 = none this discharge, 1 = low warning shown, 2 = critical shown
};

// What one refresh found, per source (its id prefix and the devices that answered).
using ScanResult = std::vector<std::pair<std::wstring, std::vector<BatteryReading>>>;

struct App
{
    HWND hwnd = nullptr;
    NOTIFYICONDATAW nid{};
    HICON icon = nullptr;
    int iconSize = 0; // pixel size the current icon was drawn at
    UINT taskbarCreated = 0;
    bool refreshing = false;
    bool scannedOnce = false;

    std::optional<BatteryReading> shown; // what the icon shows (empty = grey)
    std::wstring text;                   // tooltip

    DeviceManager devices;
    std::map<std::wstring, PerDevice> per; // by device id
    std::vector<std::shared_ptr<BatterySource>> sources;

    ActivityFilter activity;                                   // which input device is in use
    bool listeningForInput = false;                            // only while "Automatic" is selected
    std::map<HANDLE, std::pair<USHORT, USHORT>> inputDevices;  // raw input handle -> vendor/product id

    bool checkingUpdate = false; // checking or installing; the menu item is greyed meanwhile
    bool installing = false;
    UpdateCheck pendingUpdate;
    UniqueHandle mutex; // single-instance lock, held while running
    DWORD displayState = 1; // last GUID_CONSOLE_DISPLAY_STATE: 0 off, 1 on, 2 dimmed
} g;

// Lets another copy start (after a self-update, or once this one exits).
void ReleaseInstanceLock()
{
    if (!g.mutex) return;
    ReleaseMutex(g.mutex.get());
    g.mutex.reset();
}

// ---------- dialogs ----------

void Tell(const std::wstring& message, UINT icon = MB_ICONINFORMATION)
{
    MessageBoxW(g.hwnd, message.c_str(), kAppName, MB_OK | icon | MB_SETFOREGROUND | MB_TOPMOST);
}

bool Ask(const std::wstring& question, UINT icon = MB_ICONINFORMATION)
{
    return MessageBoxW(g.hwnd, question.c_str(), kAppName, MB_YESNO | icon | MB_SETFOREGROUND | MB_TOPMOST) == IDYES;
}

void OpenReleasesPage()
{
    ShellExecuteW(nullptr, L"open", kReleasesPage, nullptr, nullptr, SW_SHOWNORMAL);
}

// Checked only if the startup entry launches *this* exe. An entry left behind by an
// older copy elsewhere shows as unchecked, and ticking it points it here.
void ToggleAutostart()
{
    if (!autostart::SetEnabled(!autostart::IsEnabled())) Tell(L"Couldn't turn on Start with Windows.", MB_ICONWARNING);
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

void SetDisplay(const std::optional<BatteryReading>& r, const std::wstring& tip)
{
    g.shown = r;
    g.text = tip;

    g.iconSize = TrayIconSize();
    HICON old = g.icon;
    g.icon = MakeTrayIcon(r ? &*r : nullptr, settings::GetIconStyle(), TaskbarIsLight(), g.iconSize);
    g.nid.hIcon = g.icon;
    wcsncpy_s(g.nid.szTip, tip.c_str(), _TRUNCATE);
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
void Notify(const text::Notification& n, bool warning = true)
{
    g.nid.uFlags |= NIF_INFO;
    wcsncpy_s(g.nid.szInfoTitle, n.title.c_str(), _TRUNCATE);
    wcsncpy_s(g.nid.szInfo, n.body.c_str(), _TRUNCATE);
    g.nid.dwInfoFlags = (warning ? NIIF_WARNING : NIIF_INFO) | NIIF_RESPECT_QUIET_TIME;
    Shell_NotifyIconW(NIM_MODIFY, &g.nid);
    // Don't repeat it with the next icon update.
    g.nid.uFlags &= ~NIF_INFO;
    g.nid.szInfoTitle[0] = g.nid.szInfo[0] = L'\0';
}

// "14:05" if today, otherwise the short date and time.
std::wstring WhenText(uint64_t fileTime)
{
    FILETIME utc{static_cast<DWORD>(fileTime), static_cast<DWORD>(fileTime >> 32)};
    SYSTEMTIME st{}, local{}, today{};
    if (!FileTimeToSystemTime(&utc, &st) || !SystemTimeToTzSpecificLocalTime(nullptr, &st, &local)) return L"";
    GetLocalTime(&today);
    wchar_t buf[64];
    swprintf_s(buf, L"%02d:%02d", local.wHour, local.wMinute);
    if (local.wYear == today.wYear && local.wMonth == today.wMonth && local.wDay == today.wDay) return buf;
    wchar_t date[32] = L"";
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &local, nullptr, date, 32, nullptr);
    return std::wstring(date) + L" " + buf;
}

// ---------- devices ----------

// Drain tracker and warning state of a device, created on first use.
PerDevice& Per(const std::wstring& id, DeviceKind kind)
{
    auto it = g.per.find(id);
    if (it == g.per.end())
    {
        // The first mouse takes over the estimate saved by versions before 2.7.
        it = g.per.emplace(id, PerDevice{DrainTracker(settings::LoadDrain(id, IsPointing(kind)))}).first;
    }
    return it->second;
}

// Shows the selected device (or automatic's pick) in the icon and tooltip.
void Show()
{
    const DeviceInfo* d = g.devices.Shown();
    std::optional<double> hours;
    if (d && d->reading && text::WantsTimeLeft(*d->reading))
        hours = Per(d->id, d->kind).drain.HoursLeft(d->reading->percent);
    const std::wstring tip = text::Tooltip(d, hours, d ? WhenText(d->lastSeen) : L"");
    SetDisplay(d ? d->reading : std::nullopt, tip);
}

void ListenForInput(bool on);

// After any change to the devices: remember them and update the icon.
void DevicesChanged()
{
    settings::SaveDevices(g.devices);
    if (g.scannedOnce) Show();
    ListenForInput(g.devices.IsAutomatic()); // only "Automatic" follows the device in use
}

// Low-battery warnings: once at the chosen level and once at 5%, per discharge, for every device
// (a dying controller matters even while the icon shows the mouse).
void CheckLowBattery(const BatteryReading& r)
{
    PerDevice& p = Per(r.id, r.kind);
    const int threshold = settings::LowWarningPercent();
    if (r.charging || r.full || threshold == 0 || r.percent > threshold + kWarningResetMargin)
    {
        p.warned = 0;
        if (threshold == 0 || r.charging || r.full) return;
    }

    const bool critical = p.warned < 2 && r.percent <= kCriticalPercent && threshold > kCriticalPercent;
    if (!critical && !(p.warned < 1 && r.percent <= threshold)) return;
    p.warned = critical ? 2 : 1;
    Notify(text::LowBattery(r, critical, r.coarse ? std::nullopt : p.drain.HoursLeft(r.percent)));
}

// Every new reading of a device, from a scan or announced by the device, goes through here.
void Track(const BatteryReading& r)
{
    if (!r.coarse)
    {
        DrainTracker& drain = Per(r.id, r.kind).drain;
        if (drain.OnReading(r.percent, r.charging || r.full, NowFileTime())) settings::SaveDrain(r.id, drain.State());
    }
    CheckLowBattery(r);
}

// A device stopped answering: time asleep isn't time in use.
void Untrack(const std::wstring& id)
{
    auto it = g.per.find(id);
    if (it != g.per.end()) it->second.drain.OnDisconnected();
}

void OnScanResult(const ScanResult& result)
{
    g.refreshing = false;
    const uint64_t now = NowFileTime();
    for (const auto& [prefix, found] : result)
    {
        for (const DeviceInfo* d : g.devices.ForMenu())
        {
            bool answered = std::any_of(found.begin(), found.end(), [&](const BatteryReading& r) { return r.id == d->id; });
            if (d->reading && !answered && d->id.compare(0, prefix.size(), prefix) == 0) Untrack(d->id);
        }
        for (const auto& r : found) Track(r);
        g.devices.ApplyScan(prefix, found, now);
    }
    g.scannedOnce = true;
    DevicesChanged();
}

void OnSourceEvent(const SourceEvent& e)
{
    switch (e.kind)
    {
    case SourceEvent::Connected:
        // A device woke up or was switched on: give it a moment, then read the batteries.
        SetTimer(g.hwnd, TIMER_SOON, kAfterWakeMs, nullptr);
        break;
    case SourceEvent::Disconnected:
        // Asleep or switched off: grey right away (if shown), keeping the last level in the tooltip.
        if (g.refreshing) break; // the scan in progress will tell
        Untrack(e.id);
        g.devices.OnDisconnected(e.id);
        DevicesChanged();
        break;
    case SourceEvent::Battery:
        Track(e.reading);
        g.devices.OnReading(e.reading, NowFileTime());
        DevicesChanged();
        SetTimer(g.hwnd, TIMER_POLL, kPollMs, nullptr); // fresh data: restart the fallback countdown
        break;
    }
}

void Refresh()
{
    if (g.refreshing) return;
    g.refreshing = true;
    SetTimer(g.hwnd, TIMER_POLL, kPollMs, nullptr); // restart the fallback countdown

    std::thread([hwnd = g.hwnd, sources = g.sources] {
        ScanResult result;
        for (const auto& s : sources)
        {
            std::vector<BatteryReading> found;
            try { found = s->Scan(nullptr); } catch (...) {}
            result.emplace_back(s->Prefix(), std::move(found));
        }
        PostOwned(hwnd, WM_SCAN_RESULT, std::move(result));
    }).detach();
}

// The PC woke up (or its screen came back on): device handles from before may be dead and the
// shown level is stale. Reopen the sources' connections and read the batteries again shortly.
void OnSystemResume()
{
    for (auto& s : g.sources) s->Rescan();
    SetTimer(g.hwnd, TIMER_SOON, kAfterResumeMs, nullptr);
}

// ---------- last used device ----------

// Vendor/product id of a raw input device (0/0 if its path has none), remembered per handle.
std::pair<USHORT, USHORT> InputDeviceIds(HANDLE device)
{
    auto it = g.inputDevices.find(device);
    if (it != g.inputDevices.end()) return it->second;
    wchar_t name[512] = L"";
    UINT len = 512;
    std::pair<USHORT, USHORT> ids{};
    if (GetRawInputDeviceInfoW(device, RIDI_DEVICENAME, name, &len) != static_cast<UINT>(-1))
        text::ParseVidPid(name, ids.first, ids.second);
    return g.inputDevices[device] = ids;
}

// Mouse or controller input (also while a game has the focus). Only which device it came from is
// looked at, never what was pressed or where the pointer went.
void OnRawInput(HRAWINPUT input)
{
    RAWINPUTHEADER hdr{};
    UINT size = sizeof(hdr);
    if (GetRawInputData(input, RID_HEADER, &hdr, &size, sizeof(RAWINPUTHEADER)) == static_cast<UINT>(-1)) return;
    if (!g.activity.OnInput(reinterpret_cast<uintptr_t>(hdr.hDevice), GetTickCount64())) return;

    // Another device is in use now: if it's one of ours, "Automatic" follows it.
    auto [vid, pid] = InputDeviceIds(hdr.hDevice);
    for (const auto& s : g.sources)
    {
        std::wstring id = vid ? s->IdForInput(vid, pid) : L"";
        if (id.empty()) continue;
        if (g.devices.OnActivity(id)) DevicesChanged();
        return;
    }
    // Not a device we know (yet, e.g. right after start): try again with its next burst.
    g.activity.Forget();
}

void ListenForInput(bool on)
{
    if (on == g.listeningForInput) return;
    g.listeningForInput = on;
    if (on) g.activity.Forget(); // the device in use now takes over with its next burst
    RegisterInputSink(on ? g.hwnd : nullptr);
}

// ---------- updates ----------

void StartUpdateCheck()
{
    if (g.checkingUpdate) return;
    g.checkingUpdate = true;
    std::thread([hwnd = g.hwnd] { PostOwned(hwnd, WM_UPDATE_RESULT, CheckForUpdate()); }).detach();
}

void OnUpdateResult(const UpdateCheck& r)
{
    g.checkingUpdate = false;
    const std::wstring available =
        L"MouseBattery " + r.latest + L" is available (you have " + CurrentVersion() + L").\n\n";
    if (!r.ok)
    {
        Tell(L"Couldn't check for updates.\n\n" + r.error, MB_ICONWARNING);
    }
    else if (r.newer && !r.assetUrl.empty())
    {
        if (!Ask(available + L"Update now? The app restarts by itself.")) return;
        g.checkingUpdate = g.installing = true;
        g.pendingUpdate = r;
        std::thread([hwnd = g.hwnd, r] { PostOwned(hwnd, WM_INSTALL_RESULT, InstallUpdate(r)); }).detach();
    }
    else if (r.newer)
    {
        if (Ask(available + L"Open the download page?")) OpenReleasesPage();
    }
    else
    {
        Tell(L"You're up to date (version " + CurrentVersion() + L").");
    }
}

void OnInstallResult(const InstallResult& r)
{
    g.checkingUpdate = g.installing = false;
    if (!r.ok)
    {
        if (Ask(L"Couldn't install the update. Your current version is unchanged.\n\n" + r.error +
                    L"\n\nOpen the download page instead?",
                MB_ICONWARNING))
            OpenReleasesPage();
        return;
    }

    // Let the new version take over: free the single-instance lock, start it, and exit.
    ReleaseInstanceLock();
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
        Tell(L"MouseBattery was updated. Start it again to use the new version.");
    }
    DestroyWindow(g.hwnd);
}

// ---------- menu ----------

// Devices submenu: Automatic, then every known device with its level; a dot marks the choice.
// Returns the device ids in menu order (ID_DEVICE_AUTO + 1 + index).
std::vector<std::wstring> AddDevicesMenu(HMENU parent)
{
    HMENU sub = CreatePopupMenu();
    std::vector<std::wstring> ids;

    const DeviceInfo* pick = g.devices.AutomaticPick();
    std::wstring autoLabel = L"Automatic";
    if (pick) autoLabel += L"\t" + pick->name;
    AppendMenuW(sub, MF_STRING, ID_DEVICE_AUTO, autoLabel.c_str());

    auto list = g.devices.ForMenu();
    if (!list.empty()) AppendMenuW(sub, MF_SEPARATOR, 0, nullptr);
    UINT checked = ID_DEVICE_AUTO;
    bool anyAsleep = false;
    for (const DeviceInfo* d : list)
    {
        if (ids.size() >= ID_DEVICE_LAST - ID_DEVICE_AUTO) break;
        const UINT id = ID_DEVICE_AUTO + 1 + static_cast<UINT>(ids.size());
        ids.push_back(d->id);
        AppendMenuW(sub, MF_STRING, id, (text::MenuName(*d, list) + L"\t" + text::MenuStatus(*d)).c_str());
        if (!g.devices.IsAutomatic() && g.devices.SelectedSetting() == d->id) checked = id;
        anyAsleep |= !d->reading;
    }
    CheckMenuRadioItem(sub, ID_DEVICE_AUTO, ID_DEVICE_AUTO + static_cast<UINT>(ids.size()), checked, MF_BYCOMMAND);

    AppendMenuW(sub, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(sub, MF_STRING | (anyAsleep ? 0 : MF_GRAYED), ID_FORGET_DEVICES, L"Forget devices not connected");

    AppendMenuW(parent, MF_POPUP, reinterpret_cast<UINT_PTR>(sub), L"Devices");
    return ids;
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
    const std::vector<std::wstring> deviceIds = AddDevicesMenu(m);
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

    const bool isWarnChoice = std::any_of(std::begin(settings::kWarningChoices), std::end(settings::kWarningChoices),
                                          [&](int p) { return cmd == ID_WARN_BASE + static_cast<UINT>(p); });
    if (isWarnChoice)
    {
        settings::SetLowWarningPercent(static_cast<int>(cmd - ID_WARN_BASE));
        // Warn right away about any device already below the new level.
        for (auto& [id, p] : g.per) p.warned = 0;
        for (const DeviceInfo* d : g.devices.ForMenu())
            if (d->reading) CheckLowBattery(*d->reading);
        return;
    }
    if (cmd == ID_DEVICE_AUTO)
    {
        g.devices.SelectAutomatic();
        DevicesChanged();
        return;
    }
    if (cmd > ID_DEVICE_AUTO && cmd <= ID_DEVICE_AUTO + deviceIds.size())
    {
        g.devices.Select(deviceIds[cmd - ID_DEVICE_AUTO - 1]);
        DevicesChanged();
        return;
    }
    switch (cmd)
    {
    case ID_FORGET_DEVICES: g.devices.ForgetDisconnected(); DevicesChanged(); break;
    case ID_REFRESH: Refresh(); break;
    case ID_STYLE_BATTERY: settings::SetIconStyle(settings::IconStyle::Battery); Redraw(); break;
    case ID_STYLE_NUMBER: settings::SetIconStyle(settings::IconStyle::Number); Redraw(); break;
    case ID_AUTOSTART: ToggleAutostart(); break;
    case ID_CHECK_UPDATE: StartUpdateCheck(); break;
    case ID_QUIT: DestroyWindow(g.hwnd); break;
    }
}

// ---------- window ----------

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

    case WM_SCAN_RESULT: OnScanResult(*TakePosted<ScanResult>(lp)); return 0;
    case WM_SOURCE_EVENT: OnSourceEvent(*TakePosted<SourceEvent>(lp)); return 0;
    case WM_UPDATE_RESULT: OnUpdateResult(*TakePosted<UpdateCheck>(lp)); return 0;
    case WM_INSTALL_RESULT: OnInstallResult(*TakePosted<InstallResult>(lp)); return 0;

    case WM_INPUT:
        OnRawInput(reinterpret_cast<HRAWINPUT>(lp));
        return DefWindowProcW(hwnd, msg, wp, lp); // frees the input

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
            for (auto& s : g.sources) s->Rescan();
            g.inputDevices.clear(); // raw input handles may be reused for other devices
        }
        return TRUE;

    case WM_POWERBROADCAST:
        switch (wp)
        {
        case PBT_APMSUSPEND:
            for (auto& [id, p] : g.per) p.drain.OnDisconnected(); // time asleep isn't time in use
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
        ListenForInput(false);
        g.sources.clear(); // stops their background threads (once no scan is using them)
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
} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int)
{
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const std::optional<int> diagnostics = RunDiagnostics(argc, argv);
    bool updated = false; // started by a self-update
    for (int i = 1; i < argc; ++i) updated |= wcscmp(argv[i], L"--updated") == 0;
    LocalFree(argv);
    if (diagnostics) return *diagnostics;

    // Single instance (same name as v1, so the two can't run at the same time).
    // After a self-update the previous version may still be closing: wait for it briefly.
    g.mutex.reset(CreateMutexW(nullptr, FALSE, kMutexName));
    if (!g.mutex) return 0;
    DWORD wait = WaitForSingleObject(g.mutex.get(), updated ? 10'000 : 0);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) return 0; // another copy is running
    if (updated) std::thread(CleanUpAfterUpdate).detach();
    std::thread(autostart::MigrateToTask).detach(); // older versions used the slower Run entry

    settings::LoadDevices(g.devices);

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    wc.lpszClassName = L"MouseBatteryTray";
    RegisterClassExW(&wc);

    // Hidden top-level window (not message-only, so it receives broadcasts like TaskbarCreated).
    g.hwnd = CreateWindowExW(0, wc.lpszClassName, kAppName, WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, inst,
                             nullptr);
    g.taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    DEV_BROADCAST_DEVICEINTERFACE_W filter{};
    filter.dbcc_size = sizeof(filter);
    filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
    HidD_GetHidGuid(&filter.dbcc_classguid);
    HDEVNOTIFY devNotify = RegisterDeviceNotificationW(g.hwnd, &filter, DEVICE_NOTIFY_WINDOW_HANDLE);
    HPOWERNOTIFY displayNotify =
        RegisterPowerSettingNotification(g.hwnd, &GUID_CONSOLE_DISPLAY_STATE, DEVICE_NOTIFY_WINDOW_HANDLE);

    AddTrayIcon();
    SetDisplay(std::nullopt, L"Looking for devices…");
    if (updated) Notify({L"MouseBattery updated", L"Now running version " + CurrentVersion() + L"."}, false);

    // Battery sources. Their events arrive on background threads: hand them to the UI thread.
    auto post = [hwnd = g.hwnd](const SourceEvent& e) { PostOwned(hwnd, WM_SOURCE_EVENT, e); };
    g.sources.push_back(MakeLogitechSource(post));
    g.sources.push_back(MakeXboxSource(post));
    Refresh();
    ListenForInput(g.devices.IsAutomatic());

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (devNotify) UnregisterDeviceNotification(devNotify);
    if (displayNotify) UnregisterPowerSettingNotification(displayNotify);
    if (g.icon) DestroyIcon(g.icon);
    ReleaseInstanceLock();
    return 0;
}
