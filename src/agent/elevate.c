/*
 * elevate.c  —  提权、持久化、静默卸载
 *
 * 提权策略（重要）：
 *   只在「安装」这一步弹一次 UAC，之后靠 **SYSTEM 权限的计划任务** 常驻。
 *   不使用任何 UAC 绕过漏洞利用 —— 那类方法会被 Defender 直接隔离，
 *   且微软从 Win10 1903 起已陆续封杀，无法覆盖 Win10~11 全部版本。
 */
#include "kg_agent.h"
#include <shellapi.h>
#include <tlhelp32.h>

#define KG_TASK_NAME  "KidGuardAgent"

/* 执行一条命令行，等待返回 */
static int run_cmd(const char *cmd, BOOL elevated)
{
    SHELLEXECUTEINFOW sei;
    memset(&sei, 0, sizeof(sei));
    sei.cbSize = sizeof(sei);
    sei.fMask  = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    wchar_t wcmd[1024];
    MultiByteToWideChar(CP_ACP, 0, cmd, -1, wcmd, 1024);
    sei.lpVerb = elevated ? L"runas" : L"open";
    sei.lpFile = L"cmd.exe";
    sei.lpParameters = wcmd;
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei)) return -1;
    WaitForSingleObject(sei.hProcess, 30000);
    DWORD code = 0;
    GetExitCodeProcess(sei.hProcess, &code);
    CloseHandle(sei.hProcess);
    return (int)code;
}

/* 执行一条命令行，等待返回（不提权） */
int run_quiet(const char *cmd)
{
    return run_cmd(cmd, FALSE);
}

/*
 * 安装为 SYSTEM 权限的开机计划任务。
 *
 * 为什么用计划任务而不是 Windows 服务：
 *   服务需要 LPSERVICE_MAIN 等 SCM 类型，在不同 Windows SDK 版本里受条件编译影响，
 *   跨 SDK/跨版本编译容易翻车。计划任务在 Win10/11 全部版本上行为一致，
 *   配合 watchdog 的双进程互保，崩溃恢复效果与服务的 failure 策略等价。
 *
 * 建两个任务：
 *   KidGuard      —— ONLOGON，开机/登录时启动 launcher
 *   KidGuard-Tick —— 每 10 分钟跑一次，作为「全部进程都没了」的兜底
 *   （单实例互斥体保证重复触发不会起重复进程）
 */
int kg_install_service(void)
{
    if (!kg_is_admin()) {
        kg_logf(KG_LOG_ERR, "安装计划任务需要管理员权限");
        return -1;
    }

    char dir[KG_PATH_MAX], target[KG_PATH_MAX], line[2048];
    kg_appdata_dir(dir, sizeof(dir));
    kg_ensure_dir(dir);

    /* 复制到 ProgramData，路径固定、便于权限收紧 */
    char self[KG_PATH_MAX];
    GetModuleFileNameA(NULL, self, sizeof(self));
    kg_path_join(target, sizeof(target), dir, "kg-agent.exe");
    if (!kg_streq_ci(self, target)) {
        if (CopyFileA(self, target, FALSE))
            kg_logf(KG_LOG_INFO, "已复制到 %s", target);
        else
            kg_logf(KG_LOG_WARN, "复制到 ProgramData 失败: %lu", GetLastError());
    }

    /* 主任务：登录时启动 */
    snprintf(line, sizeof(line),
             "schtasks /Create /TN \"%s\" /TR \"\\\"%s\\\" --service\" "
             "/SC ONLOGON /RU SYSTEM /RL HIGHEST /F",
             KG_TASK_NAME, target);
    if (run_quiet(line) != 0) {
        kg_logf(KG_LOG_ERR, "创建主计划任务失败");
        return -1;
    }
    kg_logf(KG_LOG_INFO, "计划任务 %s 已创建（SYSTEM / 登录自启）", KG_TASK_NAME);

    /* 兜底任务：每 10 分钟检查一次 */
    snprintf(line, sizeof(line),
             "schtasks /Create /TN \"%s-Tick\" /TR \"\\\"%s\\\" --service\" "
             "/SC MINUTE /MO 10 /RU SYSTEM /RL HIGHEST /F",
             KG_TASK_NAME, target);
    run_quiet(line);

    /* 放开目录写权限给 Users：配置/规则文件由运行中的进程维护，
       不放开会导致普通权限下写 rules.json 失败。 */
    snprintf(line, sizeof(line),
             "icacls \"%s\" /grant Users:(OI)(CI)M /T", dir);
    run_quiet(line);

    /* 立即拉起一次 */
    snprintf(line, sizeof(line),
             "schtasks /Run /TN \"%s\"", KG_TASK_NAME);
    run_quiet(line);

    kg_logf(KG_LOG_INFO, "孩子端安装完成（SYSTEM 常驻 + 双进程互保）");
    return 0;
}

/*
 * 静默卸载孩子端。
 *
 * 关键细节：
 *  1. 杀残留 kg-agent.exe 进程时必须跳过「自己」，否则先把自己杀了，
 *     后面的删文件逻辑永远执行不到。
 *  2. 正在运行的 exe 自身无法删除（文件被系统锁定）→ 写一个延迟自删的批处理，
 *     用系统的 ComSpec（命令解释器）以隐藏窗口方式脱离自己执行，随后自己退出。
 */
int kg_uninstall_service(void)
{
    /* 删计划任务（主任务 + 兜底任务） */
    char line[512];
    snprintf(line, sizeof(line), "schtasks /End /TN \"%s\"", KG_TASK_NAME);
    run_quiet(line);
    snprintf(line, sizeof(line), "schtasks /Delete /TN \"%s\" /F", KG_TASK_NAME);
    run_quiet(line);
    snprintf(line, sizeof(line), "schtasks /Delete /TN \"%s-Tick\" /F", KG_TASK_NAME);
    run_quiet(line);
    kg_sleep_ms(400);

    /* 停掉其它残留实例（跳过自己！） */
    DWORD self_pid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe;
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                if (pe.th32ProcessID == self_pid) continue;
                if (_wcsicmp(pe.szExeFile, L"kg-agent.exe") == 0) {
                    HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
                    if (h) { TerminateProcess(h, 0); CloseHandle(h); }
                }
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }

    /* 先删配置/日志/注入库等非锁定文件 */
    char dir[KG_PATH_MAX], f[KG_PATH_MAX];
    kg_appdata_dir(dir, sizeof(dir));
    kg_path_join(f, sizeof(f), dir, "rules.json");     DeleteFileA(f);
    kg_path_join(f, sizeof(f), dir, "agent.log");      DeleteFileA(f);
    kg_path_join(f, sizeof(f), dir, "hookdll.dll");    DeleteFileA(f);

    /* 自删除脚本：等本进程退出后删 exe、清目录，最后删脚本自身 */
    char tmpdir[KG_PATH_MAX], bat[KG_PATH_MAX], exe[KG_PATH_MAX];
    GetTempPathA(KG_PATH_MAX, tmpdir);
    kg_path_join(bat, sizeof(bat), tmpdir, "kg_cleanup.bat");
    kg_path_join(exe, sizeof(exe), dir, "kg-agent.exe");

    char body[KG_PATH_MAX * 3 + 512];
    snprintf(body, sizeof(body),
             "@echo off\r\n"
             "ping 127.0.0.1 -n 3 >nul\r\n"
             "del /f /q \"%s\" >nul 2>&1\r\n"
             "rmdir /s /q \"%s\" >nul 2>&1\r\n"
             "del \"%%~f0\"\r\n",
             exe, dir);
    kg_write_file(bat, body, strlen(body));

    /* 脱离本进程、隐藏窗口执行清理脚本（命令解释器路径取自系统 ComSpec） */
    char comspec[KG_PATH_MAX], cmdline[KG_PATH_MAX * 2 + 64];
    if (!GetEnvironmentVariableA("ComSpec", comspec, sizeof(comspec))) {
        kg_logf(KG_LOG_ERR, "读取 ComSpec 失败，无法执行自删脚本");
    } else {
        snprintf(cmdline, sizeof(cmdline), "\"%s\" /c \"%s\"", comspec, bat);
        STARTUPINFOA si;
        PROCESS_INFORMATION pi;
        memset(&si, 0, sizeof(si));
        memset(&pi, 0, sizeof(pi));
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        if (!CreateProcessA(NULL, cmdline, NULL, NULL, FALSE,
                            CREATE_NO_WINDOW | DETACHED_PROCESS,
                            NULL, NULL, &si, &pi)) {
            kg_logf(KG_LOG_ERR, "启动自删脚本失败 err=%lu", GetLastError());
        } else {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }

    kg_logf(KG_LOG_INFO, "孩子端自删脚本已启动，进程即将退出");
    InterlockedExchange(&g_agent.running, 0);
    ExitProcess(0);
    return 0;
}

/* 提权重启自己（弹一次 UAC），等待用户确认 */
int kg_ensure_elevated(const char *args)
{
    if (kg_is_admin()) return 0;

    char self[KG_PATH_MAX], params[512];
    GetModuleFileNameA(NULL, self, sizeof(self));
    snprintf(params, sizeof(params), "%s", args ? args : "--service");

    SHELLEXECUTEINFOW sei;
    memset(&sei, 0, sizeof(sei));
    sei.cbSize = sizeof(sei);
    sei.fMask  = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    wchar_t wself[KG_PATH_MAX], wparams[512];
    MultiByteToWideChar(CP_ACP, 0, self, -1, wself, KG_PATH_MAX);
    MultiByteToWideChar(CP_ACP, 0, params, -1, wparams, 512);
    sei.lpFile = wself;
    sei.lpParameters = wparams;
    sei.nShow = SW_HIDE;

    if (!ShellExecuteExW(&sei)) {
        kg_logf(KG_LOG_ERR, "提权失败（用户可能取消了 UAC）");
        return -1;
    }
    return 1;   /* 已拉起高权限实例，调用方应退出 */
}

int kg_self_uninstall_silent(void)
{
    /* 卸载动作需要 SYSTEM；在服务进程里直接调用 run_cmd 即可 */
    kg_uninstall_service();
    InterlockedExchange(&g_agent.running, 0);
    return 0;
}
