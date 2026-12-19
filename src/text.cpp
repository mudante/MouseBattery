#include <cmath>
#include <cwchar>
#include <cwctype>

#include "text.h"

namespace text
{
std::wstring Level(int percent, bool estimated)
{
    return (estimated ? L"~" : L"") + std::to_wstring(percent) + L"%";
}

std::wstring Level(const BatteryReading& r)
{
    return Level(r.percent, r.estimated);
}

std::wstring TimeLeft(double hours)
{
    if (hours < 1) return L"Less than 1 h of use left";
    if (hours < 48) return L"About " + std::to_wstring(std::lround(hours)) + L" h of use left";
    return L"About " + std::to_wstring(std::lround(hours / 24)) + L" days of use left";
}

bool WantsTimeLeft(const BatteryReading& r)
{
    return !r.charging && !r.full && !r.coarse;
}

std::wstring Tooltip(const DeviceInfo* d, std::optional<double> hoursLeft, const std::wstring& lastSeen)
{
    if (!d) return L"Mouse not found (asleep, off, or no receiver)";
    if (d->reading)
    {
        const BatteryReading& r = *d->reading;
        std::wstring s = d->name + L": " + Level(r) + (r.full ? L" (fully charged)" : r.charging ? L" (charging)" : L"");
        // Until there's enough data (~2 h of use and a 3% drop), say so instead of showing nothing.
        if (WantsTimeLeft(r)) s += L"\n" + (hoursLeft ? TimeLeft(*hoursLeft) : std::wstring(L"Estimating time left…"));
        return s;
    }
    std::wstring s = d->name + L": asleep or disconnected";
    if (d->lastPercent >= 0) s += L"\nLast: " + Level(d->lastPercent, d->lastEstimated) + L" at " + lastSeen;
    return s;
}

std::wstring MenuStatus(const DeviceInfo& d)
{
    if (d.reading)
    {
        const BatteryReading& r = *d.reading;
        return Level(r) + (r.full ? L" charged" : r.charging ? L" charging" : L"");
    }
    if (d.lastPercent >= 0) return L"asleep (" + Level(d.lastPercent, d.lastEstimated) + L")";
    return L"asleep";
}

std::wstring MenuName(const DeviceInfo& d, const std::vector<const DeviceInfo*>& all)
{
    int same = 0;
    for (const DeviceInfo* o : all) same += o->name == d.name;
    if (same < 2) return d.name;
    return d.name + L" (" + d.id.substr(d.id.size() > 4 ? d.id.size() - 4 : 0) + L")";
}

Notification LowBattery(const BatteryReading& r, bool critical, std::optional<double> hoursLeft)
{
    const std::wstring noun = KindNoun(r.kind);
    const std::wstring start = r.name + L" is at " + Level(r) + L". ";
    if (critical) return {noun + L" battery almost empty", start + L"Charge it now."};

    std::wstring hint = r.kind == DeviceKind::Controller ? L"Replace or charge the batteries soon." : L"Charge it soon.";
    if (hoursLeft && !r.coarse) hint = TimeLeft(*hoursLeft) + L".";
    return {noun + L" battery low", start + hint};
}

std::wstring Hex4(unsigned v)
{
    wchar_t b[8];
    swprintf(b, 8, L"%04X", v & 0xFFFF);
    return b;
}

bool ParseVidPid(const std::wstring& path, unsigned short& vid, unsigned short& pid)
{
    std::wstring up = path;
    for (auto& c : up) c = static_cast<wchar_t>(std::towupper(c));
    auto hex4 = [&](const wchar_t* key, unsigned short& out) {
        size_t at = up.find(key);
        if (at == std::wstring::npos || at + 8 > up.size()) return false;
        unsigned v = 0;
        for (size_t i = at + 4; i < at + 8; ++i)
        {
            wchar_t c = up[i];
            if (!std::iswxdigit(c)) return false;
            v = v * 16 + static_cast<unsigned>(c <= L'9' ? c - L'0' : c - L'A' + 10);
        }
        out = static_cast<unsigned short>(v);
        return true;
    };
    unsigned short v = 0, p = 0;
    if (!hex4(L"VID_", v) || !hex4(L"PID_", p)) return false;
    vid = v;
    pid = p;
    return true;
}
} // namespace text
