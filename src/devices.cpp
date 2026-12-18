#include <algorithm>
#include <cwchar>

#include "devices.h"

namespace
{
// How suitable a device is for "automatic": pointing device > unknown kind > anything else.
int Rank(const DeviceInfo& d)
{
    return IsPointing(d.kind) ? 2 : d.kind == DeviceKind::Unknown ? 1 : 0;
}

std::wstring Clean(std::wstring s)
{
    for (auto& c : s)
        if (c == L'\t' || c == L'\n' || c == L'\r') c = L' ';
    return s;
}

std::vector<std::wstring> Split(const std::wstring& s, wchar_t sep)
{
    std::vector<std::wstring> out;
    size_t start = 0;
    for (;;)
    {
        size_t at = s.find(sep, start);
        out.push_back(s.substr(start, at == std::wstring::npos ? std::wstring::npos : at - start));
        if (at == std::wstring::npos) return out;
        start = at + 1;
    }
}
} // namespace

// ---------- persistence ----------
// One line per device: id, name, kind, last percent, last estimated, last seen (tab-separated).

void DeviceManager::Load(const std::wstring& known, const std::wstring& selected, bool pointingSeen)
{
    devices_.clear();
    for (const auto& line : Split(known, L'\n'))
    {
        auto f = Split(line, L'\t');
        if (f.size() < 6 || f[0].empty() || Find(f[0])) continue;
        DeviceInfo d;
        d.id = f[0];
        d.name = f[1];
        long kind = std::wcstol(f[2].c_str(), nullptr, 10);
        d.kind = kind >= 0 && kind <= static_cast<long>(DeviceKind::Other) ? static_cast<DeviceKind>(kind)
                                                                           : DeviceKind::Unknown;
        long pct = std::wcstol(f[3].c_str(), nullptr, 10);
        d.lastPercent = pct >= 0 && pct <= 100 ? static_cast<int>(pct) : -1;
        d.lastEstimated = f[4] == L"1";
        d.lastSeen = std::wcstoull(f[5].c_str(), nullptr, 10);
        devices_.push_back(d);
    }
    pointingSeen_ = pointingSeen ||
                    std::any_of(devices_.begin(), devices_.end(), [](const DeviceInfo& d) { return IsPointing(d.kind); });
    selected_ = Find(selected) ? selected : L"";
    autoPick_.clear();
    Trim();
    Pick();
}

std::wstring DeviceManager::SaveKnown() const
{
    std::wstring out;
    for (const auto& d : devices_)
    {
        if (!out.empty()) out += L'\n';
        out += Clean(d.id) + L'\t' + Clean(d.name) + L'\t' + std::to_wstring(static_cast<int>(d.kind)) + L'\t' +
               std::to_wstring(d.lastPercent) + L'\t' + (d.lastEstimated ? L"1" : L"0") + L'\t' +
               std::to_wstring(d.lastSeen);
    }
    return out;
}

// ---------- updates ----------

DeviceInfo& DeviceManager::Upsert(const BatteryReading& r, uint64_t now)
{
    auto it = std::find_if(devices_.begin(), devices_.end(), [&](const DeviceInfo& d) { return d.id == r.id; });
    if (it == devices_.end())
    {
        devices_.push_back(DeviceInfo{r.id});
        it = devices_.end() - 1;
    }
    DeviceInfo& d = *it;
    if (!r.name.empty()) d.name = r.name;
    if (r.kind != DeviceKind::Unknown) d.kind = r.kind;
    d.reading = r;
    d.lastPercent = r.percent;
    d.lastEstimated = r.estimated;
    d.lastSeen = now;
    if (IsPointing(d.kind)) pointingSeen_ = true;
    return d;
}

void DeviceManager::ApplyScan(const std::wstring& prefix, const std::vector<BatteryReading>& found, uint64_t now)
{
    for (auto& d : devices_)
    {
        if (d.id.compare(0, prefix.size(), prefix) != 0) continue;
        bool answered = std::any_of(found.begin(), found.end(), [&](const BatteryReading& r) { return r.id == d.id; });
        if (!answered) d.reading.reset();
    }
    for (const auto& r : found)
        if (!r.id.empty()) Upsert(r, now);
    Trim();
    Pick();
}

void DeviceManager::OnReading(const BatteryReading& r, uint64_t now)
{
    if (r.id.empty()) return;
    Upsert(r, now);
    Trim();
    Pick();
}

void DeviceManager::OnDisconnected(const std::wstring& id)
{
    for (auto& d : devices_)
        if (d.id == id) d.reading.reset();
    Pick();
}

// Keeps the list bounded: forgets the disconnected device seen longest ago (never the shown one).
void DeviceManager::Trim()
{
    while (devices_.size() > kMaxDevices)
    {
        auto victim = devices_.end();
        for (auto it = devices_.begin(); it != devices_.end(); ++it)
        {
            if (it->reading || it->id == selected_ || it->id == autoPick_) continue;
            if (victim == devices_.end() || it->lastSeen < victim->lastSeen) victim = it;
        }
        if (victim == devices_.end()) return;
        devices_.erase(victim);
    }
}

// ---------- selection ----------

bool DeviceManager::Eligible(const DeviceInfo& d) const
{
    // A keyboard, headset etc. only if no pointing device was ever seen: otherwise the mouse is
    // just asleep and showing the keyboard's battery would be misleading.
    return Rank(d) > 0 || !pointingSeen_;
}

bool DeviceManager::OnActivity(const std::wstring& id)
{
    const DeviceInfo* d = Find(id);
    if (!d || !(IsPointing(d->kind) || d->kind == DeviceKind::Controller)) return false;
    const std::wstring before = autoPick_;
    lastUsed_ = id;
    Pick();
    return autoPick_ != before;
}

void DeviceManager::Pick()
{
    // The mouse or controller in use, while it's connected.
    if (const DeviceInfo* used = Find(lastUsed_); used && used->reading)
    {
        autoPick_ = lastUsed_;
        return;
    }

    const DeviceInfo* current = Find(autoPick_);

    // Best connected device; stay with the current one if it's still connected and as suitable.
    const DeviceInfo* best = nullptr;
    for (const auto& d : devices_)
        if (d.reading && Eligible(d) && (!best || Rank(d) > Rank(*best))) best = &d;
    if (best)
    {
        if (!(current && current->reading && Eligible(*current) && Rank(*current) == Rank(*best)))
            autoPick_ = best->id;
        return;
    }

    // Nothing connected: keep showing the last pick (asleep), or the best device seen before.
    if (current && Eligible(*current)) return;
    for (const auto& d : devices_)
        if (Eligible(d) && (!best || Rank(d) > Rank(*best) || (Rank(d) == Rank(*best) && d.lastSeen > best->lastSeen)))
            best = &d;
    autoPick_ = best ? best->id : L"";
}

void DeviceManager::SelectAutomatic()
{
    selected_.clear();
    Pick();
}

void DeviceManager::Select(const std::wstring& id)
{
    if (Find(id)) selected_ = id;
}

void DeviceManager::ForgetDisconnected()
{
    const DeviceInfo* shown = Shown();
    const std::wstring keep = shown ? shown->id : L"";
    devices_.erase(std::remove_if(devices_.begin(), devices_.end(),
                                  [&](const DeviceInfo& d) { return !d.reading && d.id != keep; }),
                   devices_.end());
    pointingSeen_ = std::any_of(devices_.begin(), devices_.end(), [](const DeviceInfo& d) { return IsPointing(d.kind); });
    if (!Find(selected_)) selected_.clear();
    if (!Find(autoPick_)) autoPick_.clear();
    Pick();
}

const DeviceInfo* DeviceManager::Find(const std::wstring& id) const
{
    if (id.empty()) return nullptr;
    for (const auto& d : devices_)
        if (d.id == id) return &d;
    return nullptr;
}

const DeviceInfo* DeviceManager::Shown() const
{
    if (const DeviceInfo* d = Find(selected_)) return d;
    return Find(autoPick_);
}

std::vector<const DeviceInfo*> DeviceManager::ForMenu() const
{
    std::vector<const DeviceInfo*> out;
    for (const auto& d : devices_) out.push_back(&d);
    std::stable_sort(out.begin(), out.end(), [](const DeviceInfo* a, const DeviceInfo* b) {
        if (IsPointing(a->kind) != IsPointing(b->kind)) return IsPointing(a->kind);
        return a->name < b->name;
    });
    return out;
}
