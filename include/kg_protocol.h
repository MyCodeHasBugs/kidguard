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

/* 接收一帧（读长度头 + payload）。
 * out 需指向至少 KG_MAX_FRAME 容量；out_len 写入实际长度。
 * 返回 0 成功，-1 失败（连接断开/超限） */
int  kg_recv_frame(kg_sock s, char *out, int out_cap, int *out_len);

/* 建帧：把 JSON 序列化后包成完整字节串（含长度头），调用方 free() */
char *kg_build_frame(const kg_json *msg, int *out_len);

/* 解析一帧：剥掉长度头并解析 JSON */
kg_json *kg_parse_frame(const char *buf, int len);

/* 便捷：构造一条只有 cmd 的消息 */
kg_json *kg_msg(int cmd);
void    kg_msg_set_int(kg_json *m, const char *k, int v);
void    kg_msg_set_str(kg_json *m, const char *k, const char *v);
#ifdef __cplusplus
}
#endif

#endif /* KG_PROTOCOL_H */
