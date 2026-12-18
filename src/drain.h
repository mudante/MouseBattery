#pragma once
#include <cstdint>
#include <optional>
#include <string>

// Estimates hours of use left from how fast a device's battery drains while it's in use.
// Only time with the device awake counts (gaps longer than kMaxGapSec between readings, e.g.
// device asleep or PC off, are skipped). Survives restarts via the registry; resets on charge.
// One tracker per device, saved under names that include the device id.
class DrainTracker
{
public:
    explicit DrainTracker(std::wstring deviceId = L"");

    // adoptLegacy: if this device has no saved data yet, take over the single-device data that
    // versions before 2.7 saved (once, for the first mouse), so its estimate isn't lost.
    void Load(bool adoptLegacy);
    void OnReading(int percent, bool charging);
    void OnDisconnected(); // device asleep/unreachable: don't count the time until it's back
    std::optional<double> HoursLeft(int percent) const;

private:
    void Save() const;
    std::wstring Name(const wchar_t* what) const;

    std::wstring id_;
    bool active_ = false;
    int startPercent_ = 0;
    int lastPercent_ = 0;
    uint64_t activeSec_ = 0;
    uint64_t lastTime_ = 0; // FILETIME of last reading in the chain, 0 = chain broken
};
