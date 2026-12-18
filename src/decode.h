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
