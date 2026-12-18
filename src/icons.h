#pragma once
#include <windows.h>

#include <string>

#include "battery.h"
#include "settings.h"

// Tray icon for a reading (nullptr = mouse not available), in the given style.
HICON MakeTrayIcon(const BatteryReading* r, settings::IconStyle style, bool lightTaskbar, int size);

// Development aid: renders every icon state, enlarged, into a .bmp file.
bool WriteIconPreview(const std::wstring& path, int size);
