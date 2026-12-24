/*
 * server.c  —  中转服务器
 *
 * 角色：把家长端的消息路由到指定的孩子端。
 *   - 家长端连上来，发 hello(role=parent)
 *   - 孩子端连上来，发 hello(role=child)，带本机 dev/name
 *   - 家长端发 cmd=KG_CMD_CHILD(含 target/op)，服务器按 target 找到对应孩子端并转发
 *   - 孩子端发普通消息，服务器转给所有家长端（带 from 字段）
 *
 * 单线程 select 事件循环，纯 BSD socket，可编译到 Linux / Windows。
 * 默认监听 54501。
 */
#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#ifdef _WIN32
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #include <windows.h>
  typedef int socklen_t;
  #define KG_CLOSE_SOCKET closesocket
#else
  #include <sys/types.h>
  #include <sys/socket.h>
  #include <netinet/in.h>
  #include <netinet/tcp.h>
  #include <arpa/inet.h>
  #include <unistd.h>
  #include <fcntl.h>
  #include <errno.h>
  #include <stdio.h>
  #include <string.h>
  #include <stdlib.h>
  #define KG_CLOSE_SOCKET close
  #define WSAGetLastError() errno
#endif

#define KG_PORT          54501
#define KG_MAX_CLIENTS   128
#define KG_MAX_FRAME     (1u << 20)
#define KG_MAX_DEVICES   64
#define KG_MAX_PARENTS   64

/* 命令码（与客户端一致） */
enum {
    CMD_HELLO       = 0x0001,
    CMD_HEARTBEAT   = 0x0003,
    CMD_REPORT      = 0x0004,
    CMD_CHILD       = 0x0020,
    CMD_CHILD_ACK   = 0x0021
};

typedef struct {
    int  fd;
    int  role;            /* 0 = 未注册, 1 = child, 2 = parent */
    char dev[64];
    char name[128];
    unsigned char *buf;   /* 收缓冲 */
    size_t len;
    size_t cap;
} client_t;

static client_t g_clients[KG_MAX_CLIENTS];

/* ---------------- 极简 JSON 字符串提取 ---------------- */
/* 找到 "key" 后面的字符串值（不含引号），结果写入 out */
static int json_get_str(const char *text, const char *key, char *out, size_t outsz)
{
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(text, pat);
    if (!p) return -1;
    p += strlen(pat);
    while (*p == ' ' || *p == ':' || *p == '\t') p++;
    if (*p != '"') return -1;
    p++;
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < outsz) {
        if (*p == '\\' && p[1]) {
            p++;
            switch (*p) {
            case 'n': out[i++] = '\n'; break;
            case 't': out[i++] = '\t'; break;
            case 'r': out[i++] = '\r'; break;
            default:  out[i++] = *p;   break;
            }
        } else {
            out[i++] = *p;
        }
        p++;
    }
    out[i] = '\0';
    return 0;
}

/* 找到 "key" 后的整数值 */
static int json_get_int(const char *text, const char *key, int def)
{
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(text, pat);
    if (!p) return def;
    p += strlen(pat);
    while (*p == ' ' || *p == ':' || *p == '\t') p++;
    return (int)strtol(p, NULL, 10);
}

/* ---------------- 帧 ---------------- */
static int send_frame(int fd, const char *payload, int len)
{
    unsigned char hdr[4];
    unsigned int n = (unsigned int)len;
    hdr[0] = (unsigned char)(n >> 24); hdr[1] = (unsigned char)(n >> 16);
    hdr[2] = (unsigned char)(n >> 8);  hdr[3] = (unsigned char)n;
    if (send(fd, hdr, 4, 0) != 4) return -1;
    int sent = 0;
    while (sent < len) {
        int r = (int)send(fd, payload + sent, (size_t)(len - sent), 0);
        if (r <= 0) return -1;
        sent += r;
    }
    return 0;
}

/* 从收缓冲里切出一个完整帧；返回 1=有帧, 0=需要更多数据, -1=协议错 */
static int take_frame(client_t *c, char **out, int *out_len)
{
    if (c->len < 4) return 0;
    unsigned int n = ((unsigned int)c->buf[0] << 24) | ((unsigned int)c->buf[1] << 16) |
                     ((unsigned int)c->buf[2] << 8)  | (unsigned int)c->buf[3];
    if (n > KG_MAX_FRAME) return -1;
    if (c->len < 4 + n) return 0;
    *out = (char *)c->buf + 4;
    *out_len = (int)n;
    memmove(c->buf, c->buf + 4 + n, c->len - (4 + n));
    c->len -= 4 + n;
    return 1;
}

static void broadcast_to_parents(const char *payload, int len, const char *from)
{
    /* 复制一份并加上 from 字段 */
    size_t fl = strlen(from);
    size_t need = (size_t)len + fl + 24;
    char *msg = (char *)malloc(need);
    if (!msg) return;
    /* 在 JSON 末尾插入 ,"from":"xxx" —— 简单起见拼在对象外层不行，
       改为在 payload 开头注入太复杂；这里直接原样转发，
       客户端用连接上下文区分来源。 */
    snprintf(msg, need, "%.*s", len, payload);
    for (int i = 0; i < KG_MAX_CLIENTS; i++) {
        if (g_clients[i].fd >= 0 && g_clients[i].role == 2)
            send_frame(g_clients[i].fd, msg, (int)strlen(msg));
    }
    free(msg);
}

static void forward_to_child(const char *target, const char *payload, int len)
{
    for (int i = 0; i < KG_MAX_CLIENTS; i++) {
        if (g_clients[i].fd < 0 || g_clients[i].role != 1) continue;
        if (strcmp(target, "*") != 0 && strcmp(g_clients[i].dev, target) != 0) continue;
        send_frame(g_clients[i].fd, payload, len);
    }
}

static void send_device_list(int fd)
{
    char buf[8192];
    size_t off = 0;
    off += (size_t)snprintf(buf + off, sizeof(buf) - off,
                            "{\"cmd\":%d,\"type\":\"list\",\"devices\":[", CMD_CHILD_ACK);
    int first = 1;
    for (int i = 0; i < KG_MAX_CLIENTS; i++) {
        if (g_clients[i].fd < 0 || g_clients[i].role != 1) continue;
        off += (size_t)snprintf(buf + off, sizeof(buf) - off,
                                "%s{\"dev\":\"%s\",\"name\":\"%s\"}",
                                first ? "" : ",", g_clients[i].dev, g_clients[i].name);
        first = 0;
    }
    off += (size_t)snprintf(buf + off, sizeof(buf) - off, "]}");
    send_frame(fd, buf, (int)off);
}

static void handle_payload(client_t *c, char *payload, int len)
{
    payload[len] = '\0';

    int cmd = json_get_int(payload, "cmd", -1);

    if (cmd == CMD_HELLO) {
        char role[32] = "", dev[64] = "", name[128] = "";
        json_get_str(payload, "role", role, sizeof(role));
        json_get_str(payload, "dev",  dev,  sizeof(dev));
        json_get_str(payload, "name", name, sizeof(name));
        if (strcmp(role, "parent") == 0) {
            c->role = 2;
            printf("[+] 家长端接入 (fd=%d)\n", c->fd);
            send_device_list(c->fd);
        } else {
            c->role = 1;
            if (!dev[0]) snprintf(dev, sizeof(dev), "node-%d", c->fd);
            snprintf(c->dev,  sizeof(c->dev),  "%s", dev);
            snprintf(c->name, sizeof(c->name), "%s", name[0] ? name : dev);
            printf("[+] 孩子端接入: %s (%s) fd=%d\n", c->dev, c->name, c->fd);
            /* 通知所有家长端有新设备 */
            char note[256];
            int n = snprintf(note, sizeof(note),
                "{\"cmd\":%d,\"type\":\"hello\",\"dev\":\"%s\",\"name\":\"%s\"}",
                CMD_CHILD_ACK, c->dev, c->name);
            broadcast_to_parents(note, n, c->dev);
        }
        return;
    }

    if (cmd == CMD_CHILD) {
        /* 家长端 -> 指定孩子端 */
        char target[64] = "*";
        json_get_str(payload, "target", target, sizeof(target));
        int op = json_get_int(payload, "op", 0);

        /* 解包：把 op 还原成 cmd，再去掉 parent 包装字段 */
        static char rebuilt[KG_MAX_FRAME];
        snprintf(rebuilt, sizeof(rebuilt), "{\"cmd\":%d", op);
        size_t off = strlen(rebuilt);
        /* 复制其余字段（跳过开头的 {"cmd":CHILD,"op":N,"role":"parent","target":"X" 部分） */
        const char *p = payload;
        const char *end = payload + len;
        while (p < end && *p != ',') p++;
        if (p < end) p++;                      /* 跳过 ',' */
        int skip = 0;
        while (p < end) {                      /* 跳过 op/role/target 三个字段 */
            const char *fstart = p;
            while (p < end && *p != ',' && *p != '}') p++;
            size_t flen = (size_t)(p - fstart);
            if (flen > 2) {
                char field[64];
                size_t n = flen < sizeof(field) - 1 ? flen : sizeof(field) - 1;
                memcpy(field, fstart, n);
                field[n] = '\0';
                if (strstr(field, "\"op\"") || strstr(field, "\"role\"") ||
                    strstr(field, "\"target\"")) {
                    skip = 1;
                } else {
                    skip = 0;
                }
            }
            if (!skip) {
                off += (size_t)snprintf(rebuilt + off, sizeof(rebuilt) - off, "%.*s",
                                        (int)(p - fstart), fstart);
            }
            if (p < end && *p == ',') p++;
        }
        off += (size_t)snprintf(rebuilt + off, sizeof(rebuilt) - off, "}");
        forward_to_child(target, rebuilt, (int)off);
        return;
    }

    /* 其它消息（心跳/状态上报）：转给家长端 */
    broadcast_to_parents(payload, len, c->dev);
}

/* ---------------- 主循环 ---------------- */
int main(int argc, char **argv)
{
    int port = KG_PORT;
    if (argc > 1) port = atoi(argv[1]);

#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif

    for (int i = 0; i < KG_MAX_CLIENTS; i++) { g_clients[i].fd = -1; }

    int srv = (int)socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) { perror("socket"); return 1; }
    int reu = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char *)&reu, sizeof(reu));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((unsigned short)port);
    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        return 1;
    }
    if (listen(srv, 32) < 0) { perror("listen"); return 1; }

    printf("家庭管控中转服务器已启动，监听 0.0.0.0:%d\n", port);
    fflush(stdout);

    fd_set rd;
    for (;;) {
        FD_ZERO(&rd);
        FD_SET(srv, &rd);
        int maxfd = srv;
        for (int i = 0; i < KG_MAX_CLIENTS; i++) {
            if (g_clients[i].fd >= 0) {
                FD_SET(g_clients[i].fd, &rd);
                if (g_clients[i].fd > maxfd) maxfd = g_clients[i].fd;
            }
        }
        struct timeval tv = { 1, 0 };
        int r = select(maxfd + 1, &rd, NULL, NULL, &tv);
        if (r < 0) {
            if (errno == EINTR) continue;
            perror("select");
            break;
        }

        /* 新连接 */
        if (FD_ISSET(srv, &rd)) {
            int fd = (int)accept(srv, NULL, NULL);
            if (fd >= 0) {
                int slot = -1;
                for (int i = 0; i < KG_MAX_CLIENTS; i++) if (g_clients[i].fd < 0) { slot = i; break; }
                if (slot < 0) { KG_CLOSE_SOCKET(fd); }
                else {
                    memset(&g_clients[slot], 0, sizeof(client_t));
                    g_clients[slot].fd = fd;
                    g_clients[slot].cap = 64 * 1024 + 1;   /* +1 留给结尾 '\0' */
                    g_clients[slot].buf = (unsigned char *)malloc(g_clients[slot].cap);
                    printf("[+] 新连接 fd=%d\n", fd);
                }
            }
        }

        /* 已有连接 */
        for (int i = 0; i < KG_MAX_CLIENTS; i++) {
            if (g_clients[i].fd < 0 || !FD_ISSET(g_clients[i].fd, &rd)) continue;
            client_t *c = &g_clients[i];

            char tmp[8192];
            int got = (int)recv(c->fd, tmp, sizeof(tmp), 0);
            if (got <= 0) {
                if (c->role == 1) printf("[-] 孩子端掉线: %s\n", c->dev);
                KG_CLOSE_SOCKET(c->fd);
                free(c->buf);
                c->fd = -1;
                c->buf = NULL;
                continue;
            }
            if (c->len + (size_t)got > c->cap) {
                size_t ncap = c->cap * 2;
                while (ncap < c->len + (size_t)got) ncap *= 2;
                if (ncap > KG_MAX_FRAME + 65536) ncap = KG_MAX_FRAME + 65536;
                unsigned char *nb = (unsigned char *)realloc(c->buf, ncap);
                if (!nb) { KG_CLOSE_SOCKET(c->fd); free(c->buf); c->fd = -1; c->buf = NULL; continue; }
                c->buf = nb;
                c->cap = ncap;
            }
            memcpy(c->buf + c->len, tmp, (size_t)got);
            c->len += (size_t)got;

            char *payload = NULL;
            int plen = 0;
            for (;;) {
                int st = take_frame(c, &payload, &plen);
                if (st == 0) break;
                if (st < 0) {
                    printf("[!] 协议错误 fd=%d，断开\n", c->fd);
                    KG_CLOSE_SOCKET(c->fd);
                    free(c->buf);
                    c->fd = -1; c->buf = NULL;
                    break;
                }
                /* take_frame 返回的指针指向 buf 内部，handle_payload 会就地改写 */
                handle_payload(c, payload, plen);
            }
        }
    }

    KG_CLOSE_SOCKET(srv);
    return 0;
}
