#include <windows.h>

#include <algorithm>
#include <cwchar>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "activity.h"
#include "autostart.h"
#include "devices.h"
#include "diagnostics.h"
#include "hidpp.h"
#include "icons.h"
#include "settings.h"
#include "text.h"
#include "update.h"
#include "winutil.h"
#include "xbox.h"

namespace
{
// A log with a time on each line, rewritten to its file after every line so progress is
// visible while it runs. Lines may come from several threads.
class LiveLog
{
public:
    explicit LiveLog(std::wstring path) : path_(std::move(path)) {}

    void Add(const std::wstring& line)
    {
        std::lock_guard lock(mutex_);
        text_ += ClockPrefix() + line + L"\r\n";
        WriteUtf8File(path_, text_);
    }

    LogFn Fn()
    {
        return [this](const std::wstring& line) { Add(line); };
    }

private:
    std::wstring path_;
    std::mutex mutex_;
    std::wstring text_;
};

// --probe: one Logitech scan, the readings, and which device the tray would show.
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
    settings::LoadDevices(devices);
    devices.ApplyScan(L"logitech:", found, NowFileTime());
    const DeviceInfo* shown = devices.Shown();
    log += L"SHOWN: " + (shown ? shown->name + L" (" + shown->id + L")" : std::wstring(L"none")) +
           (devices.IsAutomatic() ? L", automatic" : L", chosen in the menu") + L"\r\n";
    WriteUtf8File(ExeDir() + L"probe.log", log);
}

// --probe-controllers
void RunControllerProbe()
{
    std::wstring log;
    ProbeControllers([&](const std::wstring& line) { log += line + L"\r\n"; });
    WriteUtf8File(ExeDir() + L"controllers.log", log);
}

// --probe-input [seconds]
void RunInputProbe(int seconds)
{
    LiveLog log(ExeDir() + L"input.log");
    ProbeInput(seconds, log.Fn());
    log.Add(L"Done");
}

// --listen [seconds]: the sources' own events, as the tray app would get them.
void RunListen(int seconds)
{
    LiveLog log(ExeDir() + L"listen.log");
    {
        std::vector<std::shared_ptr<BatterySource>> sources{MakeLogitechSource([](const SourceEvent&) {}, log.Fn()),
                                                            MakeXboxSource([](const SourceEvent&) {}, log.Fn())};
        bool any = false;
        for (auto& s : sources)
            for (const auto& r : s->Scan(nullptr)) // teaches the listeners which devices to watch
            {
                log.Add(L"Initial reading: " + r.name + L" " + text::Level(r));
                any = true;
            }
        if (!any) log.Add(L"Initial reading: none");
        Sleep(static_cast<DWORD>(seconds) * 1000);
    } // sources stop here, before the log goes away
    log.Add(L"Done");
}

// --check-update
void RunUpdateCheck()
{
    UpdateCheck r = CheckForUpdate();
    std::wstring log = L"current=" + CurrentVersion() + L"\r\n";
    log += r.ok ? L"latest=" + r.latest + L"\r\nnewer=" + (r.newer ? L"yes" : L"no") + L"\r\nasset=" + r.assetUrl +
                      L"\r\nsha256=" + r.sha256 + L"\r\n"
                : L"error=" + r.error + L"\r\n";
    WriteUtf8File(ExeDir() + L"update.log", log);
}

// --autostart on|off|status
int RunAutostart(const std::wstring& mode)
{
    bool ok = true;
    if (mode == L"on") ok = autostart::SetEnabled(true);
    if (mode == L"off") ok = autostart::SetEnabled(false);
    WriteUtf8File(ExeDir() + L"autostart.log",
                  std::wstring(ok ? L"ok" : L"failed") + L"\r\nstate=" + autostart::Describe() + L"\r\n");
    return ok ? 0 : 1;
}
} // namespace

std::optional<int> RunDiagnostics(int argc, wchar_t** argv)
{
    bool probe = false, probeControllers = false, receiversOnly = false, preview = false, checkUpdate = false;
    int previewSize = 0; // 0 = this display's tray icon size
    int listenSeconds = 0;
    int inputSeconds = 0;
    std::wstring autostartMode;
    for (int i = 1; i < argc; ++i)
    {
        auto is = [&](const wchar_t* flag) { return wcscmp(argv[i], flag) == 0; };
        const wchar_t* next = i + 1 < argc ? argv[i + 1] : nullptr;
        if (is(L"--autostart")) autostartMode = next ? next : L"status";
        if (is(L"--probe")) probe = true;
        if (is(L"--probe-controllers")) probeControllers = true;
        if (is(L"--probe-input")) inputSeconds = next && _wtoi(next) > 0 ? _wtoi(next) : 30;
        if (is(L"--receiver")) receiversOnly = true;
        if (is(L"--preview"))
        {
            preview = true;
            if (next && _wtoi(next) > 0) previewSize = std::clamp(_wtoi(next), 16, 64);
        }
        if (is(L"--check-update")) checkUpdate = true;
        if (is(L"--listen")) listenSeconds = next ? (std::max)(1, _wtoi(next)) : 60;
    }

    if (!autostartMode.empty()) return RunAutostart(autostartMode);
    if (probe) RunProbe(receiversOnly);
    else if (probeControllers) RunControllerProbe();
    else if (inputSeconds) RunInputProbe(inputSeconds);
    else if (listenSeconds) RunListen(listenSeconds);
    else if (checkUpdate) RunUpdateCheck();
    else if (preview) WriteIconPreview(ExeDir() + L"preview.bmp", previewSize ? previewSize : TrayIconSize());
    else return std::nullopt;
    return 0;
}
