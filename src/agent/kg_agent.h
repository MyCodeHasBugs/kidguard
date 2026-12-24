/*
 * kg_agent.h  —  孩子端内部接口
 */
#ifndef KG_AGENT_H
#define KG_AGENT_H

#include "kg_common.h"
#include "kg_config.h"
#include "kg_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif


/* 锁定状态广播事件：存在 = 锁定中。hookdll.dll 用它判断是否拦截窗口恢复 */
#define KG_LOCK_EVENT "Global\\KidGuardLockActive"

/* ---- 全局状态 ---- */
typedef struct {
    kg_rules rules;
    char     device_id[64];      /* 本机标识 */
    char     dev_name[128];      /* 设备名（计算机名） */
    kg_sock  sock;
    BOOL     locked;             /* 当前是否处于锁定状态 */
    HMODULE  hook_dll;           /* 已加载的 hook dll（若启用注入） */
    volatile LONG running;
    volatile LONG lock_requested; /* 1 = 需要锁定 */
    volatile LONG unlock_requested;
} kg_agent_state;

extern kg_agent_state g_agent;

/* ---- lockwin.c ---- */
int  kg_lock_init(void);
void kg_lock_shutdown(void);
int  kg_lock_show(const char *title, const char *note);
void kg_lock_hide(void);
int  kg_lock_is_visible(void);
/* 置顶窗口（独立小工具能力）：显示一个可拖动的小窗 */
int  kg_pin_show(const char *text);
void kg_pin_hide(void);

/* ---- control.c ---- */
void kg_control_apply_rules(void);      /* 立即按当前规则执行一遍 */
void kg_control_kill_blacklisted(void); /* 扫一遍进程，杀掉黑名单 */
void kg_control_tick(void);             /* 周期任务入口：黑名单 + 时段 */
int  kg_control_set_locked(int locked);

/* ---- net.c ---- */
kg_sock kg_net_connect(void);            /* 连服务器，返回 socket 句柄 */
void kg_net_loop(void);                 /* 主收发循环（阻塞） */
int  kg_net_send_json(kg_json *msg);
void kg_net_report_status(void);

/* ---- elevate.c ---- */
int  kg_install_service(const char *mode); /* 装 SYSTEM 计划任务（需已提权） */
int  kg_uninstall_service(void);        /* 卸载 */
int  kg_ensure_elevated(const char *args); /* 自提权重启自己 */
int  kg_self_uninstall_silent(void);    /* 静默卸载孩子端 */

/* ---- watchdog.c ---- */
int  kg_watchdog_start(void);
void kg_watchdog_stop(void);

/* ---- injector.c ---- */
int  kg_inject_target(const char *target);      /* PID 或进程名 */
int  kg_inject_all_windows(void);

/* ---- watchdog.c ---- */
int  kg_watchdog_run(void);                     /* launcher 主循环 */
int  kg_watchdog_check_launcher(DWORD launcher_pid);

/* ---- main.c ---- */
void kg_run_agent_loop(void);                   /* 控制线程 + 网络循环 */

/* ---- elevate.c ---- */
int  run_quiet(const char *cmd);                 /* 执行命令行并返回退出码 */
#ifdef __cplusplus
}
#endif

#endif /* KG_AGENT_H */
