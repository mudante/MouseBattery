#pragma once
#include <functional>
#include <string>
#include <vector>

#include "battery.h"

using LogFn = std::function<void(const std::wstring&)>;

// Something a source reports on its own, between scans.
struct SourceEvent
{
    enum Kind
    {
        Connected,    // a device woke up or was switched on: scan soon
        Disconnected, // device `id` went asleep or off
        Battery,      // device `reading.id` reported a new level
    } kind;
    std::wstring id;        // Disconnected: which device (empty if the source doesn't know)
    BatteryReading reading; // Battery only
};

using EventFn = std::function<void(const SourceEvent&)>;

// One family of devices the app can read batteries from (Logitech HID++ today; later e.g. Xbox
// controllers). Each device gets a stable id that starts with the source's prefix, e.g. "logitech:".
class BatterySource
{
public:
    virtual ~BatterySource() = default;

    // Id prefix of this source's devices, e.g. L"logitech:". A scan replaces what is known
    // about devices with this prefix: those it doesn't return are treated as asleep/off.
    virtual const wchar_t* Prefix() const = 0;

    // Reads every device that answers right now. Blocking; called on a worker thread.
    virtual std::vector<BatteryReading> Scan(const LogFn& log) = 0;

    // USB devices or power state changed: reopen live connections (if the source keeps any).
    virtual void Rescan() {}

    // Which of this source's devices sends input through the USB device with this vendor and
    // product id (seen via raw input), or empty if none or it can't tell (e.g. two devices on
    // one receiver). Only devices a scan has read are known. Any thread.
    virtual std::wstring IdForInput(unsigned short /*vid*/, unsigned short /*pid*/) const { return {}; }
};
