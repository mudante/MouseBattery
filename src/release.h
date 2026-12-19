#pragma once
#include <array>
#include <string>

// Reading GitHub's "latest release" answer and comparing versions. Pure (no network), so it can
// be unit tested; update.cpp does the requests.
namespace release
{
// "v2.3.0" / "2.3.0" -> {2, 3, 0}; missing or non-numeric parts are 0.
std::array<int, 3> ParseVersion(const std::wstring& s);
// {2, 3, 0} -> "2.3.0".
std::wstring VersionString(const std::array<int, 3>& v);
// True if `latest` is a higher version than `current`.
bool IsNewer(const std::wstring& latest, const std::wstring& current);

struct Latest
{
    std::wstring version;  // e.g. "2.7.3" (from tag_name, without the v)
    std::wstring assetUrl; // browser_download_url of the asset named `assetName`, or empty
    std::wstring sha256;   // its digest as hex, if GitHub reported a sha256 one
};

// Parses the JSON of GET /repos/{owner}/{repo}/releases/latest. Looks only at the release's own
// tag_name and assets[] (name, digest, browser_download_url), in any order, so fields elsewhere
// (the uploader, the release notes) can't be mistaken for them. Returns false if the answer isn't
// a JSON object with a tag_name.
bool ParseLatest(const std::string& json, const std::string& assetName, Latest& out);
} // namespace release
