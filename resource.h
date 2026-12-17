#pragma once
#define IDI_APP 1

// The app's version: change only these three numbers when releasing.
// Semantic versioning: new features bump MINOR, fixes bump PATCH.
#define MB_VERSION_MAJOR 2
#define MB_VERSION_MINOR 4
#define MB_VERSION_PATCH 0

#define MB_STR2(x) #x
#define MB_STR(x) MB_STR2(x)
#define MB_VERSION_STRING MB_STR(MB_VERSION_MAJOR) "." MB_STR(MB_VERSION_MINOR) "." MB_STR(MB_VERSION_PATCH)
