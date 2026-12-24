/*
 * net.c  —  与服务器通信
 *
 * 孩子端主动连服务器（长连接，断线自动重连）。
 * 帧格式见 kg_protocol.h。
 */
#include "kg_agent.h"
#include "session.h"
#include <winsock2.h>
#include <ws2tcpip.h>

#pragma comment(lib, "ws2_32.lib")

static int  g_wsa_ready = 0;

static int wsa_init(void)
{
    if (g_wsa_ready) return 0;
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return -1;
    g_wsa_ready = 1;
    return 0;
}

kg_sock kg_net_connect(void)
{
    if (wsa_init() != 0) { kg_logf(KG_LOG_ERR, "WSAStartup 失败"); return KG_INVALID_SOCK; }

    kg_sock s = (kg_sock)socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == KG_INVALID_SOCK) { kg_logf(KG_LOG_ERR, "socket 失败"); return KG_INVALID_SOCK; }

    /* 启用 keepalive，检测半开连接 */
    BOOL ka = TRUE;
    setsockopt((SOCKET)s, SOL_SOCKET, SO_KEEPALIVE, (const char *)&ka, sizeof(ka));

    /* 服务器地址可用环境变量覆盖，方便换服务器与本地联调 */
    const char *env_host = getenv("KG_SERVER_HOST");
    const char *env_port = getenv("KG_SERVER_PORT");
    const char *host = (env_host && *env_host) ? env_host : KG_SERVER_HOST;
    int         port = (env_port && *env_port) ? atoi(env_port) : KG_SERVER_PORT;

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port   = htons((unsigned short)port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        kg_logf(KG_LOG_ERR, "服务器地址非法: %s", host);
        closesocket((SOCKET)s);
        return KG_INVALID_SOCK;
    }

    /* 连接超时 5 秒 */
    DWORD tv = 5000;
    setsockopt((SOCKET)s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&tv, sizeof(tv));

    if (connect((SOCKET)s, (struct sockaddr *)&addr, sizeof(addr)) == SOCKET_ERROR) {
        kg_logf(KG_LOG_WARN, "连接服务器 %s:%d 失败 (WSA %d)",
                host, port, WSAGetLastError());
        closesocket((SOCKET)s);
        return KG_INVALID_SOCK;
    }
    kg_logf(KG_LOG_INFO, "已连接服务器 %s:%d", host, port);
    return s;
}

int kg_net_send_json(kg_json *msg)
{
    if (!msg || g_agent.sock == KG_INVALID_SOCK) return -1;
    return kg_send_msg(g_agent.sock, msg);
}

void kg_net_report_status(void)
{
    kg_json *m = kg_msg(KG_CMD_REPORT);
    if (!m) return;
    kg_json_set(m, "dev",    kg_json_new_str(g_agent.device_id));
    kg_json_set(m, "name",   kg_json_new_str(g_agent.dev_name));
    kg_json_set(m, "ver",    kg_json_new_str(KG_VERSION));
    kg_json_set(m, "locked", kg_json_new_bool(g_agent.locked));
    kg_json_set(m, "admin",  kg_json_new_bool(kg_is_admin()));
    kg_json_set(m, "kills",  kg_json_new_num(g_agent.rules.kill_count));
    kg_net_send_json(m);
    kg_json_free(m);
}

/* 应用服务器下发的一条消息。返回 0 正常，非 0 表示应断开。 */
static int handle_message(kg_json *m)
{
    if (!m) return 0;
    int cmd = kg_json_int(m, "cmd", -1);
    kg_logf(KG_LOG_INFO, "收到命令 cmd=%d", cmd);

    switch (cmd) {
    case KG_CMD_HELLO_ACK: {
        const char *dev = kg_json_str(m, "dev", NULL);
        if (dev) {
            kg_strlcpy(g_agent.device_id, dev, sizeof(g_agent.device_id));
            kg_logf(KG_LOG_INFO, "服务器已分配设备 ID: %s", g_agent.device_id);
        }
        break;
    }

    case KG_CMD_HEARTBEAT:
        kg_json *pong = kg_msg(KG_CMD_HEARTBEAT);
        kg_net_send_json(pong);
        kg_json_free(pong);
        break;

    case KG_CMD_LOCK:
        if (!g_agent.rules.lock_enabled) {
            kg_logf(KG_LOG_INFO, "收到锁定指令，但锁定功能已关闭，忽略");
            break;
        }
        kg_session_set_locked(1);
        break;

    case KG_CMD_UNLOCK:
        kg_session_set_locked(0);
        break;

    case KG_CMD_SET_TITLE: {
        const char *t = kg_json_str(m, "title", NULL);
        if (t) {
            kg_strlcpy(g_agent.rules.lock_title, t, sizeof(g_agent.rules.lock_title));
            if (kg_rules_save(&g_agent.rules) != 0)
                kg_logf(KG_LOG_ERR, "rules.json 保存失败（权限不足？），本次仅内存生效");
            kg_session_set_title(g_agent.rules.lock_title, g_agent.rules.lock_note);
        }
        break;
    }

    case KG_CMD_SET_KILL: {
        kg_json *arr = kg_json_arr(m, "kills");
        if (arr) {
            int n = kg_json_arr_count(arr);
            g_agent.rules.kill_count = 0;
            for (int i = 0; i < n && g_agent.rules.kill_count < KG_MAX_KILL_ITEMS; i++) {
                kg_json *it = kg_json_arr_at(arr, i);
                if (!it) continue;
                const char *exe = kg_json_str(it, "exe", NULL);
                if (!exe || !*exe) continue;
                kg_kill_item *k = &g_agent.rules.kills[g_agent.rules.kill_count++];
                kg_strlcpy(k->exe, exe, sizeof(k->exe));
                const char *dp = kg_json_str(it, "display", "");
                kg_strlcpy(k->display, (*dp ? dp : exe), sizeof(k->display));
            }
            if (kg_rules_save(&g_agent.rules) != 0)
                kg_logf(KG_LOG_ERR, "rules.json 保存失败（权限不足？），黑名单仅内存生效");
            kg_logf(KG_LOG_INFO, "黑名单已更新：%d 项，kill_enabled=%d", g_agent.rules.kill_count, g_agent.rules.kill_enabled);
            kg_control_kill_blacklisted();
        }
        break;
    }

    case KG_CMD_SET_RULES: {
        kg_json *r = kg_json_get(m, "rules");
        if (r) {
            kg_rules_from_json(r, &g_agent.rules);
            kg_rules_save(&g_agent.rules);
            kg_control_apply_rules();
        }
        break;
    }

    case KG_CMD_KILL_NOW:
        kg_control_kill_blacklisted();
        break;

    case KG_CMD_UNINSTALL:
        kg_logf(KG_LOG_INFO, "收到静默卸载指令");
        InterlockedExchange(&g_agent.running, 0);
        kg_self_uninstall_silent();
        return 1;   /* 断开并退出 */

    case KG_CMD_RESTART:
        kg_logf(KG_LOG_INFO, "收到重启指令");
        InterlockedExchange(&g_agent.running, 0);
        return 1;

    default:
        break;
    }
    return 0;
}

void kg_net_loop(void)
{
    static char frame[KG_MAX_FRAME + 16];
    static char tmp[65536];
    kg_stream stream;
    kg_stream_init(&stream);

    while (InterlockedCompareExchange(&g_agent.running, 0, 0)) {
        if (g_agent.sock == KG_INVALID_SOCK) {
            g_agent.sock = kg_net_connect();
            if (g_agent.sock == KG_INVALID_SOCK) {
                kg_sleep_ms(5000);
                continue;
            }
            /* 注册 */
            kg_json *hello = kg_msg(KG_CMD_HELLO);
            kg_json_set(hello, "name", kg_json_new_str(g_agent.dev_name));
            kg_json_set(hello, "ver",  kg_json_new_str(KG_VERSION));
            kg_json_set(hello, "dev",  kg_json_new_str(g_agent.device_id));
            kg_net_send_json(hello);
            kg_json_free(hello);
            kg_net_report_status();
        }

        /* recv 超时 1 秒，方便定期 tick；超时只代表本轮没数据，缓冲里的字节保留 */
        DWORD tv = 1000;
        setsockopt((SOCKET)g_agent.sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof(tv));

        int got = recv((SOCKET)g_agent.sock, tmp, (int)sizeof(tmp), 0);
        if (got > 0) {
            kg_stream_feed(&stream, tmp, (size_t)got);
            int len2 = 0;
            for (;;) {
                int st = kg_stream_next(&stream, frame, (int)sizeof(frame) - 1, &len2);
                if (st == 0) break;
                if (st < 0) {
                    kg_logf(KG_LOG_WARN, "帧协议错误，重置接收缓冲");
                    kg_stream_reset(&stream);
                    break;
                }
                char err[128];
                kg_json *m = kg_json_parse(frame, err, sizeof(err));
                if (m) {
                    int stop = handle_message(m);
                    kg_json_free(m);
                    if (stop) { kg_stream_free(&stream); return; }
                } else {
                    kg_logf(KG_LOG_WARN, "收到无法解析的消息: %s (长度 %d)", err, len2);
                }
            }
        } else {
            int err = WSAGetLastError();
            if (err != WSAETIMEDOUT && err != WSAEWOULDBLOCK) {
                kg_logf(KG_LOG_WARN, "连接断开 (WSA %d)，3 秒后重连", err);
                closesocket((SOCKET)g_agent.sock);
                g_agent.sock = KG_INVALID_SOCK;
                kg_stream_reset(&stream);
                kg_sleep_ms(3000);
            }
        }
    }
    kg_stream_free(&stream);
    if (g_agent.sock != KG_INVALID_SOCK) {
        closesocket((SOCKET)g_agent.sock);
        g_agent.sock = KG_INVALID_SOCK;
    }
}
