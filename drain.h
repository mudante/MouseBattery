#pragma once
#include <cstdint>
#include <optional>

// Estimates hours of use left from how fast the battery drains while the mouse is in use.
// Only time with the mouse awake counts (gaps longer than kMaxGapSec between readings, e.g.
// mouse asleep or PC off, are skipped). Survives restarts via the registry; resets on charge.
class DrainTracker
{
public:
    void Load();
    void OnReading(int percent, bool charging);
    void OnDisconnected(); // mouse asleep/unreachable: don't count the time until it's back
    std::optional<double> HoursLeft(int percent) const;

private:
    void Save() const;

    bool active_ = false;
    int startPercent_ = 0;
    int lastPercent_ = 0;
    uint64_t activeSec_ = 0;
    uint64_t lastTime_ = 0; // FILETIME of last reading in the chain, 0 = chain broken
};
