/*
 * main.c  —  孩子端入口
 *
 * 用法：
 *   kg-agent.exe              首次运行：需要提权则提权后以计划任务方式常驻
 *   kg-agent.exe --install    安装（提权一次 + 建 SYSTEM 计划任务）
 *   kg-agent.exe --service    launcher 模式：由计划任务拉起，看护 worker
 *   kg-agent.exe --worker N   worker 模式（内部使用，N = launcher 的 PID）
 *   kg-agent.exe --uninstall  静默卸载
 *   kg-agent.exe --console    前台调试模式（不隐藏窗口、不提权）
 *   kg-agent.exe --inject <pid|exe>   手动触发 DLL 注入（调试用）
 */
#include "kg_agent.h"
#include <tlhelp32.h>
#include <shellapi.h>     /* ShellExecuteExW：安装后拉起 launcher */

#define KG_MUTEX_LAUNCHER "KidGuardLauncher"
#define KG_MUTEX_WORKER   "KidGuardWorker"

static DWORD g_launcher_pid = 0;

/*
 * 自己解析命令行，不依赖 shell32 的 CommandLineToArgvA ——
 * 那个符号在 UNICODE 宏下会被 shellapi.h 重定向，跨 SDK 版本行为不稳。
 * 顺带把引号处理握在自己手里。
 * 返回参数个数（不含 argv[0]），argv[0] 存的是整行命令行。
 */
static int split_cmdline(char **argv, int max)
{
    char *cmd = GetCommandLineA();
    int argc = 0;
    if (max <= 0) return 0;
    argv[argc++] = cmd;

    char *p = cmd;
    while (*p && argc < max) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (*p == '"') {
            p++;
            argv[argc++] = p;
            while (*p && *p != '"') p++;
            if (*p) *p++ = '\0';
        } else {
            argv[argc++] = p;
            while (*p && *p != ' ' && *p != '\t') p++;
            if (*p) *p++ = '\0';
        }
    }
    return argc;
}

static void parse_args(int argc, char **argv, const char **mode)
{
    *mode = "run";
    for (int i = 1; i < argc; i++) {
        if (kg_streq_ci(argv[i], "--service"))      *mode = "service";
        else if (kg_streq_ci(argv[i], "--worker"))  { *mode = "worker";
            if (i + 1 < argc) g_launcher_pid = (DWORD)strtoul(argv[++i], NULL, 10); }
        else if (kg_streq_ci(argv[i], "--install"))   *mode = "install";
        else if (kg_streq_ci(argv[i], "--uninstall")) *mode = "uninstall";
        else if (kg_streq_ci(argv[i], "--console"))   *mode = "console";
        else if (kg_streq_ci(argv[i], "--inject"))    *mode = "inject";
    }
}

/* 生成稳定的设备 ID：机器名 + 系统卷序列号 */
static void make_device_id(char *out, size_t outsz)
{
    char sys[64] = "";
    DWORD serial = 0;
    if (GetVolumeInformationA("C:\\", NULL, 0, &serial, NULL, NULL, NULL, 0))
        snprintf(sys, sizeof(sys), "%08lX", (unsigned long)serial);

    char host[128] = "";
    DWORD hsize = sizeof(host);
    GetComputerNameA(host, &hsize);

    unsigned int h = 2166136261u;
    const char *p = host;
    while (*p) { h ^= (unsigned char)*p++; h *= 16777619u; }
    p = sys;
    while (*p) { h ^= (unsigned char)*p++; h *= 16777619u; }

    snprintf(out, outsz, "%s-%08X", host[0] ? host : "PC", h);
}

static DWORD WINAPI control_thread(LPVOID p)
{
    (void)p;
    DWORD last_rule_reload = 0;

    while (InterlockedCompareExchange(&g_agent.running, 0, 0)) {
        kg_control_tick();

        /* 规则文件可能被家长端改了，定期重载 */
        DWORD now = GetTickCount();
        if (now - last_rule_reload > 10000) {
            last_rule_reload = now;
            kg_rules tmp;
            if (kg_rules_load(&tmp) == 0) {
                if (!kg_streq_ci(tmp.lock_title, g_agent.rules.lock_title))
                    kg_strlcpy(g_agent.rules.lock_title, tmp.lock_title, sizeof(g_agent.rules.lock_title));
                if (!kg_streq_ci(tmp.lock_note, g_agent.rules.lock_note))
                    kg_strlcpy(g_agent.rules.lock_note, tmp.lock_note, sizeof(g_agent.rules.lock_note));
                g_agent.rules.minimize_others  = tmp.minimize_others;
                g_agent.rules.kill_enabled     = tmp.kill_enabled;
                g_agent.rules.schedule_enabled = tmp.schedule_enabled;
                g_agent.rules.lock_start_min   = tmp.lock_start_min;
                g_agent.rules.lock_end_min     = tmp.lock_end_min;
                g_agent.rules.inject_enabled   = tmp.inject_enabled;
                if (tmp.kill_count != g_agent.rules.kill_count) {
                    memcpy(g_agent.rules.kills, tmp.kills, sizeof(tmp.kills));
                    g_agent.rules.kill_count = tmp.kill_count;
                }
            }
        }

        /* worker 模式：确认 launcher 还活着 */
        if (g_launcher_pid) {
            static DWORD last_check = 0;
            if (now - last_check > 5000) {
                last_check = now;
                if (!kg_watchdog_check_launcher(g_launcher_pid)) break;
            }
        }
        kg_sleep_ms(2000);
    }
    return 0;
}

static void hide_console(void)
{
    HWND h = GetConsoleWindow();
    if (h) ShowWindow(h, SW_HIDE);
}

/* 主工作循环：控制线程 + 网络循环 */
void kg_run_agent_loop(void)
{
    HANDLE th = CreateThread(NULL, 0, control_thread, NULL, 0, NULL);
    if (th) CloseHandle(th);
    kg_net_loop();
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPSTR lpCmdLine, int nShow)
{
    (void)hInst; (void)hPrev; (void)lpCmdLine; (void)nShow;

    int    argc = 0;
    char  *argbuf[64];
    char **argv = argbuf;
    const char *mode = "run";
    argc = split_cmdline(argbuf, 64);
    parse_args(argc, argv, &mode);

    char dir[KG_PATH_MAX], logf[KG_PATH_MAX];
    kg_appdata_dir(dir, sizeof(dir));
    kg_ensure_dir(dir);
    kg_path_join(logf, sizeof(logf), dir, "agent.log");
    kg_log_init("agent", logf);
    kg_logf(KG_LOG_INFO, "启动 mode=%s admin=%d pid=%lu",
            mode, kg_is_admin(), (unsigned long)GetCurrentProcessId());

    memset(&g_agent, 0, sizeof(g_agent));
    g_agent.sock = KG_INVALID_SOCK;
    InterlockedExchange(&g_agent.running, 1);
    make_device_id(g_agent.device_id, sizeof(g_agent.device_id));
    {
        char host[128] = "";
        DWORD hs = sizeof(host);
        if (GetComputerNameA(host, &hs)) kg_strlcpy(g_agent.dev_name, host, sizeof(g_agent.dev_name));
    }
    kg_rules_load(&g_agent.rules);
    kg_lock_init();

    if (kg_streq_ci(mode, "uninstall")) {
        if (!kg_is_admin()) {
            int r = kg_ensure_elevated("--uninstall");
            if (r == 1) goto exit_clean;
        }
        kg_uninstall_service();
        goto exit_clean;
    }

    if (kg_streq_ci(mode, "install")) {
        if (!kg_is_admin()) {
            int r = kg_ensure_elevated("--install");
            if (r == 1) goto exit_clean;
        }
        int rc = kg_install_service();
        if (rc == 0) {
            /* 安装完立即拉起 launcher */
            char self[KG_PATH_MAX];
            GetModuleFileNameA(NULL, self, sizeof(self));
            SHELLEXECUTEINFOW sei;
            memset(&sei, 0, sizeof(sei));
            sei.cbSize = sizeof(sei);
            sei.lpFile = self;
            sei.lpParameters = L"--service";
            sei.nShow = SW_HIDE;
            ShellExecuteExW(&sei);
        }
        goto exit_clean;
    }

    if (kg_streq_ci(mode, "inject")) {
        /* --inject <pid|exe> */
        const char *target = (argc > 2) ? argv[2] : NULL;
        if (target) kg_inject_target(target);
        goto exit_clean;
    }

    /* launcher 与 worker 各自单实例 */
    {
        const char *mutex_name =
            kg_streq_ci(mode, "worker") ? KG_MUTEX_WORKER : KG_MUTEX_LAUNCHER;
        if (!kg_streq_ci(mode, "console")) {
            HANDLE m = kg_single_instance(mutex_name);
            if (!m) {
                kg_logf(KG_LOG_INFO, "已有实例在运行 (%s)，退出", mutex_name);
                goto exit_clean;
            }
            hide_console();
        }
    }

    /* launcher：拉起并看护 worker */
    if (kg_streq_ci(mode, "service")) {
        kg_watchdog_run();
        goto exit_clean;
    }

    /* 首次以普通权限运行：提权到 SYSTEM 常驻 */
    if (kg_streq_ci(mode, "run") && !kg_is_admin()) {
        kg_logf(KG_LOG_INFO, "需要管理员权限，尝试提权");
        int r = kg_ensure_elevated("--service");
        if (r == 1) goto exit_clean;
        kg_logf(KG_LOG_WARN, "提权失败，以普通权限继续");
    }

    kg_run_agent_loop();

exit_clean:
    kg_lock_shutdown();
    InterlockedExchange(&g_agent.running, 0);
    return 0;
}
