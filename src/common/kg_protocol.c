/*
 * kg_protocol.c  —  帧收发实现
 */
#include "kg_protocol.h"

/* 网络层才引 winsock：ws2tcpip.h 会带上 winsock2.h 与全部 socket 声明 */
#include <winsock2.h>
#include <ws2tcpip.h>

int kg_send_frame(kg_sock s, const char *payload, int len)
{
    if (s == KG_INVALID_SOCK || len < 0) return -1;
    unsigned char hdr[KG_FRAME_HDR];
    unsigned int  n = (unsigned int)len;
    hdr[0] = (unsigned char)((n >> 24) & 0xFF);
    hdr[1] = (unsigned char)((n >> 16) & 0xFF);
    hdr[2] = (unsigned char)((n >> 8) & 0xFF);
    hdr[3] = (unsigned char)(n & 0xFF);

    int sent = 0;
    while (sent < KG_FRAME_HDR) {
        int r = send((SOCKET)s, (const char *)hdr + sent, KG_FRAME_HDR - sent, 0);
        if (r <= 0) return -1;
        sent += r;
    }
    sent = 0;
    while (sent < len) {
        int r = send((SOCKET)s, payload + sent, len - sent, 0);
        if (r <= 0) return -1;
        sent += r;
    }
    return KG_FRAME_HDR + len;
}

static int recv_exact(kg_sock s, char *buf, int len)
{
    int got = 0;
    while (got < len) {
        int r = recv((SOCKET)s, buf + got, len - got, 0);
        if (r <= 0) return -1;
        got += r;
    }
    return got;
}

int kg_recv_frame(kg_sock s, char *out, int out_cap, int *out_len)
{
    unsigned char hdr[KG_FRAME_HDR];
    if (recv_exact(s, (char *)hdr, KG_FRAME_HDR) != KG_FRAME_HDR) return -1;
    unsigned int n = ((unsigned int)hdr[0] << 24) | ((unsigned int)hdr[1] << 16) |
                     ((unsigned int)hdr[2] << 8)  | (unsigned int)hdr[3];
    if (n == 0) { if (out_len) *out_len = 0; return 0; }
    if (n > KG_MAX_FRAME || (int)n > out_cap) return -1;
    if (recv_exact(s, out, (int)n) != (int)n) return -1;
    if (out_len) *out_len = (int)n;
    return 0;
}

int kg_send_msg(kg_sock s, const kg_json *msg)
{
    if (!msg) return -1;
    char *payload = kg_json_dump(msg);
    if (!payload) return -1;
    int r = kg_send_frame(s, payload, (int)strlen(payload));
    free(payload);
    return r > 0 ? 0 : -1;
}

void kg_stream_init(kg_stream *st)
{
    st->buf = NULL;
    st->len = st->cap = 0;
}

void kg_stream_reset(kg_stream *st)
{
    st->len = 0;
}

void kg_stream_free(kg_stream *st)
{
    free(st->buf);
    st->buf = NULL;
    st->len = st->cap = 0;
}

int kg_stream_feed(kg_stream *st, const void *data, size_t n)
{
    if (!st || (!data && n)) return -1;
    if (st->len + n > KG_MAX_FRAME + 65536) {
        /* 超限保护：缓冲区里塞了太多无法组成帧的数据，清空重来 */
        st->len = 0;
        return -1;
    }
    if (st->len + n + 1 > st->cap) {
        size_t nc = st->cap ? st->cap * 2 : 8192;
        while (nc < st->len + n + 1) nc *= 2;
        char *p = (char *)realloc(st->buf, nc);
        if (!p) return -1;
        st->buf = p;
        st->cap = nc;
    }
    memcpy(st->buf + st->len, data, n);
    st->len += n;
    st->buf[st->len] = '\0';
    return 0;
}

int kg_stream_next(kg_stream *st, char *out, int out_cap, int *out_len)
{
    if (!st || !out || out_cap < 2) return -1;
    if (st->len < KG_FRAME_HDR) return 0;

    const unsigned char *h = (const unsigned char *)st->buf;
    size_t n = ((size_t)h[0] << 24) | ((size_t)h[1] << 16) | ((size_t)h[2] << 8) | (size_t)h[3];
    if (n > KG_MAX_FRAME || n + KG_FRAME_HDR > (size_t)out_cap) return -1;
    if (st->len < KG_FRAME_HDR + n) return 0;

    /* 先拷出来再前移缓冲，顺序不能反 */
    if (n) memcpy(out, st->buf + KG_FRAME_HDR, n);
    out[n] = '\0';
    if (out_len) *out_len = (int)n;

    size_t consumed = KG_FRAME_HDR + n;
    if (st->len > consumed)
        memmove(st->buf, st->buf + consumed, st->len - consumed);
    st->len -= consumed;
    st->buf[st->len] = '\0';
    return 1;
}

kg_json *kg_msg(int cmd)
{
    kg_json *m = kg_json_new_obj();
    if (!m) return NULL;
    kg_json_set(m, "cmd", kg_json_new_num(cmd));
    kg_json_set(m, "t",  kg_json_new_num((double)(GetTickCount64() / 1000)));
    return m;
}

void kg_msg_set_int(kg_json *m, const char *k, int v) { if (m) kg_json_set(m, k, kg_json_new_num(v)); }
void kg_msg_set_str(kg_json *m, const char *k, const char *v)
{
    if (m) kg_json_set(m, k, kg_json_new_str(v ? v : ""));
}
