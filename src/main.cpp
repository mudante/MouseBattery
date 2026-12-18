// MouseBattery: tray icon showing the battery level of a wireless mouse (or another device
// picked in the menu). Pure Win32.

#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <dbt.h>
#include <hidsdi.h>
#include <shellscalingapi.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "activity.h"
#include "autostart.h"
#include "devices.h"
#include "drain.h"
#include "hidpp.h"
#include "icons.h"
#include "resource.h"
#include "settings.h"
#include "update.h"
#include "xbox.h"

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shcore.lib")

namespace
{
constexpr UINT WM_TRAY = WM_APP + 1;
constexpr UINT WM_SCAN_RESULT = WM_APP + 2;
constexpr UINT WM_SOURCE_EVENT = WM_APP + 3;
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
    ID_FORGET_DEVICES,
    ID_WARN_BASE = 200,   // ID_WARN_BASE + percent (0 = off)
    ID_DEVICE_AUTO = 400, // "Automatic"; the devices follow it: ID_DEVICE_AUTO + 1 + index
    ID_DEVICE_LAST = 499,
};
// Menu id ranges must not overlap (2.7.0 read "Automatic" as "warn at 100 %").
static_assert(ID_FORGET_DEVICES < ID_WARN_BASE);
static_assert(ID_WARN_BASE + 100 < ID_DEVICE_AUTO);

// Registry values (under HKCU\Software\MouseBattery).
constexpr wchar_t kDevicesValue[] = L"Devices";           // DeviceManager::SaveKnown()
constexpr wchar_t kSelectedValue[] = L"SelectedDevice";   // empty = automatic
constexpr wchar_t kPointingSeenValue[] = L"PointingDeviceSeen";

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
    HANDLE mutex = nullptr;
    DWORD displayState = 1; // last GUID_CONSOLE_DISPLAY_STATE: 0 off, 1 on, 2 dimmed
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

uint64_t Now()
{
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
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

// Drain tracker and warning state of a device, created on first use.
PerDevice& Per(const std::wstring& id, DeviceKind kind)
{
    auto it = g.per.find(id);
    if (it == g.per.end())
    {
        it = g.per.emplace(id, PerDevice{DrainTracker(id)}).first;
        it->second.drain.Load(IsPointing(kind)); // the first mouse takes over the estimate from before 2.7
    }
    return it->second;
}

// Shows the selected device (or automatic's pick) in the icon and tooltip.
void Show()
{
    wchar_t buf[256];
    const DeviceInfo* d = g.devices.Shown();
    if (d && d->reading)
    {
        const BatteryReading& r = *d->reading;
        const wchar_t* state = r.full ? L" (fully charged)" : r.charging ? L" (charging)" : L"";
        swprintf_s(buf, L"%s: %s%d%%%s", d->name.c_str(), r.estimated ? L"~" : L"", r.percent, state);
        std::wstring text = buf;
        if (!r.charging && !r.full && !r.coarse) // a few big steps can't give a sensible estimate
        {
            // Until there's enough data (~2 h of use and a 3 % drop), say so instead of showing nothing.
            auto hours = Per(d->id, d->kind).drain.HoursLeft(r.percent);
            text += L"\n" + (hours ? TimeLeftText(*hours) : std::wstring(L"Estimating time left…"));
        }
        SetDisplay(r, text);
    }
    else if (d && d->lastPercent >= 0)
    {
        swprintf_s(buf, L"%s: asleep or disconnected\nLast: %s%d%% at %s", d->name.c_str(),
                   d->lastEstimated ? L"~" : L"", d->lastPercent, WhenText(d->lastSeen).c_str());
        SetDisplay(std::nullopt, buf);
    }
    else if (d)
    {
        SetDisplay(std::nullopt, d->name + L": asleep or disconnected");
    }
    else
    {
        SetDisplay(std::nullopt, L"Mouse not found (asleep, off, or no receiver)");
    }
}

void ListenForInput(bool on);

// After any change to the devices: remember them and update the icon.
void DevicesChanged()
{
    settings::SetString(kDevicesValue, g.devices.SaveKnown());
    settings::SetString(kSelectedValue, g.devices.SelectedSetting());
    settings::SetQword(kPointingSeenValue, g.devices.PointingSeen() ? 1 : 0);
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

    std::wstring hint = r.kind == DeviceKind::Controller ? L"Replace or charge the batteries soon." : L"Charge it soon.";
    if (!r.coarse)
        if (auto hours = p.drain.HoursLeft(r.percent)) hint = TimeLeftText(*hours) + L".";
    const std::wstring noun = KindNoun(r.kind);
    const std::wstring level = (r.estimated ? L"~" : L"") + std::to_wstring(r.percent) + L"%";

    if (p.warned < 2 && r.percent <= kCriticalPercent && threshold > kCriticalPercent)
    {
        p.warned = 2;
        Notify(noun + L" battery almost empty", r.name + L" is at " + level + L". Charge it now.");
    }
    else if (p.warned < 1 && r.percent <= threshold)
    {
        p.warned = 1;
        Notify(noun + L" battery low", r.name + L" is at " + level + L". " + hint);
    }
}

// Every new reading of a device, from a scan or announced by the device, goes through here.
void Track(const BatteryReading& r)
{
    if (!r.coarse) Per(r.id, r.kind).drain.OnReading(r.percent, r.charging || r.full);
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
    const uint64_t now = Now();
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
        g.devices.OnReading(e.reading, Now());
        DevicesChanged();
        SetTimer(g.hwnd, TIMER_POLL, kPollMs, nullptr); // fresh data: restart the fallback countdown
        break;
    }
}

// ---------- last used device ----------

// Vendor/product id of a raw input device, from its path (\\?\HID#VID_046D&PID_C547&...).
std::pair<USHORT, USHORT> InputDeviceIds(HANDLE device)
{
    auto it = g.inputDevices.find(device);
    if (it != g.inputDevices.end()) return it->second;
    wchar_t name[512] = L"";
    UINT len = 512;
    std::pair<USHORT, USHORT> ids{};
    if (GetRawInputDeviceInfoW(device, RIDI_DEVICENAME, name, &len) != static_cast<UINT>(-1))
    {
        std::wstring up = name;
        for (auto& c : up) c = static_cast<wchar_t>(towupper(c));
        size_t v = up.find(L"VID_"), p = up.find(L"PID_");
        if (v != std::wstring::npos && p != std::wstring::npos)
            ids = {static_cast<USHORT>(wcstoul(up.substr(v + 4, 4).c_str(), nullptr, 16)),
                   static_cast<USHORT>(wcstoul(up.substr(p + 4, 4).c_str(), nullptr, 16))};
    }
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
    // Mice, joysticks and gamepads; INPUTSINK = also while another app has the focus.
    RAWINPUTDEVICE rid[3] = {
        {0x01, 0x02, static_cast<DWORD>(on ? RIDEV_INPUTSINK : RIDEV_REMOVE), on ? g.hwnd : nullptr},
        {0x01, 0x04, static_cast<DWORD>(on ? RIDEV_INPUTSINK : RIDEV_REMOVE), on ? g.hwnd : nullptr},
        {0x01, 0x05, static_cast<DWORD>(on ? RIDEV_INPUTSINK : RIDEV_REMOVE), on ? g.hwnd : nullptr},
    };
    RegisterRawInputDevices(rid, 3, sizeof(RAWINPUTDEVICE));
}

// The PC woke up (or its screen came back on): device handles from before may be dead and the
// shown level is stale. Reopen the sources' connections and read the batteries again shortly.
void OnSystemResume()
{
    for (auto& s : g.sources) s->Rescan();
    SetTimer(g.hwnd, TIMER_SOON, kAfterResumeMs, nullptr);
}

void Refresh()
{
    if (g.refreshing) return;
    g.refreshing = true;
    SetTimer(g.hwnd, TIMER_POLL, kPollMs, nullptr); // restart the fallback countdown

    HWND hwnd = g.hwnd;
    std::thread([hwnd, sources = g.sources] {
        auto* result = new ScanResult();
        for (const auto& s : sources)
        {
            std::vector<BatteryReading> found;
            try { found = s->Scan(nullptr); } catch (...) {}
            result->emplace_back(s->Prefix(), std::move(found));
        }
        if (!PostMessageW(hwnd, WM_SCAN_RESULT, 0, reinterpret_cast<LPARAM>(result))) delete result;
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

// "95 %", "~90 % charging", "asleep (last 80 %)", ...
std::wstring DeviceStatus(const DeviceInfo& d)
{
    if (d.reading)
    {
        const BatteryReading& r = *d.reading;
        std::wstring s = (r.estimated ? L"~" : L"") + std::to_wstring(r.percent) + L" %";
        if (r.full) s += L" charged";
        else if (r.charging) s += L" charging";
        return s;
    }
    if (d.lastPercent >= 0)
        return L"asleep (" + std::wstring(d.lastEstimated ? L"~" : L"") + std::to_wstring(d.lastPercent) + L" %)";
    return L"asleep";
}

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

        // Two devices with the same name (e.g. two identical mice): tell them apart by id.
        std::wstring name = d->name;
        int same = 0;
        for (const DeviceInfo* o : list) same += o->name == d->name;
        if (same > 1) name += L" (" + d->id.substr(d->id.size() > 4 ? d->id.size() - 4 : 0) + L")";

        AppendMenuW(sub, MF_STRING, id, (name + L"\t" + DeviceStatus(*d)).c_str());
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

    case WM_SCAN_RESULT:
    {
        std::unique_ptr<ScanResult> r(reinterpret_cast<ScanResult*>(lp));
        OnScanResult(*r);
        return 0;
    }

    case WM_INPUT:
        OnRawInput(reinterpret_cast<HRAWINPUT>(lp));
        return DefWindowProcW(hwnd, msg, wp, lp); // frees the input

    case WM_SOURCE_EVENT:
    {
        std::unique_ptr<SourceEvent> e(reinterpret_cast<SourceEvent*>(lp));
        OnSourceEvent(*e);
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
    auto found = ScanLogitech(receiversOnly, [&](const std::wstring& line) { log += line + L"\r\n"; });
    for (const auto& r : found)
    {
        wchar_t buf[512];
        swprintf_s(buf,
                   L"RESULT: id=%s name=%s kind=%s percent=%d charging=%d full=%d estimated=%d voltage=%d\r\n",
                   r.id.c_str(), r.name.c_str(), KindNoun(r.kind), r.percent, r.charging, r.full, r.estimated,
                   r.voltageMv);
        log += buf;
    }
    if (found.empty()) log += L"RESULT: no reading\r\n";

    // Which one the tray would show, with the devices and choice remembered on this PC.
    DeviceManager devices;
    devices.Load(settings::GetString(kDevicesValue), settings::GetString(kSelectedValue),
                 settings::GetQword(kPointingSeenValue, 0) != 0);
    devices.ApplyScan(L"logitech:", found, Now());
    const DeviceInfo* shown = devices.Shown();
    log += L"SHOWN: " + (shown ? shown->name + L" (" + shown->id + L")" : std::wstring(L"none")) +
           (devices.IsAutomatic() ? L", automatic" : L", chosen in the menu") + L"\r\n";
    WriteUtf8File(ExeDir() + L"probe.log", log);
}

// --probe-controllers: what Windows reports about game controllers, to controllers.log.
void RunControllerProbe()
{
    std::wstring log;
    ProbeControllers([&](const std::wstring& line) { log += line + L"\r\n"; });
    WriteUtf8File(ExeDir() + L"controllers.log", log);
}

// --probe-input [seconds]: which mice/controllers send input while in the background, to input.log.
void RunInputProbe(int seconds)
{
    const std::wstring path = ExeDir() + L"input.log";
    std::wstring log;
    ProbeInput(seconds, [&](const std::wstring& line) {
        SYSTEMTIME t;
        GetLocalTime(&t);
        wchar_t ts[16];
        swprintf_s(ts, L"%02d:%02d:%02d ", t.wHour, t.wMinute, t.wSecond);
        log += ts + line + L"\r\n";
        WriteUtf8File(path, log); // rewrite each time so progress is visible while running
    });
    log += L"Done\r\n";
    WriteUtf8File(path, log);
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

    {
        std::vector<std::shared_ptr<BatterySource>> sources{MakeLogitechSource([](const SourceEvent&) {}, add),
                                                            MakeXboxSource([](const SourceEvent&) {}, add)};
        bool any = false;
        for (auto& s : sources)
            for (const auto& r : s->Scan(nullptr)) // teaches the listeners which devices to watch
            {
                add(L"Initial reading: " + r.name + L" " + (r.estimated ? L"~" : L"") + std::to_wstring(r.percent) + L"%");
                any = true;
            }
        if (!any) add(L"Initial reading: none");
        Sleep(static_cast<DWORD>(seconds) * 1000);
    }
    add(L"Done");
}
} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int)
{
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool probe = false, probeControllers = false, receiversOnly = false, preview = false, checkUpdate = false,
         updated = false;
    int previewSize = 0; // --preview [size]: 0 = this display's tray icon size
    int listenSeconds = 0;
    int inputSeconds = 0;
    const wchar_t* autostartArg = nullptr; // --autostart on|off|status
    for (int i = 1; i < argc; ++i)
    {
        if (wcscmp(argv[i], L"--autostart") == 0)
            autostartArg = (i + 1 < argc) ? argv[i + 1] : L"status";
        if (wcscmp(argv[i], L"--probe") == 0) probe = true;
        if (wcscmp(argv[i], L"--probe-controllers") == 0) probeControllers = true;
        if (wcscmp(argv[i], L"--probe-input") == 0)
            inputSeconds = (i + 1 < argc && _wtoi(argv[i + 1]) > 0) ? _wtoi(argv[i + 1]) : 30;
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
    if (probeControllers)
    {
        RunControllerProbe();
        return 0;
    }
    if (inputSeconds)
    {
        RunInputProbe(inputSeconds);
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

    g.devices.Load(settings::GetString(kDevicesValue), settings::GetString(kSelectedValue),
                   settings::GetQword(kPointingSeenValue, 0) != 0);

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
    SetDisplay(std::nullopt, L"Looking for devices…");
    if (updated) Notify(L"MouseBattery updated", L"Now running version " + CurrentVersion() + L".", false);

    // Battery sources. Their events arrive on background threads: hand them to the UI thread.
    HWND hwnd = g.hwnd;
    auto post = [hwnd](const SourceEvent& e) {
        auto* copy = new SourceEvent(e);
        if (!PostMessageW(hwnd, WM_SOURCE_EVENT, 0, reinterpret_cast<LPARAM>(copy))) delete copy;
    };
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
    if (g.mutex)
    {
        ReleaseMutex(g.mutex);
        CloseHandle(g.mutex);
    }
    return 0;
}
