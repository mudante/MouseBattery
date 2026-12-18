#include <cmath>
#include <iterator>
#include <utility>

#include "decode.h"

namespace hidpp
{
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

BatteryReading Decode(uint16_t feature, const uint8_t* p, const std::wstring& name)
{
    BatteryReading r;
    r.name = name;
    switch (feature)
    {
    case kFeatUnifiedBattery: // get_status / battery event
        // p[0] = percentage, p[1] = level flags (1 critical, 2 low, 4 good, 8 full), p[2] = charging state.
        // Devices that can't measure a percentage report 0 there and only the level: use an
        // approximate value for it (shown with "~") instead of an alarming 0 %.
        r.percent = p[0];
        r.charging = p[2] == 1 || p[2] == 2;
        r.full = p[2] == 3;
        if (p[0] == 0 && p[1] != 0)
        {
            r.percent = (p[1] & 8) ? 100 : (p[1] & 4) ? 60 : (p[1] & 2) ? 20 : 5;
            r.estimated = true;
            r.coarse = true;
        }
        break;
    case kFeatBatteryStatus: // GetBatteryLevelStatus / event
        r.percent = p[0];
        r.charging = p[2] == 1 || p[2] == 2 || p[2] == 4;
        r.full = p[2] == 3;
        break;
    default: // kFeatBatteryVoltage: GetBatteryInfo / event
    {
        int mv = (p[0] << 8) | p[1];
        bool charging = (p[2] & 0x80) != 0;
        bool full = charging && (p[2] & 0x07) == 1;
        r.percent = VoltageToPercent(mv);
        r.charging = charging && !full;
        r.full = full;
        r.estimated = true;
        r.voltageMv = mv;
        break;
    }
    }
    return r;
}

DeviceKind KindFromType(int type)
{
    switch (type)
    {
    case -1: return DeviceKind::Unknown;
    case 0: // keyboard
    case 2: // numpad
        return DeviceKind::Keyboard;
    case 3: return DeviceKind::Mouse;
    case 4: return DeviceKind::Trackpad;
    case 5: return DeviceKind::Trackball;
    default: return DeviceKind::Other; // remote control, presenter, receiver, ...
    }
}
} // namespace hidpp

namespace xbox
{
bool ToReading(Status status, int remainingMwh, int fullMwh, BatteryReading& out)
{
    if (status == Status::NotPresent || remainingMwh < 0 || fullMwh <= 0) return false;
    int percent = static_cast<int>(std::lround(100.0 * remainingMwh / fullMwh));
    out.percent = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    out.charging = status == Status::Charging;
    out.full = status == Status::Idle && out.percent >= 100; // charged, on the cable
    out.estimated = true;
    out.coarse = true;
    out.kind = DeviceKind::Controller;
    return true;
}
} // namespace xbox
