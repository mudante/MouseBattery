// "Start with Windows" through a Task Scheduler sign-in task, with the registry Run entry as fallback.

#include <windows.h>
#define SECURITY_WIN32
#include <security.h>
#include <taskschd.h>
#include <wrl/client.h>

#include <string>

#include "autostart.h"
#include "update.h" // ExePath

#pragma comment(lib, "taskschd.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "secur32.lib")

using Microsoft::WRL::ComPtr;

namespace
{
constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValue[] = L"MouseBattery";

// ---------- Run entry ----------

bool RunPointsHere()
{
    wchar_t value[MAX_PATH * 2];
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, RRF_RT_REG_SZ, nullptr, value, &size) != ERROR_SUCCESS)
        return false;
    std::wstring quoted = L"\"" + ExePath() + L"\"";
    return _wcsicmp(value, quoted.c_str()) == 0 || _wcsicmp(value, ExePath().c_str()) == 0;
}

bool SetRun()
{
    std::wstring cmd = L"\"" + ExePath() + L"\"";
    return RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, REG_SZ, cmd.c_str(),
                           static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

void RemoveRunIfHere()
{
    if (RunPointsHere()) RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValue);
}

// The entry is always named "MouseBattery", so it's ours even if it points to a copy elsewhere
// (e.g. an older version in another folder). Removed when the task takes over, so that copy
// doesn't also start at sign-in.
void RemoveRunAnywhere()
{
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValue);
}

// ---------- Task Scheduler ----------

struct Com
{
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ~Com() { if (SUCCEEDED(hr)) CoUninitialize(); }
};

struct Bstr
{
    BSTR s;
    explicit Bstr(const std::wstring& v) : s(SysAllocString(v.c_str())) {}
    ~Bstr() { SysFreeString(s); }
    operator BSTR() const { return s; }
};

std::wstring UserName() // DOMAIN\user, as Task Scheduler expects
{
    wchar_t name[512];
    ULONG size = static_cast<ULONG>(std::size(name));
    if (GetUserNameExW(NameSamCompatible, name, &size)) return name;
    DWORD n = static_cast<DWORD>(std::size(name));
    return GetUserNameW(name, &n) ? name : L"";
}

// One task per Windows user ("MouseBattery (name)"), since task names are shared by all users of the PC.
std::wstring TaskName()
{
    std::wstring user = UserName();
    size_t slash = user.find_last_of(L'\\');
    if (slash != std::wstring::npos) user = user.substr(slash + 1);
    return L"MouseBattery (" + user + L")";
}

std::wstring XmlEscape(const std::wstring& s)
{
    std::wstring out;
    for (wchar_t c : s)
    {
        switch (c)
        {
        case L'&': out += L"&amp;"; break;
        case L'<': out += L"&lt;"; break;
        case L'>': out += L"&gt;"; break;
        default: out += c;
        }
    }
    return out;
}

ComPtr<ITaskFolder> RootFolder()
{
    ComPtr<ITaskService> service;
    if (FAILED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&service))))
        return nullptr;
    VARIANT empty;
    VariantInit(&empty);
    if (FAILED(service->Connect(empty, empty, empty, empty))) return nullptr;
    ComPtr<ITaskFolder> folder;
    if (FAILED(service->GetFolder(Bstr(L"\\"), &folder))) return nullptr;
    return folder;
}

bool TaskPointsHere()
{
    Com com;
    auto folder = RootFolder();
    if (!folder) return false;
    ComPtr<IRegisteredTask> task;
    ComPtr<ITaskDefinition> def;
    ComPtr<IActionCollection> actions;
    ComPtr<IAction> action;
    ComPtr<IExecAction> exec;
    VARIANT_BOOL enabled = VARIANT_FALSE;
    if (FAILED(folder->GetTask(Bstr(TaskName()), &task)) || FAILED(task->get_Enabled(&enabled)) ||
        enabled == VARIANT_FALSE || FAILED(task->get_Definition(&def)) || FAILED(def->get_Actions(&actions)) ||
        FAILED(actions->get_Item(1, &action)) || FAILED(action.As(&exec)))
        return false;
    BSTR path = nullptr;
    if (FAILED(exec->get_Path(&path)) || !path) return false;
    std::wstring p = path;
    SysFreeString(path);
    if (p.size() >= 2 && p.front() == L'"' && p.back() == L'"') p = p.substr(1, p.size() - 2);
    return _wcsicmp(p.c_str(), ExePath().c_str()) == 0;
}

bool CreateTask()
{
    Com com;
    auto folder = RootFolder();
    const std::wstring user = UserName();
    if (!folder || user.empty()) return false;

    // No delay, normal priority (the default, 7, is below normal), never stopped after 3 days
    // (the default time limit), and it starts on battery power too (the default doesn't).
    const std::wstring xml =
        L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>"
        L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">"
        L"<RegistrationInfo><Description>Starts MouseBattery when you sign in. Turn it off with "
        L"Start with Windows in the app's menu.</Description></RegistrationInfo>"
        L"<Triggers><LogonTrigger><Enabled>true</Enabled><UserId>" + XmlEscape(user) + L"</UserId></LogonTrigger></Triggers>"
        L"<Principals><Principal id=\"Author\"><UserId>" + XmlEscape(user) + L"</UserId>"
        L"<LogonType>InteractiveToken</LogonType><RunLevel>LeastPrivilege</RunLevel></Principal></Principals>"
        L"<Settings>"
        L"<MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>"
        L"<DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>"
        L"<StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>"
        L"<AllowHardTerminate>true</AllowHardTerminate>"
        L"<StartWhenAvailable>false</StartWhenAvailable>"
        L"<IdleSettings><StopOnIdleEnd>false</StopOnIdleEnd><RestartOnIdle>false</RestartOnIdle></IdleSettings>"
        L"<AllowStartOnDemand>true</AllowStartOnDemand>"
        L"<Enabled>true</Enabled><Hidden>false</Hidden>"
        L"<ExecutionTimeLimit>PT0S</ExecutionTimeLimit>"
        L"<Priority>4</Priority>"
        L"</Settings>"
        L"<Actions Context=\"Author\"><Exec><Command>" + XmlEscape(ExePath()) + L"</Command></Exec></Actions>"
        L"</Task>";

    VARIANT empty;
    VariantInit(&empty);
    ComPtr<IRegisteredTask> registered;
    return SUCCEEDED(folder->RegisterTask(Bstr(TaskName()), Bstr(xml), TASK_CREATE_OR_UPDATE, empty, empty,
                                          TASK_LOGON_INTERACTIVE_TOKEN, empty, &registered));
}

void RemoveTaskIfHere()
{
    if (!TaskPointsHere()) return;
    Com com;
    if (auto folder = RootFolder()) folder->DeleteTask(Bstr(TaskName()), 0);
}
} // namespace

namespace autostart
{
bool IsEnabled()
{
    return TaskPointsHere() || RunPointsHere();
}

bool SetEnabled(bool on)
{
    if (!on)
    {
        RemoveTaskIfHere();
        RemoveRunIfHere();
        return true;
    }
    if (CreateTask())
    {
        RemoveRunAnywhere(); // the task replaces it, wherever it pointed
        return true;
    }
    return SetRun();
}

void MigrateToTask()
{
    if (RunPointsHere() && !TaskPointsHere() && CreateTask()) RemoveRunIfHere();
}

const wchar_t* Describe()
{
    bool task = TaskPointsHere(), run = RunPointsHere();
    return task && run ? L"task+run" : task ? L"task" : run ? L"run" : L"off";
}
} // namespace autostart
