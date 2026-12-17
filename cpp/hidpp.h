#pragma once
#include <functional>
#include <optional>
#include <string>

struct BatteryReading
{
    std::wstring name;
    int percent = 0;
    bool charging = false;
    bool full = false;
    bool estimated = false;   // derived from voltage
    int voltageMv = 0;
};

using LogFn = std::function<void(const std::wstring&)>;

// Finds a Logitech HID++ device (receiver or cable) and reads its battery.
// Returns nothing if no device answered. Blocking; call from a worker thread.
std::optional<BatteryReading> ReadBattery(bool receiversOnly = false, const LogFn& log = nullptr);
