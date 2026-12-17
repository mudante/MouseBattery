// "Check for updates": asks the GitHub API for the latest release tag.
// Only runs when the user picks the menu item; sends nothing but the request itself.

#include <windows.h>
#include <winhttp.h>

#include <array>
#include <string>

#include "resource.h"
#include "update.h"

#pragma comment(lib, "winhttp.lib")

namespace
{
constexpr wchar_t kHost[] = L"api.github.com";
constexpr wchar_t kPath[] = L"/repos/mudante/MouseBattery/releases/latest";

struct Handle
{
    HINTERNET h = nullptr;
    ~Handle() { if (h) WinHttpCloseHandle(h); }
};

// Parses "v2.3.0" / "2.3.0" into {2, 3, 0}; missing parts are 0.
std::array<int, 3> ParseVersion(const std::wstring& s)
{
    std::array<int, 3> v{};
    size_t i = (!s.empty() && (s[0] == L'v' || s[0] == L'V')) ? 1 : 0;
    for (int part = 0; part < 3 && i < s.size(); ++part)
    {
        while (i < s.size() && iswdigit(s[i])) v[part] = v[part] * 10 + (s[i++] - L'0');
        if (i < s.size() && s[i] == L'.') ++i;
        else break;
    }
    return v;
}

// Minimal extraction of "tag_name": "..." from the JSON reply.
std::wstring ExtractTag(const std::string& json)
{
    size_t k = json.find("\"tag_name\"");
    if (k == std::string::npos) return {};
    size_t q1 = json.find('"', json.find(':', k) + 1);
    if (q1 == std::string::npos) return {};
    size_t q2 = json.find('"', q1 + 1);
    if (q2 == std::string::npos) return {};
    std::string tag = json.substr(q1 + 1, q2 - q1 - 1);
    return std::wstring(tag.begin(), tag.end());
}
} // namespace

std::wstring CurrentVersion()
{
    return std::to_wstring(MB_VERSION_MAJOR) + L"." + std::to_wstring(MB_VERSION_MINOR) + L"." +
           std::to_wstring(MB_VERSION_PATCH);
}

UpdateCheck CheckForUpdate()
{
    UpdateCheck result;
    const std::wstring agent = L"MouseBattery/" + CurrentVersion(); // GitHub requires a User-Agent

    Handle session{WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                               WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session.h) { result.error = L"Couldn't start the network request."; return result; }
    WinHttpSetTimeouts(session.h, 5000, 5000, 10000, 10000);

    Handle connect{WinHttpConnect(session.h, kHost, INTERNET_DEFAULT_HTTPS_PORT, 0)};
    Handle request{connect.h ? WinHttpOpenRequest(connect.h, L"GET", kPath, nullptr, WINHTTP_NO_REFERER,
                                                  WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                             : nullptr};
    const wchar_t* headers = L"Accept: application/vnd.github+json\r\n";
    if (!request.h ||
        !WinHttpSendRequest(request.h, headers, static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.h, nullptr))
    {
        result.error = L"Couldn't reach GitHub. Are you online?";
        return result;
    }

    DWORD status = 0, size = sizeof(status);
    WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &status, &size, WINHTTP_NO_HEADER_INDEX);
    if (status != 200)
    {
        result.error = L"GitHub answered with status " + std::to_wstring(status) + L".";
        return result;
    }

    std::string body;
    for (;;)
    {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(request.h, &avail) || avail == 0) break;
        std::string chunk(avail, '\0');
        DWORD read = 0;
        if (!WinHttpReadData(request.h, chunk.data(), avail, &read) || read == 0) break;
        body.append(chunk.data(), read);
        if (body.size() > 1 << 20) break; // the reply is a few KB; don't read without bound
    }

    std::wstring tag = ExtractTag(body);
    if (tag.empty()) { result.error = L"Couldn't read the latest version from GitHub."; return result; }

    auto latest = ParseVersion(tag);
    auto current = ParseVersion(CurrentVersion());
    result.ok = true;
    result.latest = std::to_wstring(latest[0]) + L"." + std::to_wstring(latest[1]) + L"." + std::to_wstring(latest[2]);
    result.newer = latest > current;
    return result;
}
