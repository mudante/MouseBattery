#pragma once
#include <string>

struct UpdateCheck
{
    bool ok = false;           // false: couldn't reach GitHub or read the answer
    std::wstring latest;       // e.g. "2.4.0" (without the leading v)
    bool newer = false;        // latest is newer than this build
    std::wstring assetUrl;     // download URL of MouseBattery.exe in that release (may be empty)
    std::wstring sha256;       // its SHA-256 as lowercase hex, if GitHub reported one
    std::wstring error;        // when !ok
};

struct InstallResult
{
    bool ok = false;
    std::wstring error;        // when !ok
};

constexpr wchar_t kReleasesPage[] = L"https://github.com/mudante/MouseBattery/releases/latest";

// Asks GitHub for the latest release. Blocking (network); call from a worker thread.
UpdateCheck CheckForUpdate();

// Downloads the release exe next to this one, verifies it (Windows program, version matches
// the release, SHA-256 matches GitHub's) and swaps it in place of the running exe, which is
// renamed to "<exe>.old". On failure the original exe is left (or put back) in place.
// Blocking; call from a worker thread. The caller then starts the new exe and exits.
InstallResult InstallUpdate(const UpdateCheck& update);

// Removes "<exe>.old" left behind by an update (retries briefly while it's still in use).
void CleanUpAfterUpdate();

// This build's version, e.g. "2.4.0".
std::wstring CurrentVersion();

// Full path of the running exe.
std::wstring ExePath();
