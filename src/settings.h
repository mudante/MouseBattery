#pragma once
#include <cstdint>
#include <string>

class DeviceManager;
struct DrainState;

// User preferences and small bits of state, stored under HKCU\Software\MouseBattery.
namespace settings
{
// The devices seen, the one chosen in the menu, and whether a mouse ever answered on this PC.
void LoadDevices(DeviceManager& devices);
void SaveDevices(const DeviceManager& devices);

// A device's battery drain data, for its time-left estimate. adoptLegacy: if the device has none
// saved yet, take over the single-device data that versions before 2.7 saved (once, for the first
// mouse), so its estimate isn't lost.
DrainState LoadDrain(const std::wstring& deviceId, bool adoptLegacy);
void SaveDrain(const std::wstring& deviceId, const DrainState& state);

enum class IconStyle : uint32_t { Battery = 0, Number = 1 };

constexpr int kWarningChoices[] = {0, 10, 15, 20, 30}; // 0 = off
constexpr int kDefaultWarningPercent = 20;

int LowWarningPercent();
void SetLowWarningPercent(int percent);

IconStyle GetIconStyle();
void SetIconStyle(IconStyle style);

uint64_t GetQword(const wchar_t* name, uint64_t fallback);
void SetQword(const wchar_t* name, uint64_t value);

std::wstring GetString(const wchar_t* name);
void SetString(const wchar_t* name, const std::wstring& value);
} // namespace settings
