#pragma once
#include <cstdint>

// User preferences and small bits of state, stored under HKCU\Software\MouseBattery.
namespace settings
{
enum class IconStyle : uint32_t { Battery = 0, Number = 1 };

constexpr int kWarningChoices[] = {0, 10, 15, 20, 30}; // 0 = off
constexpr int kDefaultWarningPercent = 20;

int LowWarningPercent();
void SetLowWarningPercent(int percent);

IconStyle GetIconStyle();
void SetIconStyle(IconStyle style);

uint64_t GetQword(const wchar_t* name, uint64_t fallback);
void SetQword(const wchar_t* name, uint64_t value);
} // namespace settings
