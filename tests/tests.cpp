// Unit tests for the pure logic: battery decoding and device selection. No framework, no
// devices needed. build.cmd builds and runs this; any failure fails the build (also on GitHub).

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "activity.h"
#include "decode.h"
#include "devices.h"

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

    std::printf("%d checks, %d failed\n", gChecks, gFailures);
    return gFailures ? 1 : 0;
}
