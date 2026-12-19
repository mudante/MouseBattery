# MouseBattery

[![Build](https://github.com/mudante/MouseBattery/actions/workflows/build.yml/badge.svg)](https://github.com/mudante/MouseBattery/actions/workflows/build.yml)

A tiny Windows tray app that shows the battery level of your Logitech wireless mouse — no G Hub required.

The tray icon is a small battery whose fill drops as the charge goes down. Hover over it to see the exact percentage and roughly how many hours of use are left.

Prefer digits? Switch **Icon style** to **Number** in the right-click menu for a coloured square showing the percentage. Both styles adapt to a dark or light taskbar:

| | 100 % | 80 % | 55 % | 30 % | 15 % | 3 % | Charging | Charging, low | Full, on cable | Not found |
|---|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|
| **Battery**, dark taskbar | <img src="docs/icons/battery-dark-100.png" width="40"> | <img src="docs/icons/battery-dark-80.png" width="40"> | <img src="docs/icons/battery-dark-55.png" width="40"> | <img src="docs/icons/battery-dark-30.png" width="40"> | <img src="docs/icons/battery-dark-15.png" width="40"> | <img src="docs/icons/battery-dark-3.png" width="40"> | <img src="docs/icons/battery-dark-charging.png" width="40"> | <img src="docs/icons/battery-dark-charging-low.png" width="40"> | <img src="docs/icons/battery-dark-full.png" width="40"> | <img src="docs/icons/battery-dark-notfound.png" width="40"> |
| **Battery**, light taskbar | <img src="docs/icons/battery-light-100.png" width="40"> | <img src="docs/icons/battery-light-80.png" width="40"> | <img src="docs/icons/battery-light-55.png" width="40"> | <img src="docs/icons/battery-light-30.png" width="40"> | <img src="docs/icons/battery-light-15.png" width="40"> | <img src="docs/icons/battery-light-3.png" width="40"> | <img src="docs/icons/battery-light-charging.png" width="40"> | <img src="docs/icons/battery-light-charging-low.png" width="40"> | <img src="docs/icons/battery-light-full.png" width="40"> | <img src="docs/icons/battery-light-notfound.png" width="40"> |
| **Number**, dark taskbar | <img src="docs/icons/number-dark-100.png" width="40"> | <img src="docs/icons/number-dark-80.png" width="40"> | <img src="docs/icons/number-dark-55.png" width="40"> | <img src="docs/icons/number-dark-30.png" width="40"> | <img src="docs/icons/number-dark-15.png" width="40"> | <img src="docs/icons/number-dark-3.png" width="40"> | <img src="docs/icons/number-dark-charging.png" width="40"> | <img src="docs/icons/number-dark-charging-low.png" width="40"> | <img src="docs/icons/number-dark-full.png" width="40"> | <img src="docs/icons/number-dark-notfound.png" width="40"> |
| **Number**, light taskbar | <img src="docs/icons/number-light-100.png" width="40"> | <img src="docs/icons/number-light-80.png" width="40"> | <img src="docs/icons/number-light-55.png" width="40"> | <img src="docs/icons/number-light-30.png" width="40"> | <img src="docs/icons/number-light-15.png" width="40"> | <img src="docs/icons/number-light-3.png" width="40"> | <img src="docs/icons/number-light-charging.png" width="40"> | <img src="docs/icons/number-light-charging-low.png" width="40"> | <img src="docs/icons/number-light-full.png" width="40"> | <img src="docs/icons/number-light-notfound.png" width="40"> |

- **Green:** above 35 %. **Orange:** 16 – 35 %. **Red:** 15 % or less.
- **Blue:** charging (the battery style adds a lightning bolt). Blue without a bolt means fully charged on the cable.
- **F** in the number style means 100 %: green on battery, blue when fully charged on the cable.
- **Grey:** the mouse is asleep, switched off, or not found.

The pictures are rendered by the app itself (`MouseBattery.exe --preview`), enlarged from the 16 × 16 pixel tray icon.

## Features

- **Several devices:** the **Devices** menu lists every device found, with its level, also ones that are asleep right now. **Automatic** (the default) shows the mouse or controller you're using: pick up the controller and the tray switches to it, go back to the mouse and it switches back. Keyboards and headsets never take over, since they're used alongside the mouse. A bump of the mouse or a controller being put down doesn't count; it takes a second of real use. Pick a device instead to always show that one, even while it's asleep (grey). The app only notices *which* device sends input, never what you press or where the pointer goes, and only listens while **Automatic** is selected. **Forget devices not connected** clears out old ones.
- **Low-battery warning:** a Windows notification when a device's battery drops to 20 % (change it or turn it off under **Low battery warning** in the menu), and a last one at 5 %. Each fires once per discharge, for every device, not just the one shown. Do Not Disturb holds them back.
- **Time left:** after about 2 hours of use and a 3 % drop, the tooltip estimates how long the battery will last (until then it shows *Estimating time left…*). Only time the mouse is actually awake counts, so leaving it asleep overnight doesn't skew it. It resets when you charge.
- **Instant updates:** the icon changes as soon as the mouse wakes up, goes to sleep, reports a new level, or a receiver or cable is plugged in or out. When the PC wakes from sleep it reconnects and reads the level again within a few seconds.

## Download & use

1. Download `MouseBattery.exe` (about 390 KB) from the [latest release](../../releases/latest). It's a single file with no dependencies — nothing to install, no .NET or runtime needed.
2. Put it in a folder you'll keep (e.g. `C:\Tools`) and double-click it.
3. Windows SmartScreen may say *"Windows protected your PC"* because the app isn't code-signed. Click **More info → Run anyway** (only needed once).
4. The icon appears in the system tray (under the `^` arrow). Drag it next to the clock to keep it visible, or turn it on under **Settings → Personalization → Taskbar → Other system tray icons**.

Right-click the icon for **Devices**, **Refresh now**, **Low battery warning**, **Icon style**, **Start with Windows**, **Check for updates…** and **Quit**. Left-click refreshes too. As a fallback to the instant updates it also checks every 5 minutes.

Settings are stored per user under `HKCU\Software\MouseBattery`.

**Start with Windows** creates a Task Scheduler task (*MouseBattery (your user name)*) that starts the app as soon as you sign in. Apps in Windows' normal startup list are started about 10 seconds later, one after another. If the task can't be created, it falls back to that startup list. Untick it to remove the task again.

**Updates:** the app never checks on its own. **Check for updates…** asks GitHub for the latest release and, if there's a newer one, offers to install it: it downloads the new `MouseBattery.exe` into the same folder, checks it (a Windows program of the expected version, with the SHA-256 checksum GitHub reports), swaps it in place of the old file and restarts. The file keeps its name and folder, so Start with Windows and the tray pin keep working. If anything goes wrong, the old version stays and it offers the download page instead.

**Removing it:** untick **Start with Windows** first (that also removes its startup task), then **Quit** and delete `MouseBattery.exe`. Its settings can be removed by deleting `HKCU\Software\MouseBattery` in the Registry Editor. If you delete the exe while Start with Windows is still on, the startup task stays behind; delete *MouseBattery (your user name)* in Task Scheduler.

## Compatibility

Works with Logitech mice that speak HID++ 2.0, connected through a **Lightspeed**, **Unifying** or **Bolt** receiver, or by cable. Tested with a PRO X Superlight on a Lightspeed receiver. Mice that only report a rough level (full / good / low / critical) or a voltage show an approximate percentage, marked with **~** in the tooltip.

**Xbox controllers** show up in the **Devices** menu too (tested with a Series X|S controller on the Xbox Wireless Adapter for Windows). On AA batteries they only report a few steps, such as full and low, so the level is marked **~** and there's no time-left estimate for them. **Automatic** switches to the controller while you're using it. Low-battery warnings come for it either way.

Other mouse brands aren't supported yet (the icon stays grey). If you have several Logitech devices with batteries (say a keyboard on the same Unifying or Bolt receiver), **Automatic** shows the **mouse** (or trackball/trackpad). Other devices are only shown automatically if no mouse has ever answered on this PC, so an asleep mouse shows as grey rather than as the keyboard's battery. With two mice, it follows the one you use. Two mice on the same Unifying or Bolt receiver can't be told apart by their input, so there it sticks with the one it's showing while that one stays awake. A mouse that's on the receiver and on the cable at different times is recognised as one device.

## How it works

It talks to the mouse directly over Logitech's HID++ protocol, using only Windows' built-in HID APIs, and reads one of the battery features (`0x1004` unified battery, `0x1000` battery status, or `0x1001` battery voltage). G Hub doesn't need to be installed or running. It uses about 2 MB of RAM.

Written in plain C++ against the Win32 API, no third-party libraries. (Version 1 was C#/.NET; it's in the git history and the [v1.0.0 release](../../releases/tag/v1.0.0).)

## Build from source

Requires Visual Studio Build Tools with the **Desktop development with C++** workload:

```powershell
winget install Microsoft.VisualStudio.BuildTools --override "--quiet --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
```

Then:

```powershell
.\build.cmd
```

Output: `build\MouseBattery.exe` (temporary files go to `build\obj\`). It also builds and runs the unit tests (`build\tests.exe`); a failing test fails the build.

Project layout:

| Path | What's in it |
|---|---|
| `src/main.cpp` | Tray icon, menu, notifications, startup |
| `src/text.*` | What the tooltip, menu and notifications say |
| `src/diagnostics.*` | The `--probe`, `--listen`, `--preview` ... command-line checks |
| `src/probes.*` | What Windows reports about controllers and input (`--probe-controllers`, `--probe-input`) |
| `src/activity.h` | Which mouse or controller is in use (for **Automatic**) |
| `src/devices.*` | All known devices and which one the tray shows |
| `src/source.h`, `src/battery.h` | What every battery source (brand) provides |
| `src/hidpp.*` | Logitech source: HID++ battery reads and live events |
| `src/xbox.*` | Xbox controller source (Windows.Gaming.Input) |
| `src/decode.*` | Decoding battery data (Logitech, Xbox) |
| `src/icons.*` | Drawing the tray icons |
| `src/drain.*` | "Time left" estimate |
| `src/release.*` | Reading GitHub's release answer, comparing versions |
| `src/settings.*` | Settings in the registry |
| `src/update.*` | Check for updates and self-update |
| `src/autostart.*` | Start with Windows (sign-in task) |
| `src/winutil.*` | Small Windows helpers |
| `src/resource.h` | The version number (change it only here) |
| `res/` | App icon, manifest and version info (`app.rc`) |
| `tests/` | Unit tests (decoding, device selection, texts, time left, update check) |
| `docs/icons/` | Pictures of every icon state for this README |
| `build.cmd` | Builds the exe |
| `.github/workflows/build.yml` | Automatic builds on GitHub |

Every push and pull request is also built on GitHub Actions ([`build.yml`](.github/workflows/build.yml)); the exe is kept as a build artifact. Publishing a release builds the exe from its tag and attaches it automatically.

Diagnostics: `MouseBattery.exe --probe` writes `probe.log` next to the exe describing which devices it found, what they reported and which one the tray would show (add `--receiver` to ignore cable connections). `MouseBattery.exe --probe-controllers` writes what Windows reports about game controllers and their batteries to `controllers.log`. `MouseBattery.exe --probe-input 30` logs for 30 seconds which mice and controllers send input (only which device and how often) to `input.log`. `MouseBattery.exe --listen 60` logs connect/disconnect and battery events for 60 seconds to `listen.log`. `MouseBattery.exe --preview` renders every icon state, enlarged, to `preview.bmp` (add a size such as `--preview 24` to render another display scaling). `MouseBattery.exe --check-update` writes the update check's result to `update.log`. `MouseBattery.exe --autostart on|off|status` changes or shows Start with Windows and writes the result to `autostart.log`.

## License

[MIT](LICENSE)
