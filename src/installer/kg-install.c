/*
 * kg-install.c  —  孩子端静默安装薄壳（普通权限，双击即装，无 UAC 弹窗）
 *
 * 原理：
 *   家长账号先运行一次 prep-installer.bat（管理员），预置一个 SYSTEM 权限的
 *   计划任务 "KidGuard-Installer"（按需触发，不会自动运行）。
 *   孩子双击本程序时：
 *     1) 把自身所在目录写入 %ProgramData%\KidGuard\pending-install.txt
 *     2) 触发 SYSTEM 安装任务
 *     3) SYSTEM 任务读清单，复制 kg-agent.exe + hookdll.dll 到安装目录，
 *        注册常驻任务并启动，全程零 UAC 弹窗、零可点的"否"按钮。
 *
 * 不请求提权（manifest 里是 asInvoker），不弹任何窗口。
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <shlobj.h>

#define KG_APP_NAME       "KidGuard"
#define KG_TASK_INSTALLER "KidGuard-Installer"

static void log_line(const char *s)
{
    char dir[MAX_PATH], f[MAX_PATH];
    if (SHGetFolderPathA(NULL, CSIDL_COMMON_APPDATA, NULL, 0, dir) != S_OK) return;
    snprintf(f, sizeof(f), "%s\\%s\\install.log", dir, KG_APP_NAME);
    HANDLE h = CreateFileA(f, FILE_APPEND_DATA, FILE_SHARE_READ, NULL,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    char line[1024];
    int n = snprintf(line, sizeof(line), "[%02d:%02d:%02d] %s\r\n",
                     st.wHour, st.wMinute, st.wSecond, s);
    DWORD w = 0;
    WriteFile(h, line, (DWORD)n, &w, NULL);
    CloseHandle(h);
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPSTR lpCmd, int nShow)
{
    (void)hInst; (void)hPrev; (void)lpCmd; (void)nShow;

    char self[MAX_PATH], srcdir[MAX_PATH];
    GetModuleFileNameA(NULL, self, MAX_PATH);
    snprintf(srcdir, sizeof(srcdir), "%s", self);
    char *slash = strrchr(srcdir, '\\');
    if (slash) *slash = '\0';

    /* 检查同目录的 agent 文件 */
    char agent_src[MAX_PATH];
    snprintf(agent_src, sizeof(agent_src), "%s\\kg-agent.exe", srcdir);
    if (GetFileAttributesA(agent_src) == INVALID_FILE_ATTRIBUTES) {
        log_line("同目录缺少 kg-agent.exe，无法安装");
        return 1;
    }

    /* 写清单文件（目录由家长预置时创建并授予 Users 写权限） */
    char pgm[MAX_PATH], dir[MAX_PATH], listf[MAX_PATH];
    if (SHGetFolderPathA(NULL, CSIDL_COMMON_APPDATA, NULL, 0, pgm) != S_OK) return 2;
    snprintf(dir, sizeof(dir), "%s\\%s", pgm, KG_APP_NAME);
    snprintf(listf, sizeof(listf), "%s\\pending-install.txt", dir);

    if (GetFileAttributesA(dir) == INVALID_FILE_ATTRIBUTES) {
        log_line("未检测到家长预置（安装目录不存在），请先运行 prep-installer.bat");
        return 3;
    }

    HANDLE h = CreateFileA(listf, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        log_line("写入安装清单失败（权限不足？）");
        return 4;
    }
    DWORD w = 0;
    WriteFile(h, srcdir, (DWORD)strlen(srcdir), &w, NULL);
    CloseHandle(h);

    /* 触发 SYSTEM 安装任务（不提权、不弹窗） */
    char sysdir[MAX_PATH], sched[MAX_PATH], args[512];
    GetSystemDirectoryA(sysdir, MAX_PATH);
    snprintf(sched, sizeof(sched), "%s\\schtasks.exe", sysdir);
    snprintf(args, sizeof(args), "/Run /TN \"%s\"", KG_TASK_INSTALLER);

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    BOOL ok = CreateProcessA(sched, args, NULL, NULL, FALSE,
                             CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    if (!ok) {
        log_line("触发 SYSTEM 安装任务失败");
        return 5;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    log_line("已触发静默安装任务，来源目录：");
    log_line(srcdir);
    return 0;
}
