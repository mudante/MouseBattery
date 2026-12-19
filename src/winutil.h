#pragma once
#include <windows.h>

#include <cstdint>
#include <memory>
#include <string>
#include <utility>

// Small Windows helpers shared by the app and its diagnostics.

// Full path of the running exe, and its folder (ending in a backslash).
std::wstring ExePath();
std::wstring ExeDir();

// The current time as a FILETIME value (100 ns units since 1601, UTC).
uint64_t NowFileTime();

// "14:05:09 ", local time, for log lines.
std::wstring ClockPrefix();

// Replaces the file with `data`. Returns false on failure.
bool WriteFileBytes(const std::wstring& path, const std::string& data);
// Replaces the file with `text` as UTF-8.
bool WriteUtf8File(const std::wstring& path, const std::wstring& text);

// Mouse, joystick and gamepad raw input, sent as WM_INPUT to `target` also while another app
// has the focus. nullptr stops it.
bool RegisterInputSink(HWND target);

// Hands `value` from a worker thread to the window's thread: posts `msg` with a heap copy as
// lParam, which the window takes back with TakePosted<T>(lParam). If the window is gone, the copy
// is freed and false returned.
template <class T>
bool PostOwned(HWND hwnd, UINT msg, T value)
{
    auto* p = new T(std::move(value));
    if (PostMessageW(hwnd, msg, 0, reinterpret_cast<LPARAM>(p))) return true;
    delete p;
    return false;
}

template <class T>
std::unique_ptr<T> TakePosted(LPARAM lp)
{
    return std::unique_ptr<T>(reinterpret_cast<T*>(lp));
}
