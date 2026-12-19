#pragma once
#include "source.h"

// Diagnostics: logs everything Windows reports about connected game controllers and their
// batteries, through both XInput and Windows.Gaming.Input. Blocking (waits a moment for
// Windows.Gaming.Input to list the controllers).
void ProbeControllers(const LogFn& log);

// Diagnostics: for `seconds`, logs which mice and game controllers send input while this app is
// in the background, through raw input (mice and HID game controllers), XInput and
// Windows.Gaming.Input. Logs only *which* device and how often, never keys or positions.
// Blocking (runs its own hidden window and message loop).
void ProbeInput(int seconds, const LogFn& log);