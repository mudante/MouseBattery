// Update check and self-update against this project's GitHub releases.
// Only runs when the user picks "Check for updates..."; sends nothing but the requests themselves.

#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

#include <array>
#include <string>
#include <vector>

#include "resource.h"
#include "update.h"

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "version.lib")

namespace
{
constexpr wchar_t kApiHost[] = L"api.github.com";
constexpr wchar_t kApiPath[] = L"/repos/mudante/MouseBattery/releases/latest";
constexpr char kAssetName[] = "MouseBattery.exe";
constexpr size_t kMaxDownload = 32u << 20; // the exe is ~400 KB; refuse anything absurd

struct Handle
{
    HINTERNET h = nullptr;
    ~Handle() { if (h) WinHttpCloseHandle(h); }
};

std::wstring Widen(const std::string& s)
{
    return std::wstring(s.begin(), s.end()); // the values we read are ASCII
}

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

std::wstring VersionString(const std::array<int, 3>& v)
{
    return std::to_wstring(v[0]) + L"." + std::to_wstring(v[1]) + L"." + std::to_wstring(v[2]);
}

// Minimal JSON helper: the string value of "key" at or after `from`; `at` gets its position.
std::string StringValue(const std::string& json, const char* key, size_t from, size_t* at = nullptr)
{
    std::string k = std::string("\"") + key + "\"";
    size_t p = json.find(k, from);
    if (p == std::string::npos) return {};
    size_t colon = json.find(':', p + k.size());
    if (colon == std::string::npos) return {};
    size_t q1 = colon + 1;
    while (q1 < json.size() && json[q1] == ' ') ++q1;
    if (q1 >= json.size() || json[q1] != '"') return {}; // null or not a string
    size_t q2 = json.find('"', q1 + 1);
    if (q2 == std::string::npos) return {};
    if (at) *at = p;
    return json.substr(q1 + 1, q2 - q1 - 1);
}

// GET over HTTPS (follows GitHub's redirect to its download host). Returns false on failure.
bool HttpsGet(const std::wstring& url, const wchar_t* accept, std::string& body, std::wstring& error)
{
    URL_COMPONENTSW parts{sizeof(parts)};
    wchar_t host[256]{}, path[2048]{};
    parts.lpszHostName = host;
    parts.dwHostNameLength = static_cast<DWORD>(std::size(host));
    parts.lpszUrlPath = path;
    parts.dwUrlPathLength = static_cast<DWORD>(std::size(path));
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS)
    {
        error = L"Unexpected download address.";
        return false;
    }

    const std::wstring agent = L"MouseBattery/" + CurrentVersion(); // GitHub requires a User-Agent
    Handle session{WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                               WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session.h) { error = L"Couldn't start the network request."; return false; }
    WinHttpSetTimeouts(session.h, 5000, 5000, 15000, 30000);

    Handle connect{WinHttpConnect(session.h, host, parts.nPort, 0)};
    Handle request{connect.h ? WinHttpOpenRequest(connect.h, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                                  WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                             : nullptr};
    std::wstring headers = std::wstring(L"Accept: ") + accept + L"\r\n";
    if (!request.h ||
        !WinHttpSendRequest(request.h, headers.c_str(), static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.h, nullptr))
    {
        error = L"Couldn't reach GitHub. Are you online?";
        return false;
    }

    DWORD status = 0, size = sizeof(status);
    WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &status, &size, WINHTTP_NO_HEADER_INDEX);
    if (status != 200)
    {
        error = L"GitHub answered with status " + std::to_wstring(status) + L".";
        return false;
    }

    body.clear();
    for (;;)
    {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(request.h, &avail)) { error = L"The download was interrupted."; return false; }
        if (avail == 0) break;
        std::string chunk(avail, '\0');
        DWORD read = 0;
        if (!WinHttpReadData(request.h, chunk.data(), avail, &read)) { error = L"The download was interrupted."; return false; }
        if (read == 0) break;
        body.append(chunk.data(), read);
        if (body.size() > kMaxDownload) { error = L"The download is unexpectedly large."; return false; }
    }
    return true;
}

std::wstring Sha256Hex(const std::string& data)
{
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return {};
    std::array<UCHAR, 32> hash{};
    NTSTATUS st = BCryptHash(alg, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())),
                             static_cast<ULONG>(data.size()), hash.data(), static_cast<ULONG>(hash.size()));
    BCryptCloseAlgorithmProvider(alg, 0);
    if (st != 0) return {};
    std::wstring hex;
    wchar_t b[3];
    for (UCHAR c : hash)
    {
        swprintf_s(b, L"%02x", c);
        hex += b;
    }
    return hex;
}

// "a.b.c" from a file's version resource, or empty.
std::wstring FileVersion(const std::wstring& path)
{
    DWORD dummy = 0, size = GetFileVersionInfoSizeW(path.c_str(), &dummy);
    if (!size) return {};
    std::vector<BYTE> buf(size);
    VS_FIXEDFILEINFO* info = nullptr;
    UINT len = 0;
    if (!GetFileVersionInfoW(path.c_str(), 0, size, buf.data()) ||
        !VerQueryValueW(buf.data(), L"\\", reinterpret_cast<void**>(&info), &len) || !info)
        return {};
    return VersionString({HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS), HIWORD(info->dwFileVersionLS)});
}

bool WriteAll(const std::wstring& path, const std::string& data)
{
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = WriteFile(f, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) && written == data.size();
    CloseHandle(f);
    return ok;
}
} // namespace

std::wstring ExePath()
{
    std::wstring p(MAX_PATH, L'\0');
    for (;;)
    {
        DWORD n = GetModuleFileNameW(nullptr, p.data(), static_cast<DWORD>(p.size()));
        if (n < p.size()) { p.resize(n); return p; }
        p.resize(p.size() * 2);
    }
}

std::wstring CurrentVersion()
{
    return VersionString({MB_VERSION_MAJOR, MB_VERSION_MINOR, MB_VERSION_PATCH});
}

UpdateCheck CheckForUpdate()
{
    UpdateCheck result;
    std::string body;
    if (!HttpsGet(std::wstring(L"https://") + kApiHost + kApiPath, L"application/vnd.github+json", body, result.error))
        return result;

    std::string tag = StringValue(body, "tag_name", 0);
    if (tag.empty()) { result.error = L"Couldn't read the latest version from GitHub."; return result; }

    auto latest = ParseVersion(Widen(tag));
    result.ok = true;
    result.latest = VersionString(latest);
    result.newer = latest > ParseVersion(CurrentVersion());

    // Find the MouseBattery.exe asset: its "name", then (in GitHub's field order) "digest" and
    // "browser_download_url" of the same asset.
    size_t from = body.find("\"assets\"");
    while (from != std::string::npos)
    {
        size_t nameAt = 0;
        std::string name = StringValue(body, "name", from, &nameAt);
        if (name.empty()) break;
        from = nameAt + 1;
        if (name != kAssetName) continue;

        size_t urlAt = 0, digestAt = 0;
        std::string url = StringValue(body, "browser_download_url", nameAt, &urlAt);
        std::string digest = StringValue(body, "digest", nameAt, &digestAt);
        if (url.empty()) break;
        result.assetUrl = Widen(url);
        if (digestAt && digestAt < urlAt && digest.rfind("sha256:", 0) == 0) result.sha256 = Widen(digest.substr(7));
        break;
    }
    return result;
}

InstallResult InstallUpdate(const UpdateCheck& update)
{
    InstallResult result;
    if (update.assetUrl.empty())
    {
        result.error = L"This release has no MouseBattery.exe to download.";
        return result;
    }

    std::string data;
    if (!HttpsGet(update.assetUrl, L"application/octet-stream", data, result.error)) return result;

    // Verify before touching the installed exe.
    if (data.size() < 1024 || data[0] != 'M' || data[1] != 'Z')
    {
        result.error = L"The download isn't a Windows program.";
        return result;
    }
    if (!update.sha256.empty() && _wcsicmp(Sha256Hex(data).c_str(), update.sha256.c_str()) != 0)
    {
        result.error = L"The download doesn't match GitHub's checksum.";
        return result;
    }

    const std::wstring exe = ExePath();
    const std::wstring fresh = exe + L".new";
    const std::wstring old = exe + L".old";

    if (!WriteAll(fresh, data))
    {
        result.error = L"Couldn't save the download next to the app (is the folder read-only?).";
        DeleteFileW(fresh.c_str());
        return result;
    }
    if (FileVersion(fresh) != update.latest)
    {
        result.error = L"The downloaded file has an unexpected version.";
        DeleteFileW(fresh.c_str());
        return result;
    }

    // A running exe can be renamed but not overwritten: move it aside, then move the new one in.
    DeleteFileW(old.c_str());
    if (!MoveFileExW(exe.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING))
    {
        result.error = L"Couldn't replace the app's file (is the folder read-only?).";
        DeleteFileW(fresh.c_str());
        return result;
    }
    if (!MoveFileExW(fresh.c_str(), exe.c_str(), 0))
    {
        MoveFileExW(old.c_str(), exe.c_str(), 0); // put the original back
        result.error = L"Couldn't put the new version in place.";
        DeleteFileW(fresh.c_str());
        return result;
    }

    result.ok = true;
    return result;
}

void CleanUpAfterUpdate()
{
    const std::wstring old = ExePath() + L".old";
    for (int i = 0; i < 20; ++i)
    {
        if (DeleteFileW(old.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND) return;
        Sleep(250); // the previous instance may still be exiting
    }
}
