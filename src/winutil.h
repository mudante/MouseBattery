#pragma once
#include <windows.h>

#include <cstdint>
#include <memory>
#include <string>
#include <utility>

// Small Windows helpers shared by the app and its diagnostics.

// A kernel handle (file, event, mutex, ...) that is closed when this goes away. Empty for nullptr
// and for INVALID_HANDLE_VALUE (what CreateFile returns on failure), so `if (!h)` checks both.
class UniqueHandle
{
public:
    UniqueHandle() = default;
    explicit UniqueHandle(HANDLE h) { reset(h); }
    ~UniqueHandle() { reset(); }
    UniqueHandle(UniqueHandle&& o) noexcept : h_(std::exchange(o.h_, nullptr)) {}
    UniqueHandle& operator=(UniqueHandle&& o) noexcept
    {
        if (this != &o) reset(std::exchange(o.h_, nullptr));
        return *this;
    }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;

    HANDLE get() const { return h_; }
    explicit operator bool() const { return h_ != nullptr; }
    void reset(HANDLE h = nullptr)
    {
        if (h_) CloseHandle(h_);
        h_ = h == INVALID_HANDLE_VALUE ? nullptr : h;
    }

private:
    HANDLE h_ = nullptr;
};

// An unnamed event, initially not set.
inline UniqueHandle MakeEvent(bool manualReset)
{
    return UniqueHandle(CreateEventW(nullptr, manualReset ? TRUE : FALSE, FALSE, nullptr));
}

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
