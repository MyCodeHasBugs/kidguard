/*
 * main.c  —  孩子端入口
 *
 * 用法：
 *   kg-agent.exe              首次运行：需要提权则提权后以计划任务方式常驻
 *   kg-agent.exe --install    安装（提权一次 + 建 SYSTEM 计划任务）
 *   kg-agent.exe --service    由计划任务拉起，守护模式
 *   kg-agent.exe --uninstall  静默卸载
 *   kg-agent.exe --console    前台调试模式（不隐藏窗口、不提权）
 *   kg-agent.exe --inject <pid|exe>   手动触发 DLL 注入（调试用）
 */
#include "kg_agent.h"
#include <tlhelp32.h>
#include <shellapi.h>

#define KG_MUTEX_NAME "KidGuardAgentMain"

static void parse_args(int *argc, char **argv, const char **mode)
{
    *mode = "run";
    for (int i = 1; i < *argc; i++) {
        if (kg_streq_ci(argv[i], "--service"))    *mode = "service";
        else if (kg_streq_ci(argv[i], "--install"))  *mode = "install";
        else if (kg_streq_ci(argv[i], "--uninstall")) *mode = "uninstall";
        else if (kg_streq_ci(argv[i], "--console"))  *mode = "console";
        else if (kg_streq_ci(argv[i], "--inject"))   *mode = "inject";
    }
}

/* 生成稳定的设备 ID：机器名 + 主板/系统卷序列号 */
static void make_device_id(char *out, size_t outsz)
{
    char sys[64] = "";
    WCHAR ws[64];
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
    (void)ws;
}

static DWORD WINAPI control_thread(LPVOID p)
{
    (void)p;
    while (InterlockedCompareExchange(&g_agent.running, 0, 0)) {
        kg_control_tick();
        /* 规则文件可能被家长端改了，定期重载 */
        static DWORD last = 0;
        DWORD now = GetTickCount();
        if (now - last > 10000) {
            last = now;
            kg_rules tmp;
            if (kg_rules_load(&tmp) == 0) {
                if (!kg_streq_ci(tmp.lock_title, g_agent.rules.lock_title))
                    kg_strlcpy(g_agent.rules.lock_title, tmp.lock_title, sizeof(g_agent.rules.lock_title));
                if (!kg_streq_ci(tmp.lock_note, g_agent.rules.lock_note))
                    kg_strlcpy(g_agent.rules.lock_note, tmp.lock_note, sizeof(g_agent.rules.lock_note));
                g_agent.rules.minimize_others = tmp.minimize_others;
                g_agent.rules.kill_enabled    = tmp.kill_enabled;
                g_agent.rules.schedule_enabled= tmp.schedule_enabled;
                g_agent.rules.lock_start_min  = tmp.lock_start_min;
                g_agent.rules.lock_end_min    = tmp.lock_end_min;
                g_agent.rules.inject_enabled  = tmp.inject_enabled;
                /* 黑名单可能变了 */
                if (tmp.kill_count != g_agent.rules.kill_count) {
                    memcpy(g_agent.rules.kills, tmp.kills, sizeof(tmp.kills));
                    g_agent.rules.kill_count = tmp.kill_count;
                }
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

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPSTR lpCmdLine, int nShow)
{
    (void)hInst; (void)hPrev; (void)lpCmdLine; (void)nShow;

    int    argc = 0;
    char **argv = CommandLineToArgvA(GetCommandLineA(), &argc);
    const char *mode = "run";
    parse_args(&argc, argv, &mode);

    char dir[KG_PATH_MAX], logf[KG_PATH_MAX];
    kg_appdata_dir(dir, sizeof(dir));
    kg_ensure_dir(dir);
    kg_path_join(logf, sizeof(logf), dir, "agent.log");
    kg_log_init("agent", logf);
    kg_logf(KG_LOG_INFO, "启动 mode=%s admin=%d", mode, kg_is_admin());

    memset(&g_agent, 0, sizeof(g_agent));
    g_agent.sock = INVALID_SOCKET;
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
            /* 安装完立即拉起守护实例 */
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

    /* 守护 / 普通运行 */
    if (!kg_streq_ci(mode, "console")) {
        HANDLE m = kg_single_instance(KG_MUTEX_NAME);
        if (!m) {
            kg_logf(KG_LOG_INFO, "已有实例在运行，退出");
            goto exit_clean;
        }
        hide_console();
    }

    /* 首次以普通权限运行：提权到 SYSTEM 常驻 */
    if (kg_streq_ci(mode, "run") && !kg_is_admin()) {
        kg_logf(KG_LOG_INFO, "需要管理员权限，尝试提权");
        int r = kg_ensure_elevated("--service");
        if (r == 1) goto exit_clean;
        /* 提权失败就以当前权限继续跑（降级但可用） */
        kg_logf(KG_LOG_WARN, "提权失败，以普通权限继续");
    }

    /* 计划任务拉起时，若任务不存在就补建（防止被手工删除） */
    if (kg_is_admin() && kg_streq_ci(mode, "service")) {
        char line[512];
        snprintf(line, sizeof(line), "schtasks /Query /TN \"%s\" >nul 2>&1", "KidGuardAgent");
        if (run_quiet(line) != 0) {
            kg_logf(KG_LOG_WARN, "计划任务缺失，尝试重建");
            kg_install_service();
        }
    }

    {
        HANDLE th = CreateThread(NULL, 0, control_thread, NULL, 0, NULL);
        if (th) CloseHandle(th);
    }

    kg_net_loop();

exit_clean:
    kg_lock_shutdown();
    InterlockedExchange(&g_agent.running, 0);
    if (argv) LocalFree(argv);
    return 0;
}
