// Unit tests for the pure logic: battery decoding, device selection, texts, the time-left
// estimate and reading GitHub's release answer. No framework, no
// devices needed. build.cmd builds and runs this; any failure fails the build (also on GitHub).

#include <array>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "activity.h"
#include "decode.h"
#include "devices.h"
#include "drain.h"
#include "release.h"
#include "text.h"

namespace
{
int gFailures = 0;
int gChecks = 0;

#define CHECK(cond)                                                                                  \
    do                                                                                               \
    {                                                                                                \
        ++gChecks;                                                                                   \
        if (!(cond))                                                                                 \
        {                                                                                            \
            ++gFailures;                                                                             \
            std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);                            \
        }                                                                                            \
    } while (0)

BatteryReading Dev(const wchar_t* id, const wchar_t* name, DeviceKind kind, int percent = 50)
{
    BatteryReading r;
    r.id = id;
    r.name = name;
    r.kind = kind;
    r.percent = percent;
    return r;
}

const std::wstring kLogi = L"logitech:";
const std::wstring kPad = L"xinput:";

std::wstring ShownId(const DeviceManager& m)
{
    const DeviceInfo* d = m.Shown();
    return d ? d->id : L"";
}

// ---------- decoding ----------

void TestUnifiedBattery()
{
    const uint8_t normal[] = {91, 4, 0};
    auto r = hidpp::Decode(hidpp::kFeatUnifiedBattery, normal, L"PRO");
    CHECK(r.percent == 91 && !r.charging && !r.full && !r.estimated && r.name == L"PRO");

    const uint8_t charging[] = {50, 4, 1};
    CHECK(hidpp::Decode(hidpp::kFeatUnifiedBattery, charging, L"").charging);
    const uint8_t slowCharging[] = {50, 4, 2};
    CHECK(hidpp::Decode(hidpp::kFeatUnifiedBattery, slowCharging, L"").charging);

    const uint8_t full[] = {100, 8, 3};
    r = hidpp::Decode(hidpp::kFeatUnifiedBattery, full, L"");
    CHECK(r.full && !r.charging);

    // No percentage, only a level: approximate value, marked estimated.
    const uint8_t good[] = {0, 4, 0};
    r = hidpp::Decode(hidpp::kFeatUnifiedBattery, good, L"");
    CHECK(r.percent == 60 && r.estimated);
    const uint8_t levelFull[] = {0, 8, 0};
    CHECK(hidpp::Decode(hidpp::kFeatUnifiedBattery, levelFull, L"").percent == 100);
    const uint8_t low[] = {0, 2, 0};
    CHECK(hidpp::Decode(hidpp::kFeatUnifiedBattery, low, L"").percent == 20);
    const uint8_t critical[] = {0, 1, 0};
    CHECK(hidpp::Decode(hidpp::kFeatUnifiedBattery, critical, L"").percent == 5);

    // Really 0 % with no level flags: shown as it is.
    const uint8_t empty[] = {0, 0, 0};
    r = hidpp::Decode(hidpp::kFeatUnifiedBattery, empty, L"");
    CHECK(r.percent == 0 && !r.estimated);

    // Levels are coarse (no time-left estimate); exact percentages aren't.
    CHECK(hidpp::Decode(hidpp::kFeatUnifiedBattery, good, L"").coarse);
    CHECK(!hidpp::Decode(hidpp::kFeatUnifiedBattery, normal, L"").coarse);
}

void TestXboxReport()
{
    using xbox::Status;
    BatteryReading r;
    // What a Series X|S controller on AA batteries reported: fresh and old batteries.
    CHECK(xbox::ToReading(Status::Discharging, 1000, 1000, r));
    CHECK(r.percent == 100 && !r.charging && !r.full && r.estimated && r.coarse && r.kind == DeviceKind::Controller);
    CHECK(xbox::ToReading(Status::Discharging, 100, 1000, r) && r.percent == 10);

    // Play & Charge on the cable.
    CHECK(xbox::ToReading(Status::Charging, 500, 1000, r) && r.charging && !r.full && r.percent == 50);
    CHECK(xbox::ToReading(Status::Idle, 1000, 1000, r) && r.full && !r.charging);

    // No usable level: no reading.
    CHECK(!xbox::ToReading(Status::NotPresent, 1000, 1000, r)); // wired controller, no battery
    CHECK(!xbox::ToReading(Status::Discharging, -1, 1000, r));
    CHECK(!xbox::ToReading(Status::Discharging, 500, 0, r));
    CHECK(!xbox::ToReading(Status::Discharging, 500, -1, r));

    // Out-of-range values are clamped.
    CHECK(xbox::ToReading(Status::Discharging, 1200, 1000, r) && r.percent == 100);
}

void TestControllerNotAutomatic()
{
    // A mouse and a controller: Automatic shows the mouse; the controller is there to pick.
    DeviceManager m;
    m.Load(L"", L"", false);
    auto pad = Dev(L"xbox:1", L"Xbox Controller", DeviceKind::Controller, 100);
    m.OnReading(pad, 1);
    m.ApplyScan(kLogi, {Dev(L"logitech:m", L"Mouse", DeviceKind::Mouse)}, 2);
    CHECK(ShownId(m) == L"logitech:m");
    m.Select(L"xbox:1");
    CHECK(ShownId(m) == L"xbox:1");
    m.ApplyScan(L"xbox:", {}, 3); // controller switched off: stays shown, grey
    CHECK(ShownId(m) == L"xbox:1" && !m.Shown()->reading && m.Shown()->lastPercent == 100);
}

void TestBatteryStatus()
{
    const uint8_t discharging[] = {80, 0, 0};
    auto r = hidpp::Decode(hidpp::kFeatBatteryStatus, discharging, L"");
    CHECK(r.percent == 80 && !r.charging && !r.full && !r.estimated);
    const uint8_t nearlyFull[] = {90, 0, 4};
    CHECK(hidpp::Decode(hidpp::kFeatBatteryStatus, nearlyFull, L"").charging);
    const uint8_t full[] = {100, 0, 3};
    CHECK(hidpp::Decode(hidpp::kFeatBatteryStatus, full, L"").full);
}

void TestVoltage()
{
    CHECK(hidpp::VoltageToPercent(4300) == 100);
    CHECK(hidpp::VoltageToPercent(4186) == 100);
    CHECK(hidpp::VoltageToPercent(3811) == 50);
    CHECK(hidpp::VoltageToPercent(3835) == 55); // halfway between 50 % and 60 %
    CHECK(hidpp::VoltageToPercent(3500) == 0);
    CHECK(hidpp::VoltageToPercent(3000) == 0);

    const uint8_t on[] = {0x0E, 0xE3, 0x00}; // 3811 mV, not charging
    auto r = hidpp::Decode(hidpp::kFeatBatteryVoltage, on, L"");
    CHECK(r.voltageMv == 3811 && r.percent == 50 && r.estimated && !r.charging && !r.full);
    const uint8_t charging[] = {0x0E, 0xE3, 0x80};
    r = hidpp::Decode(hidpp::kFeatBatteryVoltage, charging, L"");
    CHECK(r.charging && !r.full);
    const uint8_t full[] = {0x10, 0x5A, 0x81};
    r = hidpp::Decode(hidpp::kFeatBatteryVoltage, full, L"");
    CHECK(r.full && !r.charging);
}

void TestKinds()
{
    CHECK(hidpp::KindFromType(-1) == DeviceKind::Unknown);
    CHECK(hidpp::KindFromType(0) == DeviceKind::Keyboard);
    CHECK(hidpp::KindFromType(2) == DeviceKind::Keyboard);
    CHECK(hidpp::KindFromType(3) == DeviceKind::Mouse);
    CHECK(hidpp::KindFromType(4) == DeviceKind::Trackpad);
    CHECK(hidpp::KindFromType(5) == DeviceKind::Trackball);
    CHECK(hidpp::KindFromType(6) == DeviceKind::Other);
}

// ---------- device selection ----------

void TestLastUsed()
{
    DeviceManager m;
    m.Load(L"", L"", false);
    auto mouse = Dev(L"logitech:m", L"Mouse", DeviceKind::Mouse);
    auto pad = Dev(L"xbox:1", L"Xbox Controller", DeviceKind::Controller);
    auto keys = Dev(L"logitech:k", L"Keyboard", DeviceKind::Keyboard);
    m.ApplyScan(kLogi, {mouse, keys}, 1);
    m.OnReading(pad, 1);
    CHECK(ShownId(m) == L"logitech:m"); // nothing used yet: the mouse

    CHECK(m.OnActivity(L"xbox:1")); // picked up the controller
    CHECK(ShownId(m) == L"xbox:1");
    CHECK(!m.OnActivity(L"xbox:1")); // more of the same: no change
    m.ApplyScan(kLogi, {mouse, keys}, 2); // scans don't undo it
    CHECK(ShownId(m) == L"xbox:1");

    CHECK(!m.OnActivity(L"logitech:k")); // typing doesn't take over
    CHECK(ShownId(m) == L"xbox:1");
    CHECK(!m.OnActivity(L"logitech:unknown"));

    CHECK(m.OnActivity(L"logitech:m")); // back to the mouse
    CHECK(ShownId(m) == L"logitech:m");

    // Controller in use, then switched off: back to the mouse that's connected.
    m.OnActivity(L"xbox:1");
    m.ApplyScan(L"xbox:", {}, 3);
    CHECK(ShownId(m) == L"logitech:m");
    // Switched on again (still the last one used): it's shown again.
    m.OnReading(pad, 4);
    CHECK(ShownId(m) == L"xbox:1");

    // A device chosen in the menu isn't affected; Automatic follows the last used again.
    m.Select(L"logitech:k");
    m.OnActivity(L"logitech:m");
    CHECK(ShownId(m) == L"logitech:k");
    m.SelectAutomatic();
    CHECK(ShownId(m) == L"logitech:m");

    // The mouse in use goes asleep while the controller is connected but unused: stay on the mouse.
    m.ApplyScan(kLogi, {keys}, 5);
    CHECK(ShownId(m) == L"logitech:m" && !m.Shown()->reading);
}

void TestActivityFilter()
{
    ActivityFilter f;
    const uintptr_t mouse = 1, pad = 2;

    // Real use: 10 events in well under a second -> takes over, once.
    int changes = 0;
    for (int i = 0; i < 30; ++i) changes += f.OnInput(mouse, 1000 + i * 10);
    CHECK(changes == 1 && f.Active() == mouse);

    // A bump: a few events, then nothing -> no change (the probe saw 3 and 4 a second).
    for (int i = 0; i < 4; ++i) CHECK(!f.OnInput(pad, 2000 + i * 100));
    CHECK(f.Active() == mouse);

    // Slow trickle: 9 events per second, spread over several seconds -> never takes over.
    for (int i = 0; i < 40; ++i) CHECK(!f.OnInput(pad, 10'000 + i * 112));
    CHECK(f.Active() == mouse);

    // Controller picked up: switches; mouse bumps in between don't undo it.
    bool switched = false;
    for (int i = 0; i < 10; ++i) switched |= f.OnInput(pad, 20'000 + i * 20);
    CHECK(switched && f.Active() == pad);
    for (int i = 0; i < 3; ++i) CHECK(!f.OnInput(mouse, 20'500 + i * 10));
    CHECK(f.Active() == pad);

    // Forget(): the same device's next burst counts again.
    f.Forget();
    switched = false;
    for (int i = 0; i < 10; ++i) switched |= f.OnInput(pad, 25'000 + i * 20);
    CHECK(switched && f.Active() == pad);

    // Injected input without a device: ignored.
    for (int i = 0; i < 20; ++i) CHECK(!f.OnInput(0, 30'000 + i));
}

void TestPrefersMouse()
{
    DeviceManager m;
    m.Load(L"", L"", false);
    CHECK(m.Shown() == nullptr);

    // Only a keyboard, never a mouse: show the keyboard rather than nothing.
    m.ApplyScan(kLogi, {Dev(L"logitech:k", L"Keyboard", DeviceKind::Keyboard)}, 1);
    CHECK(ShownId(m) == L"logitech:k");

    // A mouse shows up: it wins.
    m.ApplyScan(kLogi, {Dev(L"logitech:k", L"Keyboard", DeviceKind::Keyboard), Dev(L"logitech:m", L"Mouse", DeviceKind::Mouse)}, 2);
    CHECK(ShownId(m) == L"logitech:m");

    // Mouse asleep, keyboard awake: still the mouse (grey), not the keyboard's battery.
    m.ApplyScan(kLogi, {Dev(L"logitech:k", L"Keyboard", DeviceKind::Keyboard)}, 3);
    CHECK(ShownId(m) == L"logitech:m");
    CHECK(!m.Shown()->reading && m.Shown()->lastPercent == 50);

    // An unknown kind (older device) beats a keyboard.
    DeviceManager u;
    u.Load(L"", L"", false);
    u.ApplyScan(kLogi, {Dev(L"logitech:k", L"Keyboard", DeviceKind::Keyboard), Dev(L"logitech:u", L"Old", DeviceKind::Unknown)}, 1);
    CHECK(ShownId(u) == L"logitech:u");
}

void TestLegacyPointingFlag()
{
    // Upgraded from 2.6: a mouse was seen before, but isn't remembered yet and is asleep now.
    DeviceManager m;
    m.Load(L"", L"", true);
    m.ApplyScan(kLogi, {Dev(L"logitech:k", L"Keyboard", DeviceKind::Keyboard)}, 1);
    CHECK(m.Shown() == nullptr);
}

void TestSticksWithCurrentMouse()
{
    DeviceManager m;
    m.Load(L"", L"", false);
    auto a = Dev(L"logitech:a", L"A", DeviceKind::Mouse);
    auto b = Dev(L"logitech:b", L"B", DeviceKind::Mouse);
    m.ApplyScan(kLogi, {a}, 1);
    CHECK(ShownId(m) == L"logitech:a");
    m.ApplyScan(kLogi, {b, a}, 2); // B answers first now: no flipping
    CHECK(ShownId(m) == L"logitech:a");
    m.OnDisconnected(L"logitech:a"); // A goes to sleep: B is the one in use
    CHECK(ShownId(m) == L"logitech:b");
    m.ApplyScan(kLogi, {a, b}, 3); // A wakes up again: stay with B
    CHECK(ShownId(m) == L"logitech:b");
}

void TestChosenDevice()
{
    DeviceManager m;
    m.Load(L"", L"", false);
    m.ApplyScan(kLogi, {Dev(L"logitech:m", L"Mouse", DeviceKind::Mouse), Dev(L"logitech:k", L"Keyboard", DeviceKind::Keyboard)}, 1);
    m.Select(L"logitech:k");
    CHECK(!m.IsAutomatic() && ShownId(m) == L"logitech:k");

    // Chosen device asleep: keep showing it (grey), don't switch by itself.
    m.ApplyScan(kLogi, {Dev(L"logitech:m", L"Mouse", DeviceKind::Mouse)}, 2);
    CHECK(ShownId(m) == L"logitech:k" && !m.Shown()->reading);

    m.Select(L"logitech:nope"); // unknown id: ignored
    CHECK(ShownId(m) == L"logitech:k");

    m.SelectAutomatic();
    CHECK(m.IsAutomatic() && ShownId(m) == L"logitech:m");
}

void TestScanOnlyAffectsItsSource()
{
    DeviceManager m;
    m.Load(L"", L"", false);
    m.OnReading(Dev(L"xinput:0", L"Controller", DeviceKind::Controller), 1);
    m.ApplyScan(kLogi, {Dev(L"logitech:m", L"Mouse", DeviceKind::Mouse)}, 1);
    m.ApplyScan(kLogi, {}, 2); // Logitech scan finds nothing
    CHECK(m.Find(L"xinput:0")->reading.has_value());
    CHECK(!m.Find(L"logitech:m")->reading.has_value());
    m.ApplyScan(kPad, {}, 3);
    CHECK(!m.Find(L"xinput:0")->reading.has_value());

    // Readings without an id are ignored.
    m.OnReading(Dev(L"", L"Nameless", DeviceKind::Mouse), 4);
    CHECK(m.ForMenu().size() == 2);
}

void TestSaveAndLoad()
{
    DeviceManager m;
    m.Load(L"", L"", false);
    auto mouse = Dev(L"logitech:m", L"PRO\tX", DeviceKind::Mouse, 91); // tab in a name must not break the format
    mouse.estimated = true;
    m.ApplyScan(kLogi, {mouse, Dev(L"logitech:k", L"Keys", DeviceKind::Keyboard, 40)}, 123456789);
    m.Select(L"logitech:k");

    DeviceManager n;
    n.Load(m.SaveKnown(), m.SelectedSetting(), false);
    const DeviceInfo* d = n.Find(L"logitech:m");
    CHECK(d && d->name == L"PRO X" && d->kind == DeviceKind::Mouse && d->lastPercent == 91 && d->lastEstimated &&
          d->lastSeen == 123456789 && !d->reading);
    CHECK(ShownId(n) == L"logitech:k" && !n.IsAutomatic());
    CHECK(n.PointingSeen());

    // A chosen device that's no longer remembered: back to automatic.
    DeviceManager o;
    o.Load(m.SaveKnown(), L"logitech:gone", false);
    CHECK(o.IsAutomatic() && ShownId(o) == L"logitech:m");

    // Junk in the registry doesn't crash or invent devices.
    DeviceManager p;
    p.Load(L"garbage\n\t\t\n" L"a\tb\t99\t500\t1\tx", L"", false);
    CHECK(p.ForMenu().size() == 1 && p.Find(L"a")->kind == DeviceKind::Unknown && p.Find(L"a")->lastPercent == -1);
}

void TestForgetAndLimit()
{
    DeviceManager m;
    m.Load(L"", L"", false);
    m.ApplyScan(kLogi, {Dev(L"logitech:m", L"Mouse", DeviceKind::Mouse), Dev(L"logitech:old", L"Old mouse", DeviceKind::Mouse)}, 1);
    m.ApplyScan(kLogi, {Dev(L"logitech:k", L"Keyboard", DeviceKind::Keyboard)}, 2); // both mice asleep
    CHECK(ShownId(m) == L"logitech:m");
    m.ForgetDisconnected(); // keeps the shown mouse and the connected keyboard
    CHECK(m.ForMenu().size() == 2 && m.Find(L"logitech:m") && !m.Find(L"logitech:old"));

    // Many devices: the oldest disconnected ones are forgotten, never the shown one.
    DeviceManager n;
    n.Load(L"", L"", false);
    n.ApplyScan(kLogi, {Dev(L"logitech:shown", L"Mouse", DeviceKind::Mouse)}, 1);
    for (int i = 0; i < 20; ++i)
    {
        std::wstring id = L"xinput:" + std::to_wstring(i);
        n.OnReading(Dev(id.c_str(), L"Pad", DeviceKind::Controller), 10 + i);
        n.OnDisconnected(id);
    }
    CHECK(n.ForMenu().size() == DeviceManager::kMaxDevices);
    CHECK(n.Find(L"logitech:shown") && n.Find(L"xinput:19") && !n.Find(L"xinput:0"));
}

void TestMenuOrder()
{
    DeviceManager m;
    m.Load(L"", L"", false);
    m.ApplyScan(kLogi, {Dev(L"logitech:k", L"Keys", DeviceKind::Keyboard), Dev(L"logitech:z", L"Zed", DeviceKind::Mouse),
                        Dev(L"logitech:a", L"Ace", DeviceKind::Trackball)}, 1);
    auto list = m.ForMenu();
    CHECK(list.size() == 3 && list[0]->name == L"Ace" && list[1]->name == L"Zed" && list[2]->name == L"Keys");
}

// ---------- text ----------

DeviceInfo Info(const wchar_t* id, const wchar_t* name, std::optional<BatteryReading> reading, int lastPercent = -1)
{
    DeviceInfo d;
    d.id = id;
    d.name = name;
    d.reading = reading;
    d.lastPercent = lastPercent;
    return d;
}

void TestLevelText()
{
    CHECK(text::Level(95, false) == L"95%");
    CHECK(text::Level(60, true) == L"~60%");
    BatteryReading r = Dev(L"x", L"X", DeviceKind::Mouse, 42);
    r.estimated = true;
    CHECK(text::Level(r) == L"~42%");
}

void TestTimeLeftText()
{
    CHECK(text::TimeLeft(0.4) == L"Less than 1 h of use left");
    CHECK(text::TimeLeft(1) == L"About 1 h of use left");
    CHECK(text::TimeLeft(30.6) == L"About 31 h of use left");
    CHECK(text::TimeLeft(47.4) == L"About 47 h of use left");
    CHECK(text::TimeLeft(48) == L"About 2 days of use left");
    CHECK(text::TimeLeft(100) == L"About 4 days of use left");

    BatteryReading r = Dev(L"x", L"X", DeviceKind::Mouse);
    CHECK(text::WantsTimeLeft(r));
    r.charging = true;
    CHECK(!text::WantsTimeLeft(r));
    r.charging = false;
    r.full = true;
    CHECK(!text::WantsTimeLeft(r));
    r.full = false;
    r.coarse = true;
    CHECK(!text::WantsTimeLeft(r));
}

void TestTooltip()
{
    CHECK(text::Tooltip(nullptr, std::nullopt, L"") == L"Mouse not found (asleep, off, or no receiver)");

    BatteryReading r = Dev(L"logitech:m", L"PRO X", DeviceKind::Mouse, 91);
    DeviceInfo d = Info(L"logitech:m", L"PRO X", r);
    CHECK(text::Tooltip(&d, std::nullopt, L"") == L"PRO X: 91%\nEstimating time left…");
    CHECK(text::Tooltip(&d, 30.0, L"") == L"PRO X: 91%\nAbout 30 h of use left");

    d.reading->charging = true;
    CHECK(text::Tooltip(&d, 30.0, L"") == L"PRO X: 91% (charging)");
    d.reading->charging = false;
    d.reading->full = true;
    d.reading->percent = 100;
    CHECK(text::Tooltip(&d, std::nullopt, L"") == L"PRO X: 100% (fully charged)");

    // A controller on AA batteries: approximate, and no time-left line.
    BatteryReading pad = Dev(L"xbox:1", L"Xbox Controller", DeviceKind::Controller, 100);
    pad.estimated = pad.coarse = true;
    DeviceInfo p = Info(L"xbox:1", L"Xbox Controller", pad);
    CHECK(text::Tooltip(&p, 5.0, L"") == L"Xbox Controller: ~100%");

    DeviceInfo asleep = Info(L"logitech:m", L"PRO X", std::nullopt, 80);
    CHECK(text::Tooltip(&asleep, std::nullopt, L"14:05") == L"PRO X: asleep or disconnected\nLast: 80% at 14:05");
    asleep.lastEstimated = true;
    CHECK(text::Tooltip(&asleep, std::nullopt, L"14:05") == L"PRO X: asleep or disconnected\nLast: ~80% at 14:05");
    DeviceInfo never = Info(L"logitech:m", L"PRO X", std::nullopt);
    CHECK(text::Tooltip(&never, std::nullopt, L"14:05") == L"PRO X: asleep or disconnected");
}

void TestMenuText()
{
    BatteryReading r = Dev(L"logitech:1234abcd", L"G305", DeviceKind::Mouse, 95);
    DeviceInfo d = Info(L"logitech:1234abcd", L"G305", r);
    CHECK(text::MenuStatus(d) == L"95%");
    d.reading->charging = true;
    CHECK(text::MenuStatus(d) == L"95% charging");
    d.reading->charging = false;
    d.reading->full = true;
    CHECK(text::MenuStatus(d) == L"95% charged");
    CHECK(text::MenuStatus(Info(L"a", L"A", std::nullopt, 80)) == L"asleep (80%)");
    CHECK(text::MenuStatus(Info(L"a", L"A", std::nullopt)) == L"asleep");

    // Two identical mice get the end of their id; a unique name stays as it is.
    DeviceInfo twin = Info(L"logitech:9999ef01", L"G305", std::nullopt);
    DeviceInfo pad = Info(L"xbox:1", L"Xbox Controller", std::nullopt);
    std::vector<const DeviceInfo*> all{&d, &twin, &pad};
    CHECK(text::MenuName(d, all) == L"G305 (abcd)");
    CHECK(text::MenuName(twin, all) == L"G305 (ef01)");
    CHECK(text::MenuName(pad, all) == L"Xbox Controller");
}

void TestLowBatteryText()
{
    BatteryReading m = Dev(L"logitech:m", L"PRO X", DeviceKind::Mouse, 18);
    auto n = text::LowBattery(m, false, std::nullopt);
    CHECK(n.title == L"Mouse battery low" && n.body == L"PRO X is at 18%. Charge it soon.");
    n = text::LowBattery(m, false, 5.0);
    CHECK(n.body == L"PRO X is at 18%. About 5 h of use left.");
    m.percent = 4;
    n = text::LowBattery(m, true, 1.0);
    CHECK(n.title == L"Mouse battery almost empty" && n.body == L"PRO X is at 4%. Charge it now.");

    BatteryReading pad = Dev(L"xbox:1", L"Xbox Controller", DeviceKind::Controller, 10);
    pad.estimated = pad.coarse = true;
    n = text::LowBattery(pad, false, 5.0); // coarse: no time left
    CHECK(n.title == L"Controller battery low" &&
          n.body == L"Xbox Controller is at ~10%. Replace or charge the batteries soon.");
}

void TestVidPid()
{
    unsigned short vid = 1, pid = 1;
    CHECK(text::ParseVidPid(L"\\\\?\\HID#VID_046D&PID_C547&MI_00#8&2a1b&0&0000#{378de44c}", vid, pid));
    CHECK(vid == 0x046D && pid == 0xC547);
    CHECK(text::ParseVidPid(L"\\\\?\\hid#vid_045e&pid_0b12&ig_00#9&1", vid, pid)); // any case
    CHECK(vid == 0x045E && pid == 0x0B12);
    vid = pid = 7;
    CHECK(!text::ParseVidPid(L"\\\\?\\ACPI#PNP0303#4&1", vid, pid)); // no ids: left alone
    CHECK(!text::ParseVidPid(L"VID_04&PID_C547", vid, pid));          // too short
    CHECK(!text::ParseVidPid(L"VID_ZZZZ&PID_C547", vid, pid));        // not hex
    CHECK(vid == 7 && pid == 7);
    CHECK(text::Hex4(0x46D) == L"046D" && text::Hex4(0xC547) == L"C547");
}

// ---------- time left ----------

constexpr uint64_t kMinute = 60ull * 10'000'000; // FILETIME units
constexpr uint64_t kStart = 133'000'000'000'000'000ull;

// Readings every 5 minutes from `from` to `to` percent, evenly over `hours` of use.
uint64_t Use(DrainTracker& t, uint64_t now, int from, int to, int hours)
{
    const int steps = hours * 12;
    for (int i = 1; i <= steps; ++i)
        t.OnReading(from - (from - to) * i / steps, false, now + i * 5 * kMinute);
    return now + steps * 5 * kMinute;
}

void TestDrainEstimate()
{
    DrainTracker t;
    CHECK(t.OnReading(100, false, kStart)); // starts a cycle
    CHECK(!t.HoursLeft(100));
    Use(t, kStart, 100, 96, 2); // 4% in 2 h of use
    CHECK(t.State().active && t.State().startPercent == 100 && t.State().lastPercent == 96);
    CHECK(t.State().activeSec == 2 * 3600);
    auto h = t.HoursLeft(96);
    CHECK(h && *h > 47.9 && *h < 48.1); // 2%/h -> 48 h left
    // The level passed is the current one: at 95% that's 5% in the same 2 h -> 2.5%/h -> 38 h.
    h = t.HoursLeft(95);
    CHECK(h && *h > 37.9 && *h < 38.1);

    // Not enough data yet: less than 3% dropped, or less than 2 h of use.
    DrainTracker small;
    small.OnReading(100, false, kStart);
    Use(small, kStart, 100, 98, 3);
    CHECK(!small.HoursLeft(98));
    DrainTracker quick;
    quick.OnReading(100, false, kStart);
    Use(quick, kStart, 100, 90, 1);
    CHECK(!quick.HoursLeft(90));
}

void TestDrainSkipsIdleTime()
{
    // Gaps longer than 10 minutes (device asleep, PC off) don't count as use.
    DrainTracker t;
    t.OnReading(80, false, kStart);
    t.OnReading(80, false, kStart + 5 * kMinute);
    CHECK(t.State().activeSec == 5 * 60);
    t.OnReading(79, false, kStart + 65 * kMinute); // an hour later
    CHECK(t.State().activeSec == 5 * 60);
    t.OnReading(79, false, kStart + 70 * kMinute);
    CHECK(t.State().activeSec == 10 * 60);

    // Asleep: the time until the next reading doesn't count, even if it's short.
    t.OnDisconnected();
    t.OnReading(79, false, kStart + 75 * kMinute);
    CHECK(t.State().activeSec == 10 * 60);
    t.OnReading(78, false, kStart + 80 * kMinute);
    CHECK(t.State().activeSec == 15 * 60);

    // A clock going backwards adds nothing.
    t.OnReading(78, false, kStart);
    CHECK(t.State().activeSec == 15 * 60);
}

void TestDrainCharging()
{
    DrainTracker t;
    t.OnReading(100, false, kStart);
    uint64_t now = Use(t, kStart, 100, 90, 3);
    CHECK(t.HoursLeft(90));

    // Charging ends the cycle (saved once), and there's no estimate meanwhile.
    CHECK(t.OnReading(91, true, now + 5 * kMinute));
    CHECK(!t.State().active && t.State().activeSec == 0 && !t.HoursLeft(91));
    CHECK(!t.OnReading(95, true, now + 10 * kMinute)); // nothing new to save

    // Unplugged: a new cycle from the new level.
    CHECK(t.OnReading(100, false, now + 15 * kMinute));
    CHECK(t.State().active && t.State().startPercent == 100 && t.State().activeSec == 0);

    // Charged while the app didn't see it (e.g. on another PC): a jump of more than 2% starts over.
    DrainTracker j;
    j.OnReading(60, false, kStart);
    Use(j, kStart, 60, 50, 3);
    j.OnReading(52, false, kStart + 200 * kMinute); // small rise: noise, same cycle
    CHECK(j.State().startPercent == 60);
    j.OnReading(80, false, kStart + 205 * kMinute);
    CHECK(j.State().startPercent == 80 && j.State().activeSec == 0);
}

void TestDrainRestart()
{
    // After a restart the saved cycle continues, but the time across the restart isn't counted.
    DrainTracker before;
    before.OnReading(100, false, kStart);
    uint64_t now = Use(before, kStart, 100, 94, 3);
    const DrainState saved = before.State();

    DrainTracker after(saved);
    CHECK(after.HoursLeft(94)); // the estimate is there right away
    after.OnReading(94, false, now + 2 * kMinute);
    CHECK(after.State().activeSec == saved.activeSec);
    CHECK(after.State().startPercent == 100);
    after.OnReading(93, false, now + 7 * kMinute);
    CHECK(after.State().activeSec == saved.activeSec + 5 * 60);
}

// ---------- update check ----------

std::string ReadTestFile(const char* path)
{
    std::ifstream f(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

void TestVersions()
{
    CHECK(release::ParseVersion(L"v2.7.3") == (std::array<int, 3>{2, 7, 3}));
    CHECK(release::ParseVersion(L"2.10.0") == (std::array<int, 3>{2, 10, 0}));
    CHECK(release::ParseVersion(L"V3") == (std::array<int, 3>{3, 0, 0}));
    CHECK(release::ParseVersion(L"") == (std::array<int, 3>{0, 0, 0}));
    CHECK(release::VersionString({2, 7, 3}) == L"2.7.3");
    CHECK(release::IsNewer(L"2.7.4", L"2.7.3"));
    CHECK(release::IsNewer(L"2.10.0", L"2.9.9")); // numbers, not text
    CHECK(release::IsNewer(L"3.0.0", L"2.99.99"));
    CHECK(!release::IsNewer(L"2.7.3", L"2.7.3"));
    CHECK(!release::IsNewer(L"2.7.2", L"2.7.3"));
}

void TestRealGitHubReply()
{
    // Saved answer of GET /repos/mudante/MouseBattery/releases/latest for v2.7.3.
    const std::string json = ReadTestFile("tests\\data\\github-latest-release.json");
    CHECK(json.size() > 1000);
    release::Latest l;
    CHECK(release::ParseLatest(json, "MouseBattery.exe", l));
    CHECK(l.version == L"2.7.3");
    CHECK(l.assetUrl == L"https://github.com/mudante/MouseBattery/releases/download/v2.7.3/MouseBattery.exe");
    CHECK(l.sha256 == L"be3fb3aa9d4b76666271ccfd7648f664a98d829507312e8a6f41634b22985e61");

    CHECK(release::ParseLatest(json, "Other.exe", l)); // no such asset: the version, no download
    CHECK(l.version == L"2.7.3" && l.assetUrl.empty() && l.sha256.empty());
}

void TestTrickyReplies()
{
    release::Latest l;

    // Fields in another order, a decoy "name" in the uploader and in the notes, another asset first.
    const std::string reordered = R"({
        "body": "Notes with \"name\": \"MouseBattery.exe\" and { braces [",
        "assets": [
            {"browser_download_url": "https://x/zip", "name": "MouseBattery.zip", "digest": "sha256:aaaa"},
            {"digest": "sha256:BEEF", "uploader": {"name": "MouseBattery.exe", "login": "someone"},
             "browser_download_url": "https://x/exe", "size": 499, "label": null, "name": "MouseBattery.exe"}
        ],
        "name": "MouseBattery 9.0.1",
        "tag_name": "v9.0.1"
    })";
    CHECK(release::ParseLatest(reordered, "MouseBattery.exe", l));
    CHECK(l.version == L"9.0.1" && l.assetUrl == L"https://x/exe" && l.sha256 == L"BEEF");

    // No digest, or not a sha256 one: download without a checksum to compare.
    CHECK(release::ParseLatest(R"({"tag_name":"v1.2.3","assets":[{"name":"MouseBattery.exe","browser_download_url":"https://x/a"}]})",
                               "MouseBattery.exe", l));
    CHECK(l.assetUrl == L"https://x/a" && l.sha256.empty());
    CHECK(release::ParseLatest(R"({"tag_name":"v1.2.3","assets":[{"name":"MouseBattery.exe","digest":"md5:12","browser_download_url":"https://x/a"}]})",
                               "MouseBattery.exe", l));
    CHECK(l.sha256.empty());

    // A release without assets (still being built): the version, nothing to download.
    CHECK(release::ParseLatest(R"({"tag_name": "v2.8.0", "assets": []})", "MouseBattery.exe", l));
    CHECK(l.version == L"2.8.0" && l.assetUrl.empty());

    // tag_name only counts on the release itself, not inside an asset.
    CHECK(!release::ParseLatest(R"({"assets":[{"tag_name":"v5.0.0"}]})", "MouseBattery.exe", l));

    // Not a release: errors, garbage, cut-off answers. None may crash or hang.
    CHECK(!release::ParseLatest(R"({"message":"API rate limit exceeded"})", "MouseBattery.exe", l));
    CHECK(!release::ParseLatest(R"({"tag_name": null})", "MouseBattery.exe", l));
    CHECK(!release::ParseLatest("", "MouseBattery.exe", l));
    CHECK(!release::ParseLatest("<html>502 Bad Gateway</html>", "MouseBattery.exe", l));
    CHECK(!release::ParseLatest("[1,2,3]", "MouseBattery.exe", l));
    const std::string real = ReadTestFile("tests\\data\\github-latest-release.json");
    for (size_t cut = 0; cut < real.size(); cut += 7) release::ParseLatest(real.substr(0, cut), "MouseBattery.exe", l);
    CHECK(release::ParseLatest(R"({"tag_name":"v1.0.0","assets":[{"name":"MouseBattery.exe","browser_download_url":"https://x/a)",
                               "MouseBattery.exe", l)); // cut off inside the download link
    CHECK(l.version == L"1.0.0" && l.assetUrl.empty());
}
} // namespace

int main()
{
    TestUnifiedBattery();
    TestBatteryStatus();
    TestVoltage();
    TestKinds();
    TestXboxReport();
    TestControllerNotAutomatic();
    TestLastUsed();
    TestActivityFilter();
    TestPrefersMouse();
    TestLegacyPointingFlag();
    TestSticksWithCurrentMouse();
    TestChosenDevice();
    TestScanOnlyAffectsItsSource();
    TestSaveAndLoad();
    TestForgetAndLimit();
    TestMenuOrder();
    TestLevelText();
    TestTimeLeftText();
    TestTooltip();
    TestMenuText();
    TestLowBatteryText();
    TestVidPid();
    TestDrainEstimate();
    TestDrainSkipsIdleTime();
    TestDrainCharging();
    TestDrainRestart();
    TestVersions();
    TestRealGitHubReply();
    TestTrickyReplies();

    std::printf("%d checks, %d failed\n", gChecks, gFailures);
    return gFailures ? 1 : 0;
}
