#pragma once
#include <memory>
#include <vector>

#include "source.h"

// Logitech devices that speak HID++ 2.0: on Lightspeed, Unifying or Bolt receivers, or by cable.

// Reads every Logitech device that answers right now (all receiver slots and cables).
// The same device over receiver and cable gets the same id (from its unit ID) and is listed once,
// preferring the cable. Blocking; call from a worker thread.
std::vector<BatteryReading> ScanLogitech(bool receiversOnly = false, const LogFn& log = nullptr);

// The Logitech battery source. Besides scanning, it keeps the receivers open on a background
// thread and reports devices connecting/disconnecting (waking up / going to sleep or off) and
// battery changes the devices announce on their own. Battery events are recognised for devices
// a scan has read at least once. onEvent runs on that background thread.
std::shared_ptr<BatterySource> MakeLogitechSource(EventFn onEvent, LogFn log = nullptr);
