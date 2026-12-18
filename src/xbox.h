#pragma once
#include "source.h"

#include <memory>

// Xbox controllers (e.g. on the Xbox Wireless Adapter), through Windows.Gaming.Input.
// XInput can't be used: over the adapter it reports the battery as "disconnected".

// The Xbox controller source. A background thread follows controllers being switched on/off
// (Windows reports those right away) and checks their levels every 30 s, as controllers don't
// announce changes. Scan() returns what that thread last read. onEvent runs on that thread.
std::shared_ptr<BatterySource> MakeXboxSource(EventFn onEvent, LogFn log = nullptr);

// Diagnostics: logs everything Windows reports about connected game controllers and their
// batteries, through both XInput and Windows.Gaming.Input. Blocking (waits a moment for
// Windows.Gaming.Input to list the controllers).
void ProbeControllers(const LogFn& log);
