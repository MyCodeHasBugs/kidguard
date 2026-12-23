/*
 * service.c  —  Windows 服务宿主
 *
 * 以服务方式运行时：
 *   - StartServiceCtrlDispatcher 把控制权交给 SCM
 *   - ServiceMain 里注册控制处理器，真正的工作放到独立线程
 *   - 配合 `sc failure` 实现崩溃后自动重启
 *
 * 安装（需管理员）：
 *   sc.exe create KidGuard binPath= "C:\ProgramData\KidGuard\kg-agent.exe --service"
 *   sc.exe description KidGuard "家庭管控孩子端"
 *   sc.exe failure KidGuard reset= 86400 actions= restart/5000/restart/10000/restart/30000
 *   sc.exe failureflag KidGuard 1
 *   sc.exe start KidGuard
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsvc.h>      /* LPSERVICE_MAIN / SERVICE_STATUS 等，windows.h 不含 */
#include "kg_agent.h"

static SERVICE_STATUS        g_status;
static SERVICE_STATUS_HANDLE g_status_handle = INVALID_HANDLE_VALUE;
static HANDLE                g_stop_event = NULL;

static void report_status(DWORD state, DWORD win32_exit, DWORD wait_hint)
{
    static DWORD check = 1;
    g_status.dwCurrentState = state;
    g_status.dwWin32ExitCode = win32_exit;
    g_status.dwWaitHint = wait_hint;
    if (state == SERVICE_START_PENDING || state == SERVICE_RUNNING)
        g_status.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    else
        g_status.dwControlsAccepted = 0;
    if (g_status_handle) SetServiceStatus(g_status_handle, &g_status);
    check++;
}

static void WINAPI ctrl_handler(DWORD ctrl)
{
    switch (ctrl) {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
        report_status(SERVICE_STOP_PENDING, NO_ERROR, 10000);
        if (g_stop_event) SetEvent(g_stop_event);
        break;
    default:
        break;
    }
}

static DWORD WINAPI service_worker(LPVOID p)
{
    (void)p;
    /* service_worker 里跑主逻辑：控制线程 + 网络循环 */
    kg_run_agent_loop();
    return 0;
}

void kg_service_main(DWORD argc, LPSTR *argv)
{
    (void)argc; (void)argv;

    g_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_status.dwCurrentState = SERVICE_START_PENDING;
    report_status(SERVICE_START_PENDING, NO_ERROR, 10000);

    g_stop_event = CreateEventA(NULL, TRUE, FALSE, NULL);
    RegisterServiceCtrlHandlerExA("KidGuard", ctrl_handler, NULL);

    report_status(SERVICE_RUNNING, NO_ERROR, 0);

    HANDLE th = CreateThread(NULL, 0, service_worker, NULL, 0, NULL);
    if (th) {
        WaitForSingleObject(g_stop_event, INFINITE);
        CloseHandle(th);
    }
    if (g_stop_event) CloseHandle(g_stop_event);

    report_status(SERVICE_STOPPED, NO_ERROR, 0);
}

/* 返回 1 表示已作为服务运行（调用方不要再跑主循环） */
int kg_service_run(void)
{
    SERVICE_TABLE_ENTRYA table[2];
    memset(&g_status, 0, sizeof(g_status));
    table[0].lpServiceName     = "KidGuard";
    table[0].lpServiceProc     = (LPSERVICE_MAIN)kg_service_main;
    table[1].lpServiceName     = NULL;
    table[1].lpServiceProc     = NULL;
    if (!StartServiceCtrlDispatcherA(table)) {
        /* 1053 = 不是由 SCM 启动的，直接返回 0 走普通模式 */
        DWORD err = GetLastError();
        if (err == ERROR_FAILED_SERVICE_CONTROLLER_CONNECT) return 0;
        kg_logf(KG_LOG_WARN, "StartServiceCtrlDispatcher 失败 err=%lu", err);
        return 0;
    }
    return 1;
}
