#include <windows.h>

#include "drain.h"
#include "settings.h"

namespace
{
constexpr uint64_t kMaxGapSec = 10 * 60;   // readings come at least every 5 min while the mouse is awake
constexpr int kMinDropPercent = 3;         // need this much drop ...
constexpr uint64_t kMinActiveSec = 2 * 3600; // ... over this much use before estimating

uint64_t Now()
{
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}
} // namespace

void DrainTracker::Load()
{
    active_ = settings::GetQword(L"DrainActive", 0) != 0;
    startPercent_ = static_cast<int>(settings::GetQword(L"DrainStartPercent", 0));
    lastPercent_ = static_cast<int>(settings::GetQword(L"DrainLastPercent", 0));
    activeSec_ = settings::GetQword(L"DrainActiveSeconds", 0);
    lastTime_ = 0; // never bridge an app restart
}

void DrainTracker::Save() const
{
    settings::SetQword(L"DrainActive", active_ ? 1 : 0);
    settings::SetQword(L"DrainStartPercent", static_cast<uint64_t>(startPercent_));
    settings::SetQword(L"DrainLastPercent", static_cast<uint64_t>(lastPercent_));
    settings::SetQword(L"DrainActiveSeconds", activeSec_);
}

void DrainTracker::OnReading(int percent, bool charging)
{
    const uint64_t now = Now();

    if (charging)
    {
        if (active_) { active_ = false; activeSec_ = 0; Save(); }
        lastTime_ = 0;
        return;
    }

    // New discharge cycle, or it was charged while we weren't looking.
    if (!active_ || percent > lastPercent_ + 2)
    {
        active_ = true;
        startPercent_ = percent;
        lastPercent_ = percent;
        activeSec_ = 0;
        lastTime_ = now;
        Save();
        return;
    }

    if (lastTime_ && now > lastTime_)
    {
        uint64_t gap = (now - lastTime_) / 10'000'000; // 100 ns units -> seconds
        if (gap <= kMaxGapSec) activeSec_ += gap;
    }
    lastTime_ = now;
    lastPercent_ = percent;
    Save(); // readings arrive every few minutes at most, so this is cheap
}

void DrainTracker::OnDisconnected()
{
    lastTime_ = 0;
}

std::optional<double> DrainTracker::HoursLeft(int percent) const
{
    if (!active_) return std::nullopt;
    int dropped = startPercent_ - percent;
    if (dropped < kMinDropPercent || activeSec_ < kMinActiveSec) return std::nullopt;
    double percentPerSec = static_cast<double>(dropped) / static_cast<double>(activeSec_);
    return percent / percentPerSec / 3600.0;
}
