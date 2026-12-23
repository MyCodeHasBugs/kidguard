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

static void quote_cmd(char *out, size_t outsz)
{
    char exe[KG_PATH_MAX];
    GetModuleFileNameA(NULL, exe, sizeof(exe));
    snprintf(out, outsz, "\"%s\" --service", exe);
}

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

/* 创建 SYSTEM 权限的开机计划任务 */
int kg_install_service(void)
{
    if (!kg_is_admin()) {
        kg_logf(KG_LOG_ERR, "安装计划任务需要管理员权限");
        return -1;
    }

    char dir[KG_PATH_MAX], task_cmd[KG_PATH_MAX + 64], line[2048];
    kg_appdata_dir(dir, sizeof(dir));
    kg_ensure_dir(dir);

    /* 把可执行文件复制到 ProgramData，保证路径固定、便于权限收紧 */
    char self[KG_PATH_MAX], target[KG_PATH_MAX];
    GetModuleFileNameA(NULL, self, sizeof(self));
    kg_path_join(target, sizeof(target), dir, "kg-agent.exe");
    if (kg_streq_ci(self, target) == 0) {
        if (CopyFileA(self, target, FALSE)) {
            kg_logf(KG_LOG_INFO, "已复制到 %s", target);
        } else {
            kg_logf(KG_LOG_WARN, "复制到 ProgramData 失败: %lu", GetLastError());
        }
    }

    quote_cmd(task_cmd, sizeof(task_cmd));
    snprintf(line, sizeof(line),
             "schtasks /Create /TN \"%s\" /TR \"%s\" /SC ONLOGON /RU SYSTEM "
             "/RL HIGHEST /F /DELAY 0000:10",
             KG_TASK_NAME, task_cmd);
    int rc = run_cmd(line, TRUE);
    if (rc != 0) {
        kg_logf(KG_LOG_ERR, "创建计划任务失败 rc=%d", rc);
        return -1;
    }
    kg_logf(KG_LOG_INFO, "计划任务 %s 已创建（SYSTEM，开机自启）", KG_TASK_NAME);
    return 0;
}

int kg_uninstall_service(void)
{
    char line[512];
    snprintf(line, sizeof(line), "schtasks /Delete /TN \"%s\" /F", KG_TASK_NAME);
    run_cmd(line, TRUE);

    /* 停掉正在跑的实例 */
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32 pe;
        pe.dwSize = sizeof(pe);
        if (Process32First(snap, &pe)) {
            do {
                if (kg_streq_ci(pe.szExeFile, "kg-agent.exe"))
                    TerminateProcess(OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID), 0);
            } while (Process32Next(snap, &pe));
        }
        CloseHandle(snap);
    }

    /* 清文件 */
    char dir[KG_PATH_MAX], f[KG_PATH_MAX];
    kg_appdata_dir(dir, sizeof(dir));
    kg_path_join(f, sizeof(f), dir, "kg-agent.exe");   DeleteFileA(f);
    kg_path_join(f, sizeof(f), dir, "rules.json");     DeleteFileA(f);
    kg_path_join(f, sizeof(f), dir, "agent.log");      DeleteFileA(f);
    kg_path_join(f, sizeof(f), dir, "hookdll.dll");    DeleteFileA(f);
    RemoveDirectoryA(dir);

    kg_logf(KG_LOG_INFO, "孩子端已静默卸载");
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
