#pragma once
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>

struct BatteryReading
{
    std::wstring name;
    int percent = 0;
    bool charging = false;
    bool full = false;
    bool estimated = false;   // derived from voltage
    int voltageMv = 0;
    int kind = -1;            // HID++ device type: 3 mouse, 4 trackpad, 5 trackball, 0 keyboard, ...; -1 unknown
};

using LogFn = std::function<void(const std::wstring&)>;

// Finds a Logitech HID++ device (receiver or cable) and reads its battery. Prefers a mouse,
// trackball or trackpad; another device (keyboard, headset, ...) is used only if no pointing
// device has ever answered on this PC. Returns nothing if no suitable device answered.
// Blocking; call from a worker thread.
std::optional<BatteryReading> ReadBattery(bool receiversOnly = false, const LogFn& log = nullptr);

struct HidppEvent
{
    enum Kind { Connected, Disconnected, Battery } kind;
    BatteryReading reading; // only for Battery
};

using EventFn = std::function<void(const HidppEvent&)>;

// Background thread that keeps the Logitech HID++ interfaces open and reports:
//  - the mouse connecting/disconnecting (waking up / going to sleep or off) via the receiver,
//  - battery changes the mouse announces on its own.
// Battery events are recognised once ReadBattery() has succeeded at least once.
// The callback runs on the listener thread.
class Listener
{
public:
    explicit Listener(EventFn onEvent, LogFn log = nullptr);
    ~Listener();
    Listener(const Listener&) = delete;
    Listener& operator=(const Listener&) = delete;

    // Call when devices were plugged in or removed: reopens all interfaces.
    void Rescan();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
