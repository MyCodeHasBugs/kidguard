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
    WaitForSingleObject(sei.hProcess, 5000);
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
int kg_install_service(const char *mode)
{
    if (!kg_is_admin()) {
        kg_logf(KG_LOG_ERR, "安装计划任务需要管理员权限");
        return -1;
    }

    char dir[KG_PATH_MAX], target[KG_PATH_MAX], line[2048];
    kg_appdata_dir(dir, sizeof(dir));
    kg_ensure_dir(dir);

    /* 来源目录：--install-from-file 时读 pending-install.txt（孩子双击薄壳写的路径），
       否则用自身所在目录。这样 SYSTEM 任务能拿到孩子端目录里的最新二进制。 */
    char source_dir[KG_PATH_MAX], self[KG_PATH_MAX];
    GetModuleFileNameA(NULL, self, sizeof(self));
    kg_strlcpy(source_dir, dir, sizeof(source_dir));
    if (mode && strstr(mode, "from-file")) {
        char listf[KG_PATH_MAX];
        kg_path_join(listf, sizeof(listf), dir, "pending-install.txt");
        char *txt = kg_read_file(listf, NULL);
        if (txt) {
            char *p = txt;
            while (*p == ' ' || *p == '\r' || *p == '\n') p++;
            char *e = p + strlen(p);
            while (e > p && (e[-1] == '\r' || e[-1] == '\n' || e[-1] == ' ')) e--;
            *e = '\0';
            if (*p) kg_strlcpy(source_dir, p, sizeof(source_dir));
            free(txt);
            DeleteFileA(listf);
        }
        kg_logf(KG_LOG_INFO, "静默安装清单来源: %s", source_dir);
    } else {
        kg_exe_dir(source_dir, sizeof(source_dir));
    }

    kg_path_join(target, sizeof(target), dir, "kg-agent.exe");
    char src_exe[KG_PATH_MAX], src_dll[KG_PATH_MAX], dst_dll[KG_PATH_MAX];
    kg_path_join(src_exe, sizeof(src_exe), source_dir, "kg-agent.exe");
    kg_path_join(src_dll, sizeof(src_dll), source_dir, "hookdll.dll");
    kg_path_join(dst_dll, sizeof(dst_dll), dir, "hookdll.dll");
    if (!kg_streq_ci(src_exe, target)) {
        if (CopyFileA(src_exe, target, FALSE))
            kg_logf(KG_LOG_INFO, "已复制到 %s", target);
        else
            kg_logf(KG_LOG_WARN, "复制到 ProgramData 失败: %lu", GetLastError());
    }
    if (kg_file_exists(src_dll)) CopyFileA(src_dll, dst_dll, FALSE);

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
/*
 * 静默卸载孩子端（非阻塞，立即生效）。
 *
 * 设计：
 *   agent 自己只做「写清理脚本 + 立即退出」，不在这里同步等 schtasks 或删文件 ——
 *   同步等待外部命令一旦超时/被拦截，卸载就会卡死几十秒，用户看到的就是"点了没反应"。
 *
 * 清理脚本（脱离 agent 独立运行，隐藏窗口）依次做：
 *   1) 删除计划任务（主任务 + 兜底任务），失败也不影响后面
 *   2) 再停掉一次其它残留的 kg-agent.exe 实例
 *   3) 删除安装目录（含 kg-agent.exe、配置、日志）
 *   4) 删除脚本自身
 *
 * 注意：脚本里删文件前要等 agent 先退出（ping 延迟），因为 agent 此时刚执行 ExitProcess。
 */
int kg_uninstall_service(void)
{
    char dir[KG_PATH_MAX], tmpdir[KG_PATH_MAX], bat[KG_PATH_MAX], exe[KG_PATH_MAX];
    kg_appdata_dir(dir, sizeof(dir));
    GetTempPathA(KG_PATH_MAX, tmpdir);
    kg_path_join(bat, sizeof(bat), tmpdir, "kg_cleanup.bat");
    kg_path_join(exe, sizeof(exe), dir, "kg-agent.exe");

    /* 生成清理脚本（%TaskName% 用固定名字，不在脚本里留特殊变量） */
    char body[KG_PATH_MAX * 4 + 1024];
    int off = snprintf(body, sizeof(body),
        "@echo off\r\n"
        "schtasks /End /TN \"%s\" >nul 2>&1\r\n"
        "schtasks /Delete /TN \"%s\" /F >nul 2>&1\r\n"
        "schtasks /Delete /TN \"%s-Tick\" /F >nul 2>&1\r\n"
        "ping 127.0.0.1 -n 3 >nul\r\n",
        KG_TASK_NAME, KG_TASK_NAME, KG_TASK_NAME);
    if (off < 0) off = 0;

    off += snprintf(body + off, sizeof(body) - (size_t)off,
        "taskkill /f /im kg-agent.exe >nul 2>&1\r\n"
        "del /f /q \"%s\" >nul 2>&1\r\n"
        "rmdir /s /q \"%s\" >nul 2>&1\r\n"
        "del \"%%~f0\"\r\n",
        exe, dir);

    if (!kg_write_file(bat, body, strlen(body))) {
        kg_logf(KG_LOG_ERR, "写入清理脚本失败: %s", bat);
    }

    /* 脱离本进程、隐藏窗口启动清理脚本（命令解释器路径取系统 ComSpec） */
    char comspec[KG_PATH_MAX], cmdline[KG_PATH_MAX * 2 + 64];
    if (GetEnvironmentVariableA("ComSpec", comspec, sizeof(comspec))) {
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
            kg_logf(KG_LOG_ERR, "启动清理脚本失败 err=%lu", GetLastError());
        } else {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }

    kg_logf(KG_LOG_INFO, "清理脚本已启动，本进程立即退出（静默卸载完成）");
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
