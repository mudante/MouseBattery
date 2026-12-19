#include "drain.h"

bool DrainTracker::OnReading(int percent, bool charging, uint64_t now)
{
    DrainState& s = state_;
    if (charging)
    {
        lastTime_ = 0;
        if (!s.active) return false;
        s.active = false;
        s.activeSec = 0;
        return true;
    }

    // New discharge cycle, or it was charged while we weren't looking.
    if (!s.active || percent > s.lastPercent + 2)
    {
        s.active = true;
        s.startPercent = percent;
        s.lastPercent = percent;
        s.activeSec = 0;
        lastTime_ = now;
        return true;
    }

    if (lastTime_ && now > lastTime_)
    {
        uint64_t gap = (now - lastTime_) / 10'000'000; // 100 ns units -> seconds
        if (gap <= kMaxGapSec) s.activeSec += gap;
    }
    lastTime_ = now;
    s.lastPercent = percent;
    return true; // readings arrive every few minutes at most, so saving each one is cheap
}

std::optional<double> DrainTracker::HoursLeft(int percent) const
{
    if (!state_.active) return std::nullopt;
    int dropped = state_.startPercent - percent;
    if (dropped < kMinDropPercent || state_.activeSec < kMinActiveSec) return std::nullopt;
    double percentPerSec = static_cast<double>(dropped) / static_cast<double>(state_.activeSec);
    return percent / percentPerSec / 3600.0;
}
