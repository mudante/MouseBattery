#include <cwctype>
#include <functional>

#include "release.h"

namespace release
{
namespace
{
// ---------- minimal JSON reader ----------
// Just enough to walk objects and arrays and read string values. Every function takes the
// position of a value and returns the position after it; malformed input ends the walk.

using MemberFn = std::function<void(const std::string& key, size_t valueAt)>;
using ElementFn = std::function<void(size_t valueAt)>;

size_t SkipSpace(const std::string& s, size_t i)
{
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
    return i;
}

// s[i] is the opening quote. Returns the position after the closing quote, or s.size().
size_t SkipString(const std::string& s, size_t i)
{
    for (++i; i < s.size(); ++i)
    {
        if (s[i] == '\\') ++i;
        else if (s[i] == '"') return i + 1;
    }
    return s.size();
}

// The text of the string at s[i] with simple escapes resolved (\" \\ \/; others are kept as
// they are, which is fine for the ASCII values read here). Empty if it isn't a complete string.
std::string ReadString(const std::string& s, size_t i)
{
    std::string out;
    if (i >= s.size() || s[i] != '"') return out;
    for (++i;; ++i)
    {
        if (i >= s.size()) return {}; // cut off
        if (s[i] == '"') break;
        if (s[i] == '\\' && i + 1 < s.size())
        {
            char c = s[++i];
            if (c == '"' || c == '\\' || c == '/') out += c;
            else
            {
                out += '\\';
                out += c;
            }
        }
        else out += s[i];
    }
    return out;
}

// Any value (string, object, array, number, true/false/null) at s[i].
size_t SkipValue(const std::string& s, size_t i)
{
    i = SkipSpace(s, i);
    if (i >= s.size()) return i;
    if (s[i] == '"') return SkipString(s, i);
    if (s[i] == '{' || s[i] == '[')
    {
        int depth = 0;
        while (i < s.size())
        {
            char c = s[i];
            if (c == '"')
            {
                i = SkipString(s, i);
                continue;
            }
            if (c == '{' || c == '[') ++depth;
            else if (c == '}' || c == ']')
            {
                if (--depth == 0) return i + 1;
            }
            ++i;
        }
        return i;
    }
    while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ']' && s[i] != ' ' && s[i] != '\n' && s[i] != '\r' &&
           s[i] != '\t')
        ++i;
    return i;
}

// Calls f for each member of the object at s[i] (only its own members, not nested ones).
void ForEachMember(const std::string& s, size_t i, const MemberFn& f)
{
    i = SkipSpace(s, i);
    if (i >= s.size() || s[i] != '{') return;
    i = SkipSpace(s, i + 1);
    while (i < s.size() && s[i] == '"')
    {
        std::string key = ReadString(s, i);
        i = SkipSpace(s, SkipString(s, i));
        if (i >= s.size() || s[i] != ':') return;
        const size_t valueAt = SkipSpace(s, i + 1);
        f(key, valueAt);
        i = SkipSpace(s, SkipValue(s, valueAt));
        if (i >= s.size() || s[i] != ',') return;
        i = SkipSpace(s, i + 1);
    }
}

// Calls f for each element of the array at s[i].
void ForEachElement(const std::string& s, size_t i, const ElementFn& f)
{
    i = SkipSpace(s, i);
    if (i >= s.size() || s[i] != '[') return;
    i = SkipSpace(s, i + 1);
    while (i < s.size() && s[i] != ']')
    {
        f(i);
        const size_t next = SkipSpace(s, SkipValue(s, i));
        if (next <= i || next >= s.size() || s[next] != ',') return;
        i = SkipSpace(s, next + 1);
    }
}

std::wstring Widen(const std::string& s)
{
    return std::wstring(s.begin(), s.end()); // the values read here are ASCII
}
} // namespace

std::array<int, 3> ParseVersion(const std::wstring& s)
{
    std::array<int, 3> v{};
    size_t i = (!s.empty() && (s[0] == L'v' || s[0] == L'V')) ? 1 : 0;
    for (int part = 0; part < 3 && i < s.size(); ++part)
    {
        while (i < s.size() && std::iswdigit(s[i])) v[part] = v[part] * 10 + (s[i++] - L'0');
        if (i < s.size() && s[i] == L'.') ++i;
        else break;
    }
    return v;
}

std::wstring VersionString(const std::array<int, 3>& v)
{
    return std::to_wstring(v[0]) + L"." + std::to_wstring(v[1]) + L"." + std::to_wstring(v[2]);
}

bool IsNewer(const std::wstring& latest, const std::wstring& current)
{
    return ParseVersion(latest) > ParseVersion(current);
}

bool ParseLatest(const std::string& json, const std::string& assetName, Latest& out)
{
    out = {};
    std::string tag;
    size_t assetsAt = std::string::npos;
    ForEachMember(json, 0, [&](const std::string& key, size_t at) {
        if (key == "tag_name") tag = ReadString(json, at);
        if (key == "assets") assetsAt = at;
    });
    if (tag.empty()) return false;
    out.version = VersionString(ParseVersion(Widen(tag)));

    if (assetsAt == std::string::npos) return true;
    ForEachElement(json, assetsAt, [&](size_t at) {
        if (!out.assetUrl.empty()) return; // the first asset with that name
        std::string name, url, digest;
        ForEachMember(json, at, [&](const std::string& key, size_t v) {
            if (key == "name") name = ReadString(json, v);
            else if (key == "browser_download_url") url = ReadString(json, v);
            else if (key == "digest") digest = ReadString(json, v);
        });
        if (name != assetName || url.empty()) return;
        out.assetUrl = Widen(url);
        if (digest.rfind("sha256:", 0) == 0) out.sha256 = Widen(digest.substr(7));
    });
    return true;
}
} // namespace release
