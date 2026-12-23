/*
 * net.c  —  家长端网络：服务器长连接 + 本地监听
 *
 * 两条通道：
 *   1) 服务器通道：连 23.147.68.176:54501，以 role=parent 注册，
 *      服务器把带 target 的子命令路由到对应孩子端。
 *   2) 本地通道：本机监听 54501，局域网内孩子端可直接连上来。
 */
#include "kg_parent.h"
#include <winsock2.h>
#include <ws2tcpip.h>

#pragma comment(lib, "ws2_32.lib")

static int g_wsa = 0;

static int wsa_ensure(void)
{
    if (g_wsa) return 0;
    WSADATA w;
    if (WSAStartup(MAKEWORD(2, 2), &w) != 0) return -1;
    g_wsa = 1;
    return 0;
}

kg_sock kg_parent_connect_server(void)
{
    if (wsa_ensure() != 0) return -1;

    kg_sock s = (kg_sock)socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == KG_INVALID_SOCK) return KG_INVALID_SOCK;

    BOOL ka = TRUE;
    setsockopt((SOCKET)s, SOL_SOCKET, SO_KEEPALIVE, (const char *)&ka, sizeof(ka));

    /* 服务器地址可用环境变量覆盖 */
    const char *eh = getenv("KG_SERVER_HOST");
    const char *ep = getenv("KG_SERVER_PORT");
    if (eh && *eh) kg_strlcpy(g_parent.server_host, eh, sizeof(g_parent.server_host));
    if (ep && *ep) g_parent.server_port = atoi(ep);

    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)g_parent.server_port);
    if (inet_pton(AF_INET, g_parent.server_host, &a.sin_addr) != 1) {
        closesocket(s);
        return KG_INVALID_SOCK;
    }
    DWORD tv = 5000;
    setsockopt((SOCKET)s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&tv, sizeof(tv));

    if (connect((SOCKET)s, (struct sockaddr *)&a, sizeof(a)) == SOCKET_ERROR) {
        closesocket((SOCKET)s);
        return KG_INVALID_SOCK;
    }
    g_parent.server = s;
    return s;
}

/* 向指定设备下发一条命令（经服务器路由）
 * 包装成 KG_CMD_CHILD，原命令码放进 "op"，由服务器解包后转发。 */
int kg_parent_send_to_device(const char *dev, kg_json *cmd)
{
    if (!cmd || g_parent.server == KG_INVALID_SOCK) return -1;
    int orig = kg_json_int(cmd, "cmd", 0);
    kg_json_set(cmd, "op",   kg_json_new_num(orig));
    kg_json_set(cmd, "cmd",  kg_json_new_num(KG_CMD_CHILD));
    kg_json_set(cmd, "role", kg_json_new_str("parent"));
    kg_json_set(cmd, "target", kg_json_new_str(dev ? dev : "*"));

    int len = 0;
    char *frame = kg_build_frame(cmd, &len);
    if (!frame) return -1;
    int r = kg_send_frame(g_parent.server, frame, len);
    free(frame);
    return r > 0 ? 0 : -1;
}

static void device_upsert(const char *id, const char *name, const char *ip,
                          const char *ver, int locked)
{
    if (!id || !*id) return;
    int idx = -1;
    for (int i = 0; i < g_parent.device_count; i++) {
        if (strcmp(g_parent.devices[i].id, id) == 0) { idx = i; break; }
    }
    if (idx < 0) {
        if (g_parent.device_count >= 64) return;
        idx = g_parent.device_count++;
        memset(&g_parent.devices[idx], 0, sizeof(kg_device));
    }
    kg_device *d = &g_parent.devices[idx];
    kg_strlcpy(d->id, id, sizeof(d->id));
    if (name) kg_strlcpy(d->name, name, sizeof(d->name));
    if (ip)   kg_strlcpy(d->ip, ip, sizeof(d->ip));
    if (ver)  kg_strlcpy(d->ver, ver, sizeof(d->ver));
    d->locked = locked;
    d->online = TRUE;
    d->last_seen = (long)GetTickCount();
}

static void device_mark_offline(void)
{
    for (int i = 0; i < g_parent.device_count; i++)
        g_parent.devices[i].online = FALSE;
}

static void handle_server_msg(kg_json *m)
{
    if (!m) return;
    int cmd = kg_json_int(m, "cmd", -1);

    if (cmd == KG_CMD_CHILD_ACK) {
        const char *type = kg_json_str(m, "type", "");
        if (strcmp(type, "device") == 0 || strcmp(type, "list") == 0) {
            kg_json *arr = kg_json_arr(m, "devices");
            if (arr) {
                g_parent.device_count = 0;
                int n = kg_json_arr_count(arr);
                for (int i = 0; i < n; i++) {
                    kg_json *it = kg_json_arr_at(arr, i);
                    if (!it) continue;
                    device_upsert(kg_json_str(it, "dev", ""),
                                  kg_json_str(it, "name", ""),
                                  kg_json_str(it, "ip", ""),
                                  kg_json_str(it, "ver", ""),
                                  kg_json_int(it, "locked", 0));
                }
            }
        } else if (strcmp(type, "hello") == 0) {
            device_upsert(kg_json_str(m, "dev", ""),
                          kg_json_str(m, "name", ""),
                          kg_json_str(m, "ip", ""),
                          kg_json_str(m, "ver", ""),
                          kg_json_int(m, "locked", 0));
        }
        return;
    }

    /* 服务器转发回来的孩子端消息 */
    const char *from = kg_json_str(m, "from", NULL);
    if (from) {
        if (cmd == KG_CMD_REPORT || cmd == KG_CMD_HELLO) {
            device_upsert(from,
                          kg_json_str(m, "name", ""),
                          kg_json_str(m, "ip", ""),
                          kg_json_str(m, "ver", ""),
                          kg_json_int(m, "locked", 0));
        }
        return;
    }
}

void kg_parent_net_loop(void)
{
    static char buf[KG_MAX_FRAME + 16];
    int len = 0;

    while (g_parent.stop_event && WaitForSingleObject(g_parent.stop_event, 0) == WAIT_TIMEOUT) {
        if (g_parent.server == KG_INVALID_SOCK) {
            kg_sock s = kg_parent_connect_server();
            if (s == KG_INVALID_SOCK) { kg_sleep_ms(5000); continue; }
            /* 注册为家长端 */
            kg_json *hello = kg_msg(KG_CMD_HELLO);
            kg_json_set(hello, "role", kg_json_new_str("parent"));
            kg_json_set(hello, "ver",  kg_json_new_str(KG_VERSION));
            int l = 0;
            char *fr = kg_build_frame(hello, &l);
            if (fr) { kg_send_frame(g_parent.server, fr, l); free(fr); }
            kg_json_free(hello);
            /* 拉一次设备列表 */
            kg_json *req = kg_msg(KG_CMD_CHILD);
            kg_json_set(req, "target", kg_json_new_str("*"));
            kg_json_set(req, "op", kg_json_new_str("list"));
            int l2 = 0;
            char *fr2 = kg_build_frame(req, &l2);
            if (fr2) { kg_send_frame(g_parent.server, fr2, l2); free(fr2); }
            kg_json_free(req);
        }

        DWORD tv = 500;
        setsockopt((SOCKET)g_parent.server, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof(tv));
        int r = kg_recv_frame(g_parent.server, buf, (int)sizeof(buf) - 1, &len);
        if (r == 0) {
            kg_json *m = kg_parse_frame(buf, len);
            if (m) { handle_server_msg(m); kg_json_free(m); }
            PostMessage(g_parent.hwnd, WM_APP_REFRESH, 0, 0);
        } else {
            int err = WSAGetLastError();
            if (err != WSAETIMEDOUT && err != WSAEWOULDBLOCK) {
                closesocket((SOCKET)g_parent.server);
                g_parent.server = KG_INVALID_SOCK;
                device_mark_offline();
                kg_sleep_ms(3000);
            }
        }
    }
    if (g_parent.server != KG_INVALID_SOCK) {
        closesocket((SOCKET)g_parent.server);
        g_parent.server = KG_INVALID_SOCK;
    }
}

/* ---------------- 本地监听 ---------------- */

static kg_sock g_acc = KG_INVALID_SOCK;

int kg_parent_start_listener(int port)
{
    if (wsa_ensure() != 0) return -1;
    g_acc = (kg_sock)socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (g_acc == KG_INVALID_SOCK) return -1;

    BOOL reu = TRUE;
    setsockopt((SOCKET)g_acc, SOL_SOCKET, SO_REUSEADDR, (const char *)&reu, sizeof(reu));

    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)port);
    a.sin_addr.s_addr = INADDR_ANY;

    if (bind((SOCKET)g_acc, (struct sockaddr *)&a, sizeof(a)) == SOCKET_ERROR) {
        closesocket((SOCKET)g_acc);
        g_acc = KG_INVALID_SOCK;
        return -1;
    }
    if (listen((SOCKET)g_acc, 16) == SOCKET_ERROR) {
        closesocket((SOCKET)g_acc);
        g_acc = KG_INVALID_SOCK;
        return -1;
    }
    DWORD tv = 500;
    setsockopt((SOCKET)g_acc, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof(tv));
    g_parent.listener = g_acc;
    return g_acc;
}

void kg_parent_stop_listener(void)
{
    if (g_acc != KG_INVALID_SOCK) {
        closesocket((SOCKET)g_acc);
        g_acc = KG_INVALID_SOCK;
        g_parent.listener = KG_INVALID_SOCK;
    }
}

/* 把完整规则下发给设备 */
int kg_parent_push_rules(const char *dev)
{
    kg_json *cmd = kg_msg(KG_CMD_SET_RULES);
    kg_json_set(cmd, "rules", kg_rules_to_json(&g_parent.rules));
    int r = kg_parent_send_to_device(dev, cmd);
    kg_json_free(cmd);
    return r;
}

void kg_parent_refresh_devices(void)
{
    if (g_parent.server == KG_INVALID_SOCK) return;
    kg_json *req = kg_msg(KG_CMD_CHILD);
    kg_json_set(req, "target", kg_json_new_str("*"));
    kg_json_set(req, "op", kg_json_new_str("list"));
    int l = 0;
    char *fr = kg_build_frame(req, &l);
    if (fr) { kg_send_frame(g_parent.server, fr, l); free(fr); }
    kg_json_free(req);
}
