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

DrainTracker::DrainTracker(std::wstring deviceId) : id_(std::move(deviceId)) {}

// "Drain:<device id>:Active", ...
std::wstring DrainTracker::Name(const wchar_t* what) const
{
    return L"Drain:" + id_ + L":" + what;
}

void DrainTracker::Load(bool adoptLegacy)
{
    constexpr uint64_t kMissing = ~0ull;
    lastTime_ = 0; // never bridge an app restart

    if (settings::GetQword(Name(L"Active").c_str(), kMissing) == kMissing)
    {
        // Nothing saved for this device. Versions before 2.7 tracked a single mouse under these names.
        if (adoptLegacy && settings::GetQword(L"DrainLegacyAdopted", 0) == 0 &&
            settings::GetQword(L"DrainActive", kMissing) != kMissing)
        {
            active_ = settings::GetQword(L"DrainActive", 0) != 0;
            startPercent_ = static_cast<int>(settings::GetQword(L"DrainStartPercent", 0));
            lastPercent_ = static_cast<int>(settings::GetQword(L"DrainLastPercent", 0));
            activeSec_ = settings::GetQword(L"DrainActiveSeconds", 0);
            settings::SetQword(L"DrainLegacyAdopted", 1);
            Save();
        }
        return;
    }
    active_ = settings::GetQword(Name(L"Active").c_str(), 0) != 0;
    startPercent_ = static_cast<int>(settings::GetQword(Name(L"StartPercent").c_str(), 0));
    lastPercent_ = static_cast<int>(settings::GetQword(Name(L"LastPercent").c_str(), 0));
    activeSec_ = settings::GetQword(Name(L"ActiveSeconds").c_str(), 0);
}

void DrainTracker::Save() const
{
    settings::SetQword(Name(L"Active").c_str(), active_ ? 1 : 0);
    settings::SetQword(Name(L"StartPercent").c_str(), static_cast<uint64_t>(startPercent_));
    settings::SetQword(Name(L"LastPercent").c_str(), static_cast<uint64_t>(lastPercent_));
    settings::SetQword(Name(L"ActiveSeconds").c_str(), activeSec_);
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
