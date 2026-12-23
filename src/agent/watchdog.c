/*
 * watchdog.c  —  双进程互保
 *
 * 角色：
 *   launcher（--service）—— 由计划任务拉起，负责看住 worker
 *   worker  （--worker <launcher_pid>）—— 真正干活的进程
 *
 * 互保逻辑：
 *   launcher 每 2 秒检查 worker 存活，死了立刻重新拉起
 *   worker 每 5 秒检查 launcher 存活，launcher 没了就自杀
 *     —— 防止 launcher 崩了之后留下一个孤儿 worker 无人看管
 *
 * 为什么不直接用 Windows 服务：
 *   SERVICE_MAIN / LPSERVICE_MAIN 在部分 Windows SDK 版本里受条件编译影响，
 *   且服务注册需要额外权限配置。计划任务 + 进程互保达到同样效果，
 *   跨 Win10/11 全版本可用，行为也更好排查。
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "kg_agent.h"

#define WG_POLL_MS        2000
#define WG_WORKER_POLL    5000
#define WG_RESTART_DELAY  1500

static volatile LONG g_worker_exit = 0;

/* 进程是否还活着 */
static BOOL process_alive(DWORD pid)
{
    if (!pid) return FALSE;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return FALSE;
    DWORD code = 0;
    BOOL ok = GetExitCodeProcess(h, &code);
    CloseHandle(h);
    return ok && code == STILL_ACTIVE;
}

/* 拉起一个指定角色的子进程，返回进程句柄 */
static HANDLE spawn_child(const char *role, char *errbuf, size_t errsz)
{
    char self[KG_PATH_MAX];
    GetModuleFileNameA(NULL, self, sizeof(self));

    char params[256];
    if (kg_streq_ci(role, "worker"))
        snprintf(params, sizeof(params), "--worker %lu", (unsigned long)GetCurrentProcessId());
    else
        snprintf(params, sizeof(params), "--service");

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    if (!CreateProcessA(self, params, NULL, NULL, FALSE,
                        CREATE_NO_WINDOW | DETACHED_PROCESS,
                        NULL, NULL, &si, &pi)) {
        snprintf(errbuf, errsz, "CreateProcess(%s) 失败 err=%lu", role, GetLastError());
        return NULL;
    }
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

/*
 * launcher 主循环。返回 0 正常退出。
 */
int kg_watchdog_run(void)
{
    HANDLE worker = NULL;

    while (InterlockedCompareExchange(&g_agent.running, 0, 0)) {
        if (!worker || WaitForSingleObject(worker, 0) == WAIT_OBJECT_0) {
            if (worker) {
                DWORD code = 0;
                GetExitCodeProcess(worker, &code);
                CloseHandle(worker);
                worker = NULL;
                kg_logf(KG_LOG_WARN, "worker 退出 code=%lu，%d 毫秒后重启",
                        (unsigned long)code, WG_RESTART_DELAY);
                kg_sleep_ms(WG_RESTART_DELAY);
                if (!InterlockedCompareExchange(&g_agent.running, 0, 0)) break;
            }
            char err[128] = "";
            worker = spawn_child("worker", err, sizeof(err));
            if (!worker) {
                kg_logf(KG_LOG_ERR, "拉起 worker 失败: %s", err);
                kg_sleep_ms(WG_RESTART_DELAY * 2);
            } else {
                kg_logf(KG_LOG_INFO, "worker 已启动 pid=%lu",
                        (unsigned long)GetProcessId(worker));
            }
        }
        kg_sleep_ms(WG_POLL_MS);
    }

    if (worker) {
        TerminateProcess(worker, 0);
        CloseHandle(worker);
    }
    return 0;
}

/*
 * worker 侧的守护检查：launcher 还在就返回 1。
 * launcher 不在了 → worker 反过来拉起一个新的 launcher，自己继续干活。
 * （不对称退出：任何一方崩了都能自动恢复；单实例互斥体保证不会起重复进程）
 */
int kg_watchdog_check_launcher(DWORD launcher_pid)
{
    if (!launcher_pid) return 1;
    if (process_alive(launcher_pid)) return 1;

    kg_logf(KG_LOG_WARN, "launcher (pid %lu) 已退出，worker 反向拉起新的 launcher",
            (unsigned long)launcher_pid);

    char err[128] = "";
    HANDLE l = spawn_child("launcher", err, sizeof(err));
    if (!l) {
        kg_logf(KG_LOG_ERR, "反向拉起 launcher 失败: %s", err);
    } else {
        CloseHandle(l);
        kg_logf(KG_LOG_INFO, "新的 launcher 已启动");
    }
    return 1;
}
