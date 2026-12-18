#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "battery.h"

// A device the app has seen, connected right now or not.
struct DeviceInfo
{
    std::wstring id;
    std::wstring name;
    DeviceKind kind = DeviceKind::Unknown;
    std::optional<BatteryReading> reading; // live reading; empty = asleep, off or out of range
    int lastPercent = -1;                  // last known level, also across restarts (-1 = never read)
    bool lastEstimated = false;
    uint64_t lastSeen = 0;                 // time of the last reading (FILETIME units), 0 = never
};

// All devices from all battery sources, and which one the tray shows. Pure logic (no Windows
// calls, the caller passes the time), used only on the UI thread, so it needs no locking.
//
// Selection: "automatic" (the default) shows the mouse or controller in use: whichever was used
// last (OnActivity), as long as it's connected. Keyboards, headsets etc. never take over that way,
// as they're used alongside a mouse. Without recent use (e.g. right after start) it shows a
// mouse/trackball/trackpad if one is connected and sticks with it while it stays connected;
// another kind of device only if no pointing device has ever been seen. Choosing a device in the
// menu shows that one, also while it's asleep (grey).
class DeviceManager
{
public:
    static constexpr size_t kMaxDevices = 10; // oldest disconnected ones are forgotten beyond this

    // known: SaveKnown() text from last time. selected: SelectedSetting() from last time.
    // pointingSeen: a pointing device answered here before (from before devices were remembered).
    void Load(const std::wstring& known, const std::wstring& selected, bool pointingSeen);
    std::wstring SaveKnown() const;
    const std::wstring& SelectedSetting() const { return selected_; } // empty = automatic
    bool PointingSeen() const { return pointingSeen_; }

    // A scan by the source whose ids start with `prefix`: its devices not in `found` are asleep/off.
    void ApplyScan(const std::wstring& prefix, const std::vector<BatteryReading>& found, uint64_t now);
    void OnReading(const BatteryReading& r, uint64_t now); // a device announced a new level
    void OnDisconnected(const std::wstring& id);           // a device went asleep or off
    // Someone is using this device. Only mice/trackballs/trackpads and controllers count.
    // Returns true if that changed what "automatic" shows.
    bool OnActivity(const std::wstring& id);

    bool IsAutomatic() const { return selected_.empty(); }
    void SelectAutomatic();
    void Select(const std::wstring& id); // ignored for unknown ids
    void ForgetDisconnected();           // drops devices that aren't connected (except the shown one)

    // The device the tray shows (connected or not), or null if none is known yet.
    const DeviceInfo* Shown() const;
    // The device "automatic" would show, or null.
    const DeviceInfo* AutomaticPick() const { return Find(autoPick_); }
    const DeviceInfo* Find(const std::wstring& id) const;
    // For the menu: mice/trackballs/trackpads first, then other kinds, each by name.
    std::vector<const DeviceInfo*> ForMenu() const;

private:
    DeviceInfo& Upsert(const BatteryReading& r, uint64_t now);
    void Trim();
    void Pick();
    bool Eligible(const DeviceInfo& d) const;

    std::vector<DeviceInfo> devices_; // in order of discovery
    std::wstring selected_;
    std::wstring autoPick_;
    std::wstring lastUsed_; // from OnActivity; not remembered across restarts
    bool pointingSeen_ = false;
};
