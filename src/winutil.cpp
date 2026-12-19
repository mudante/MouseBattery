#include "winutil.h"

#pragma comment(lib, "user32.lib")

std::wstring ExePath()
{
    std::wstring p(MAX_PATH, L'\0');
    for (;;)
    {
        DWORD n = GetModuleFileNameW(nullptr, p.data(), static_cast<DWORD>(p.size()));
        if (n < p.size())
        {
            p.resize(n);
            return p;
        }
        p.resize(p.size() * 2);
    }
}

std::wstring ExeDir()
{
    std::wstring p = ExePath();
    return p.substr(0, p.find_last_of(L'\\') + 1);
}

uint64_t NowFileTime()
{
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

std::wstring ClockPrefix()
{
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t ts[16];
    swprintf_s(ts, L"%02d:%02d:%02d ", t.wHour, t.wMinute, t.wSecond);
    return ts;
}

bool WriteFileBytes(const std::wstring& path, const std::string& data)
{
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = WriteFile(f, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) && written == data.size();
    CloseHandle(f);
    return ok;
}

bool WriteUtf8File(const std::wstring& path, const std::wstring& text)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), s.data(), n, nullptr, nullptr);
    return WriteFileBytes(path, s);
}

bool RegisterInputSink(HWND target)
{
    const DWORD flags = target ? RIDEV_INPUTSINK : RIDEV_REMOVE;
    RAWINPUTDEVICE rid[3] = {
        {0x01, 0x02, flags, target}, // mouse
        {0x01, 0x04, flags, target}, // joystick
        {0x01, 0x05, flags, target}, // gamepad
    };
    return RegisterRawInputDevices(rid, 3, sizeof(RAWINPUTDEVICE)) != FALSE;
}
