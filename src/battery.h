#pragma once
#include <string>

// What kind of device a battery belongs to. Shared by all battery sources (Logitech, later others).
enum class DeviceKind
{
    Unknown,
    Mouse,
    Trackpad,
    Trackball,
    Keyboard,
    Headset,
    Controller,
    Other,
};

inline bool IsPointing(DeviceKind k)
{
    return k == DeviceKind::Mouse || k == DeviceKind::Trackpad || k == DeviceKind::Trackball;
}

// For texts like "Mouse battery low".
inline const wchar_t* KindNoun(DeviceKind k)
{
    switch (k)
    {
    case DeviceKind::Mouse: return L"Mouse";
    case DeviceKind::Trackpad: return L"Trackpad";
    case DeviceKind::Trackball: return L"Trackball";
    case DeviceKind::Keyboard: return L"Keyboard";
    case DeviceKind::Headset: return L"Headset";
    case DeviceKind::Controller: return L"Controller";
    default: return L"Device";
    }
}

struct BatteryReading
{
    std::wstring name;
    int percent = 0;
    bool charging = false;
    bool full = false;
    bool estimated = false;   // approximate (from voltage or a coarse level): shown with "~"
    bool coarse = false;      // only a few steps (e.g. full / low): too jumpy for a time-left estimate
    int voltageMv = 0;
    std::wstring id;          // stable device id, e.g. "logitech:1a2b3c4d"; same over receiver and cable
    DeviceKind kind = DeviceKind::Unknown;
};
