#pragma once

// "Start with Windows". Prefers a Task Scheduler sign-in task, which Windows starts right at
// sign-in; the registry Run entry it used before is started ~10 s later, after other apps.
// Falls back to the Run entry if the task can't be created.
namespace autostart
{
// True if a sign-in task or Run entry launches *this* exe.
bool IsEnabled();

// Turns it on (task, else Run entry) or off. Turning it on replaces the app's Run entry wherever
// it points; turning it off only removes entries that point to this exe.
// Returns false if it couldn't be turned on at all.
bool SetEnabled(bool on);

// At startup: if this exe is still started through the Run entry, switch it to the task.
void MigrateToTask();

// For --autostart status: "task", "run", "task+run" or "off".
const wchar_t* Describe();
} // namespace autostart
