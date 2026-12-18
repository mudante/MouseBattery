#pragma once
#include <cstdint>

#include "source.h"

// Which mouse or controller was used last, so "Automatic" in the Devices menu can follow it.

// Decides when input from another device means it's now the one in use. A bump of the mouse or
// a controller being put down sends a few events; real use sends dozens a second (seen: 50-125).
// So a device takes over only after kEvents within kWindowMs. Pure logic, unit tested.
class ActivityFilter
{
public:
    static constexpr int kEvents = 10;
    static constexpr uint64_t kWindowMs = 1000;

    // device: any non-zero handle identifying the input device. Returns true when this input
    // makes `device` the one in use (once per change).
    bool OnInput(uintptr_t device, uint64_t nowMs)
    {
        if (device == 0 || device == active_) return false;
        if (device != candidate_ || nowMs - start_ > kWindowMs)
        {
            candidate_ = device;
            start_ = nowMs;
            count_ = 0;
        }
        if (++count_ < kEvents) return false;
        active_ = device;
        candidate_ = 0;
        return true;
    }

    uintptr_t Active() const { return active_; }

    // The active device couldn't be matched to a known device (yet): let its next burst try again.
    void Forget() { active_ = 0; }

private:
    uintptr_t active_ = 0;
    uintptr_t candidate_ = 0;
    uint64_t start_ = 0;
    int count_ = 0;
};

// Diagnostics: for `seconds`, logs which mice and game controllers send input while this app is
// in the background, through raw input (mice and HID game controllers), XInput and
// Windows.Gaming.Input. Logs only *which* device and how often, never keys or positions.
// Blocking (runs its own hidden window and message loop).
void ProbeInput(int seconds, const LogFn& log);
