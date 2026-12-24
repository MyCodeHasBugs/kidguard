/*
 * injector.c  —  DLL 注入器（可选增强模块）
 *
 * 把 hookdll.dll 注入指定进程，用来：
 *   - 在锁定状态下拦截窗口恢复（ShowWindow / SetForegroundWindow）
 *   - 让新弹出的窗口立即被最小化
 *
 * 默认关闭（rules.inject_enabled = 0）。默认的锁定走 UI/窗口 API 路径，
 * 不需要注入 —— 注入主要解决"孩子把窗口从最小化状态拉回来"的情况。
 */
#include "kg_agent.h"
#include <tlhelp32.h>

/* 查找目标进程 PID：数字按 PID 处理，否则按进程名匹配 */
static DWORD find_pid(const char *target)
{
    char *end = NULL;
    long v = strtol(target, &end, 10);
    if (end && *end == '\0' && v > 0) return (DWORD)v;

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    DWORD found = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            char nm[520];
            WideCharToMultiByte(CP_UTF8, 0, pe.szExeFile, -1, nm, (int)sizeof(nm), NULL, NULL);
            if (kg_streq_ci(nm, target)) { found = pe.th32ProcessID; break; }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

/* 找到 hookdll.dll 的完整路径：与本 exe 同目录 */
static BOOL hook_dll_path(char *out, size_t outsz)
{
    char dir[KG_PATH_MAX];
    kg_exe_dir(dir, sizeof(dir));
    kg_path_join(out, outsz, dir, "hookdll.dll");
    return kg_file_exists(out);
}

/*
 * 把 dll 注入 pid 进程。
 * 经典手法：VirtualAllocEx 写路径 → CreateRemoteThread 调 LoadLibraryA。
 */
static int inject_pid(DWORD pid, const char *dll)
{
    HANDLE hp = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION |
                            PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
                            FALSE, pid);
    if (!hp) {
        kg_logf(KG_LOG_ERR, "OpenProcess(%lu) 失败 err=%lu", pid, GetLastError());
        return -1;
    }

    size_t len = strlen(dll) + 1;
    LPVOID remote = VirtualAllocEx(hp, NULL, len, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote) {
        kg_logf(KG_LOG_ERR, "VirtualAllocEx 失败 err=%lu", GetLastError());
        CloseHandle(hp);
        return -1;
    }

    SIZE_T written = 0;
    if (!WriteProcessMemory(hp, remote, dll, len, &written) || written != len) {
        kg_logf(KG_LOG_ERR, "WriteProcessMemory 失败 err=%lu", GetLastError());
        VirtualFreeEx(hp, remote, 0, MEM_RELEASE);
        CloseHandle(hp);
        return -1;
    }

    HMODULE kr = GetModuleHandleA("kernel32.dll");
    FARPROC loadLib = GetProcAddress(kr, "LoadLibraryA");
    if (!loadLib) {
        VirtualFreeEx(hp, remote, 0, MEM_RELEASE);
        CloseHandle(hp);
        return -1;
    }

    HANDLE th = CreateRemoteThread(hp, NULL, 0, loadLib, remote, 0, NULL);
    if (!th) {
        kg_logf(KG_LOG_ERR, "CreateRemoteThread 失败 err=%lu", GetLastError());
        VirtualFreeEx(hp, remote, 0, MEM_RELEASE);
        CloseHandle(hp);
        return -1;
    }

    WaitForSingleObject(th, 5000);
    DWORD code = 0;
    GetExitCodeThread(th, &code);
    CloseHandle(th);
    VirtualFreeEx(hp, remote, 0, MEM_RELEASE);
    CloseHandle(hp);

    if (code == 0) {
        kg_logf(KG_LOG_ERR, "注入后 LoadLibrary 返回 0，目标位数可能不匹配");
        return -1;
    }
    kg_logf(KG_LOG_INFO, "注入成功 pid=%lu dll=%s", pid, dll);
    return 0;
}

int kg_inject_target(const char *target)
{
    if (!target || !*target) return -1;
    char dll[KG_PATH_MAX];
    if (!hook_dll_path(dll, sizeof(dll))) {
        kg_logf(KG_LOG_ERR, "找不到 hookdll.dll（应与 kg-agent.exe 同目录）");
        return -1;
    }
    DWORD pid = find_pid(target);
    if (!pid) {
        kg_logf(KG_LOG_ERR, "找不到目标进程: %s", target);
        return -1;
    }
    return inject_pid(pid, dll);
}

/* 批量注入到所有"可见的顶层窗口所属进程" */
int kg_inject_all_windows(void)
{
    char dll[KG_PATH_MAX];
    if (!hook_dll_path(dll, sizeof(dll))) return -1;

    int n = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            DWORD pid = pe.th32ProcessID;
            if (pid == 0 || pid == GetCurrentProcessId()) continue;
            if (inject_pid(pid, dll) == 0) n++;
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    kg_logf(KG_LOG_INFO, "批量注入完成，成功 %d 个进程", n);
    return n;
}
