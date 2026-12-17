# MouseBattery

A tiny Windows tray app that shows the battery level of your Logitech wireless mouse — no G Hub required.

The tray icon is a small battery whose fill drops as the charge goes down. Hover over it to see the exact percentage.

| Icon | Meaning |
|---|---|
| Green fill | above 35 % |
| Orange fill | 16 – 35 % |
| Red fill | 15 % or less |
| Blue fill | charging |
| Empty grey outline | mouse asleep, off, or not found |

## Download & use

1. Download `MouseBattery.exe` from the [latest release](../../releases/latest). It's a single file with everything included — nothing to install.
2. Put it in a folder you'll keep (e.g. `C:\Tools`) and double-click it.
3. Windows SmartScreen may say *"Windows protected your PC"* because the app isn't code-signed. Click **More info → Run anyway** (only needed once).
4. The icon appears in the system tray (under the `^` arrow). Drag it next to the clock to keep it visible, or turn it on under **Settings → Personalization → Taskbar → Other system tray icons**.

Right-click the icon for **Refresh now**, **Start with Windows**, and **Quit**. Left-click refreshes too. Otherwise it checks every 60 seconds and whenever a receiver or cable is plugged in or out.

## Compatibility

Works with Logitech mice that speak HID++ 2.0, connected through a **Lightspeed**, **Unifying** or **Bolt** receiver, or by cable. Tested with a PRO X Superlight on a Lightspeed receiver.

Other brands aren't supported (the icon stays grey). If you have several Logitech battery devices, it shows the first one that answers.

## How it works

It talks to the mouse directly over Logitech's HID++ protocol (via [HidSharp](https://github.com/IntergatedCircuits/HidSharp)) and reads one of the battery features (`0x1004` unified battery, `0x1000` battery status, or `0x1001` battery voltage). G Hub doesn't need to be installed or running.

## Build from source

Requires the .NET 11 SDK.

```powershell
dotnet build -c Release
```

Standalone single-file exe:

```powershell
dotnet publish -c Release -r win-x64 --self-contained true -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true -p:EnableCompressionInSingleFile=true -o dist
```

Diagnostics: `MouseBattery.exe --probe` writes `probe.log` next to the exe describing which devices it found and what they reported.
