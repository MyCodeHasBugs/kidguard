/*
 * kg_protocol.h  —  帧协议与消息封装
 *
 * 帧格式： [4 字节大端 payload 长度][UTF-8 JSON payload]
 * 消息 JSON 至少包含：
 *    "cmd"  : 命令码（数字）
 *    "seq"  : 序号（可选，用于请求/响应配对）
 *    "dev"  : 设备 ID（孩子端注册后由服务器分配）
 */
#ifndef KG_PROTOCOL_H
#define KG_PROTOCOL_H

#include "kg_common.h"

#ifdef __cplusplus
extern "C" {
#endif


#define KG_FRAME_HDR 4

/* 连接抽象：两端都用阻塞 socket */
typedef struct {
    kg_sock s;
} kg_conn;

/* 发送一帧（自动加长度头）。成功返回写入字节数，失败 -1 */
int  kg_send_frame(kg_sock s, const char *payload, int len);

/* 接收一帧：读长度头后返回纯 payload（不含长度头），直接交给 kg_json_parse。
 * out 需指向至少 KG_MAX_FRAME 容量；out_len 写入实际长度。
 * 返回 0 成功，-1 失败（连接断开/超限） */
int  kg_recv_frame(kg_sock s, char *out, int out_cap, int *out_len);

/*
 * 发送一条 JSON 消息（唯一推荐的网络发送入口）：
 * 序列化成裸 payload，再交给 kg_send_frame 加长度头。
 */
int  kg_send_msg(kg_sock s, const kg_json *msg);


/* ---------------- 流式拆包器（网络循环推荐用法） ----------------
 * 网络字节流可能半包、粘包、或 recv 超时后断续到达。
 * 做法：每次 recv 到的字节 feed 进去，再循环 next() 取完整帧。
 * next() 输出的 out 一定是 NUL 结尾的纯 JSON 文本，可直接交给 kg_json_parse。
 */
typedef struct {
    char  *buf;
    size_t len;
    size_t cap;
} kg_stream;

void kg_stream_init(kg_stream *st);
int  kg_stream_feed(kg_stream *st, const void *data, size_t n);
/* 返回 1=取到一帧, 0=数据还不够, -1=协议错误（长度超限） */
int  kg_stream_next(kg_stream *st, char *out, int out_cap, int *out_len);
void kg_stream_free(kg_stream *st);
void kg_stream_reset(kg_stream *st);

/* 便捷：构造一条只有 cmd 的消息 */
kg_json *kg_msg(int cmd);
void    kg_msg_set_int(kg_json *m, const char *k, int v);
void    kg_msg_set_str(kg_json *m, const char *k, const char *v);
#ifdef __cplusplus
}
#endif

#endif /* KG_PROTOCOL_H */
