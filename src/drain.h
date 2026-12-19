#pragma once
#include <cstdint>
#include <optional>

// What a drain tracker remembers across restarts (settings::LoadDrain / SaveDrain).
struct DrainState
{
    bool active = false;   // in a discharge cycle (since the last charge, or since first seen)
    int startPercent = 0;  // level when the cycle started
    int lastPercent = 0;   // last level seen in the cycle
    uint64_t activeSec = 0; // time in use during the cycle
};

// Estimates hours of use left from how fast a device's battery drains while it's in use.
// Only time with the device awake counts: gaps longer than kMaxGapSec between readings (device
// asleep, PC off) and the time across a restart are skipped. Resets on charge. One per device.
// Pure logic: the caller passes the time and saves State() when OnReading says it changed.
class DrainTracker
{
public:
    static constexpr uint64_t kMaxGapSec = 10 * 60;      // readings come at least every 5 min while awake
    static constexpr int kMinDropPercent = 3;            // need this much drop ...
    static constexpr uint64_t kMinActiveSec = 2 * 3600;  // ... over this much use before estimating

    explicit DrainTracker(const DrainState& saved = {}) : state_(saved) {}

    // A reading at `now` (FILETIME units: 100 ns). Returns true if State() changed.
    bool OnReading(int percent, bool charging, uint64_t now);
    void OnDisconnected() { lastTime_ = 0; } // asleep/unreachable: don't count the time until it's back
    std::optional<double> HoursLeft(int percent) const;

    const DrainState& State() const { return state_; }

private:
    DrainState state_;
    uint64_t lastTime_ = 0; // time of the last reading in the chain, 0 = chain broken
};
