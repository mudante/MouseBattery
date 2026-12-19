#pragma once
#include <optional>

// Command-line diagnostics, each writing a .log (or .bmp) file next to the exe:
//   --probe [--receiver]      Logitech scan and what the tray would show       probe.log
//   --listen [seconds]        events from all battery sources                   listen.log
//   --probe-controllers       what Windows reports about game controllers       controllers.log
//   --probe-input [seconds]   which mice/controllers send input (not what)      input.log
//   --check-update            what the update check finds                       update.log
//   --preview [size]          every icon state, enlarged                        preview.bmp
//   --autostart on|off|status Start with Windows                                autostart.log
//
// If the command line asks for one, runs it and returns the exit code; the tray app doesn't
// start then. Returns nothing for a normal start.
std::optional<int> RunDiagnostics(int argc, wchar_t** argv);
