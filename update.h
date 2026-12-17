#pragma once
#include <string>

struct UpdateCheck
{
    bool ok = false;           // false: couldn't reach GitHub or read the answer
    std::wstring latest;       // e.g. "2.3.0" (without the leading v)
    bool newer = false;        // latest is newer than this build
    std::wstring error;        // when !ok
};

constexpr wchar_t kReleasesPage[] = L"https://github.com/mudante/MouseBattery/releases/latest";

// Asks GitHub for the latest release. Blocking (network); call from a worker thread.
UpdateCheck CheckForUpdate();

// This build's version, e.g. "2.3.0".
std::wstring CurrentVersion();
