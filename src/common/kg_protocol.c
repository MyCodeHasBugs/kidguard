/*
 * kg_protocol.c  —  帧收发实现
 */
#include "kg_protocol.h"

/* 网络层才引 winsock：ws2tcpip.h 会带上 winsock2.h 与全部 socket 声明 */
#include <winsock2.h>
#include <ws2tcpip.h>

int kg_send_frame(kg_sock s, const char *payload, int len)
{
    if (s == (kg_sock)INVALID_SOCKET || len < 0) return -1;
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

char *kg_build_frame(const kg_json *msg, int *out_len)
{
    char *payload = kg_json_dump(msg);
    if (!payload) return NULL;
    size_t plen = strlen(payload);
    char *frame = (char *)malloc(plen + KG_FRAME_HDR + 1);
    if (!frame) { free(payload); return NULL; }
    unsigned int n = (unsigned int)plen;
    frame[0] = (char)((n >> 24) & 0xFF);
    frame[1] = (char)((n >> 16) & 0xFF);
    frame[2] = (char)((n >> 8) & 0xFF);
    frame[3] = (char)(n & 0xFF);
    memcpy(frame + KG_FRAME_HDR, payload, plen);
    if (out_len) *out_len = (int)(plen + KG_FRAME_HDR);
    free(payload);
    return frame;
}

kg_json *kg_parse_frame(const char *buf, int len)
{
    if (len < KG_FRAME_HDR) return NULL;
    const char *payload = buf + KG_FRAME_HDR;
    int plen = len - KG_FRAME_HDR;
    char *tmp = (char *)malloc((size_t)plen + 1);
    if (!tmp) return NULL;
    memcpy(tmp, payload, (size_t)plen);
    tmp[plen] = '\0';
    kg_json *j = kg_json_parse(tmp, NULL, 0);
    free(tmp);
    return j;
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
