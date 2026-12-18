#pragma once
#include <cstdint>
#include <string>

#include "battery.h"

// Pure decoding of Logitech HID++ battery data (no I/O), so it can be unit tested.
namespace hidpp
{
constexpr uint16_t kFeatBatteryStatus = 0x1000;
constexpr uint16_t kFeatBatteryVoltage = 0x1001;
constexpr uint16_t kFeatUnifiedBattery = 0x1004;

// Li-Po discharge curve approximation (same points Solaar uses for HID++ voltage devices).
int VoltageToPercent(int mv);

// Battery replies and battery events share the same payload layout per feature.
// p points at the payload (at least 3 bytes; 0x1001 uses 3).
BatteryReading Decode(uint16_t feature, const uint8_t* p, const std::wstring& name);

// DEVICE_NAME (0x0005) function 2 device type -> kind. -1 = no answer.
DeviceKind KindFromType(int type);
} // namespace hidpp

// Pure decoding of a Windows.Gaming.Input battery report (no WinRT), so it can be unit tested.
namespace xbox
{
// Windows.System.Power.BatteryStatus values.
enum class Status { NotPresent = 0, Discharging = 1, Idle = 2, Charging = 3 };

// remaining/full in mWh; -1 = not reported. Returns false if there's no usable battery level
// (wired controller, no report, ...). Xbox controllers on AA batteries report only a few steps
// (seen: 1000 of 1000 with fresh batteries, 100 of 1000 with old ones), so readings are marked
// approximate and coarse.
bool ToReading(Status status, int remainingMwh, int fullMwh, BatteryReading& out);
} // namespace xbox
