/*
 * kg_parent.h  —  家长端内部接口
 */
#ifndef KG_PARENT_H
#define KG_PARENT_H

#include "kg_common.h"
#include "kg_config.h"
#include "kg_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif


#define KG_PARENT_TITLE "家庭管控 · 家长端"

#define WM_APP_REFRESH   (WM_APP + 1)
#define WM_APP_STATUS    (WM_APP + 2)

typedef struct {
    char   id[64];
    char   name[128];
    char   ip[64];
    BOOL   online;
    long   last_seen;
    char   ver[16];
    int    locked;
} kg_device;

typedef struct {
    kg_device devices[64];
    int       device_count;
    kg_sock   server;            /* 到服务器的长连接 */
    kg_sock   listener;          /* 本地监听 */
    HANDLE    stop_event;
    int       sel_device;        /* 当前选中的设备下标 */
    kg_rules  rules;             /* 即将下发的规则 */
    char      server_host[128];
    int       server_port;
    int       local_port;
    HWND      hwnd;
} kg_parent_state;

extern kg_parent_state g_parent;

/* net.c */
kg_sock kg_parent_connect_server(void);
void kg_parent_net_loop(void);
int  kg_parent_start_listener(int port);
void kg_parent_stop_listener(void);
int  kg_parent_send_to_device(const char *dev, kg_json *cmd);
void kg_parent_refresh_devices(void);
int  kg_parent_push_rules(const char *dev);

/* ui.c */
void kg_ui_paint(HWND hwnd);
void kg_ui_layout(HWND hwnd, int *w, int *h);
int  kg_ui_hit_test(HWND hwnd, int mx, int my, int *out_action, int *out_index);

/* 动作编号 */
enum {
    KG_ACT_NONE = 0,
    KG_ACT_NAV,           /* out_index = 页面下标 */
    KG_ACT_LOCK,
    KG_ACT_UNLOCK,
    KG_ACT_ADD_KILL,
    KG_ACT_DEL_KILL,      /* out_index = 列表下标 */
    KG_ACT_SAVE,
    KG_ACT_PUSH,
    KG_ACT_UNINSTALL_DEV,
    KG_ACT_TOGGLE_SCHEDULE,
    KG_ACT_SET_TITLE,
    KG_ACT_REFRESH,
    KG_ACT_PIN
};
#ifdef __cplusplus
}
#endif

#endif /* KG_PARENT_H */
