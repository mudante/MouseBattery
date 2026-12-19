#include <windows.h>

#include "devices.h"
#include "drain.h"
#include "settings.h"

#pragma comment(lib, "advapi32.lib")

namespace
{
constexpr wchar_t kKey[] = L"Software\\MouseBattery";

DWORD GetDword(const wchar_t* name, DWORD fallback)
{
    DWORD v = 0, size = sizeof(v);
    return RegGetValueW(HKEY_CURRENT_USER, kKey, name, RRF_RT_REG_DWORD, nullptr, &v, &size) == ERROR_SUCCESS
               ? v
               : fallback;
}

void SetDword(const wchar_t* name, DWORD v)
{
    RegSetKeyValueW(HKEY_CURRENT_USER, kKey, name, REG_DWORD, &v, sizeof(v));
}
} // namespace

namespace settings
{
namespace
{
constexpr wchar_t kDevicesValue[] = L"Devices";              // DeviceManager::SaveKnown()
constexpr wchar_t kSelectedValue[] = L"SelectedDevice";      // empty = automatic
constexpr wchar_t kPointingSeenValue[] = L"PointingDeviceSeen";
} // namespace

void LoadDevices(DeviceManager& devices)
{
    devices.Load(GetString(kDevicesValue), GetString(kSelectedValue), GetQword(kPointingSeenValue, 0) != 0);
}

void SaveDevices(const DeviceManager& devices)
{
    SetString(kDevicesValue, devices.SaveKnown());
    SetString(kSelectedValue, devices.SelectedSetting());
    SetQword(kPointingSeenValue, devices.PointingSeen() ? 1 : 0);
}

namespace
{
// "Drain:<device id>:Active", ...
std::wstring DrainName(const std::wstring& id, const wchar_t* what)
{
    return L"Drain:" + id + L":" + what;
}
} // namespace

DrainState LoadDrain(const std::wstring& deviceId, bool adoptLegacy)
{
    constexpr uint64_t kMissing = ~0ull;
    DrainState s;
    if (GetQword(DrainName(deviceId, L"Active").c_str(), kMissing) == kMissing)
    {
        // Nothing saved for this device. Versions before 2.7 tracked a single mouse under these names.
        if (adoptLegacy && GetQword(L"DrainLegacyAdopted", 0) == 0 && GetQword(L"DrainActive", kMissing) != kMissing)
        {
            s.active = GetQword(L"DrainActive", 0) != 0;
            s.startPercent = static_cast<int>(GetQword(L"DrainStartPercent", 0));
            s.lastPercent = static_cast<int>(GetQword(L"DrainLastPercent", 0));
            s.activeSec = GetQword(L"DrainActiveSeconds", 0);
            SetQword(L"DrainLegacyAdopted", 1);
            SaveDrain(deviceId, s);
        }
        return s;
    }
    s.active = GetQword(DrainName(deviceId, L"Active").c_str(), 0) != 0;
    s.startPercent = static_cast<int>(GetQword(DrainName(deviceId, L"StartPercent").c_str(), 0));
    s.lastPercent = static_cast<int>(GetQword(DrainName(deviceId, L"LastPercent").c_str(), 0));
    s.activeSec = GetQword(DrainName(deviceId, L"ActiveSeconds").c_str(), 0);
    return s;
}

void SaveDrain(const std::wstring& deviceId, const DrainState& s)
{
    SetQword(DrainName(deviceId, L"Active").c_str(), s.active ? 1 : 0);
    SetQword(DrainName(deviceId, L"StartPercent").c_str(), static_cast<uint64_t>(s.startPercent));
    SetQword(DrainName(deviceId, L"LastPercent").c_str(), static_cast<uint64_t>(s.lastPercent));
    SetQword(DrainName(deviceId, L"ActiveSeconds").c_str(), s.activeSec);
}

int LowWarningPercent()
{
    // The menu offers kWarningChoices; any 0-99 value set in the registry is honoured too.
    // 100 would warn all the time: 2.7.0 saved it by mistake when "Automatic" was clicked.
    DWORD v = GetDword(L"LowWarningPercent", kDefaultWarningPercent);
    return v < 100 ? static_cast<int>(v) : kDefaultWarningPercent;
}

void SetLowWarningPercent(int percent)
{
    SetDword(L"LowWarningPercent", static_cast<DWORD>(percent));
}

IconStyle GetIconStyle()
{
    return GetDword(L"IconStyle", 0) == 1 ? IconStyle::Number : IconStyle::Battery;
}

void SetIconStyle(IconStyle style)
{
    SetDword(L"IconStyle", static_cast<DWORD>(style));
}

uint64_t GetQword(const wchar_t* name, uint64_t fallback)
{
    uint64_t v = 0;
    DWORD size = sizeof(v);
    return RegGetValueW(HKEY_CURRENT_USER, kKey, name, RRF_RT_REG_QWORD, nullptr, &v, &size) == ERROR_SUCCESS
               ? v
               : fallback;
}

void SetQword(const wchar_t* name, uint64_t value)
{
    RegSetKeyValueW(HKEY_CURRENT_USER, kKey, name, REG_QWORD, &value, sizeof(value));
}

std::wstring GetString(const wchar_t* name)
{
    DWORD size = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, kKey, name, RRF_RT_REG_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS ||
        size < sizeof(wchar_t))
        return {};
    std::wstring s(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, kKey, name, RRF_RT_REG_SZ, nullptr, s.data(), &size) != ERROR_SUCCESS)
        return {};
    s.resize(wcsnlen(s.c_str(), s.size()));
    return s;
}

void SetString(const wchar_t* name, const std::wstring& value)
{
    RegSetKeyValueW(HKEY_CURRENT_USER, kKey, name, REG_SZ, value.c_str(),
                    static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
}
} // namespace settings
