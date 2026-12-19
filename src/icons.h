#pragma once
#include <windows.h>

#include <string>

#include "battery.h"
#include "settings.h"

// Pixel size of a tray icon right now (follows display scaling changes without a sign-out).
int TrayIconSize();

// Whether the taskbar uses the light theme (the icon outline is drawn dark then).
bool TaskbarIsLight();

// Tray icon for a reading (nullptr = mouse not available), in the given style.
HICON MakeTrayIcon(const BatteryReading* r, settings::IconStyle style, bool lightTaskbar, int size);

// Development aid: renders every icon state, enlarged, into a .bmp file.
bool WriteIconPreview(const std::wstring& path, int size);
