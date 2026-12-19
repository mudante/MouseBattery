#pragma once
#include <optional>
#include <string>
#include <vector>

#include "battery.h"
#include "devices.h"

// What the app says (tooltip, menu, notifications) and small string helpers. Pure functions,
// no Windows calls, so they can be unit tested.
namespace text
{
// "95%", or "~60%" for an approximate level.
std::wstring Level(int percent, bool estimated);
std::wstring Level(const BatteryReading& r);

// "About 31 h of use left", "About 4 days of use left", "Less than 1 h of use left".
std::wstring TimeLeft(double hours);

// Whether a time-left estimate makes sense: discharging, and the level comes in fine steps
// (a few big steps, like AA controllers report, can't give a sensible one).
bool WantsTimeLeft(const BatteryReading& r);

// Tooltip of the tray icon (also the greyed lines at the top of the menu).
// d: the shown device, or null if none is known. hoursLeft: the drain estimate for its reading,
// used if WantsTimeLeft. lastSeen: when it was last read, e.g. "14:05", for a device that's asleep.
std::wstring Tooltip(const DeviceInfo* d, std::optional<double> hoursLeft, const std::wstring& lastSeen);

// Devices menu: "95%", "~60% charging", "100% charged", "asleep (80%)", "asleep".
std::wstring MenuStatus(const DeviceInfo& d);

// Devices menu: the device's name; if another device in `all` has the same name (two identical
// mice), with the end of its id to tell them apart.
std::wstring MenuName(const DeviceInfo& d, const std::vector<const DeviceInfo*>& all);

struct Notification
{
    std::wstring title;
    std::wstring body;
};

// Low-battery warning for a reading. critical: the last one (at 5%). hoursLeft: the drain
// estimate, used unless the level is coarse.
Notification LowBattery(const BatteryReading& r, bool critical, std::optional<double> hoursLeft);

// "046D".
std::wstring Hex4(unsigned v);

// Vendor and product id from a device path like \\?\HID#VID_046D&PID_C547&MI_00#...
// Returns false if the path has none.
bool ParseVidPid(const std::wstring& path, unsigned short& vid, unsigned short& pid);
} // namespace text
