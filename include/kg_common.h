/*
 * kg_common.h  —  家庭管控套件公共定义
 *
 * 组件：
 *   agent  —— 装在孩子端，SYSTEM 权限常驻，连服务器，执行管控指令
 *   parent —— 装在家长端，GUI，本地监听 54501，同时中继到服务器
 *   inject —— 可选增强：把 hookdll.dll 注入子进程，拦截窗口 API
 *
 * 通信：4 字节大端长度前缀 + UTF-8 JSON 负载
 */
#ifndef KG_COMMON_H
#define KG_COMMON_H

/* 分层原则：公共头不引入网络头。
   socket 句柄统一用 kg_sock（UINT_PTR），只有 net.c 之类的网络层才 include
   winsock2.h —— 避免公共头与 winsock/windows 的包含顺序纠缠。 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif


typedef UINT_PTR kg_sock;

/* 无效 socket 句柄（等价于 INVALID_SOCKET，但公共层不引 winsock） */
#define KG_INVALID_SOCK ((kg_sock)(~(UINT_PTR)0))

#define KG_APP_NAME        "KidGuard"
#define KG_APP_TITLE       "家庭管控"
#define KG_VERSION         "1.0.0"

#define KG_SERVER_HOST     "23.147.68.176"
#define KG_SERVER_PORT     54501
#define KG_PARENT_LISTEN   54501

#define KG_PROTO_MAGIC     0x4B47        /* 'KG' */
#define KG_MAX_FRAME       (1u << 20)    /* 1 MiB 上限，防内存炸弹 */
#define KG_PATH_MAX        512

/* ------------------------------------------------------------------ *
 *  命令码
 * ------------------------------------------------------------------ */
enum {
    KG_CMD_HELLO        = 0x0001,  /* C->S  注册/握手            */
    KG_CMD_HELLO_ACK    = 0x0002,  /* S->C                        */
    KG_CMD_HEARTBEAT    = 0x0003,  /* 双向                        */
    KG_CMD_REPORT       = 0x0004,  /* C->S  状态报告              */
    KG_CMD_LOCK         = 0x0010,  /* S->C  锁定屏幕              */
    KG_CMD_UNLOCK       = 0x0011,  /* S->C  解除锁定              */
    KG_CMD_SET_TITLE    = 0x0012,  /* S->C  设置锁定窗口标题      */
    KG_CMD_SET_KILL     = 0x0013,  /* S->C  设置被杀程序列表      */
    KG_CMD_KILL_NOW     = 0x0014,  /* S->C  立即执行一次          */
    KG_CMD_SET_RULES    = 0x0015,  /* S->C  下发完整规则集        */
    KG_CMD_UNINSTALL    = 0x0016,  /* S->C  静默卸载孩子端        */
    KG_CMD_RESTART      = 0x0017,  /* S->C  重启 agent            */
    KG_CMD_LIST_PROC    = 0x0018,  /* C->S  上报运行中的程序      */
    KG_CMD_CHILD        = 0x0020,  /* 家长端 -> 服务器: 子命令    */
    KG_CMD_CHILD_ACK    = 0x0021,  /* 服务器 -> 家长端            */
    KG_CMD_ERROR        = 0x00FF
};

/* ------------------------------------------------------------------ *
 *  极简 JSON 值
 * ------------------------------------------------------------------ */
typedef enum {
    KG_JSON_NULL = 0,
    KG_JSON_BOOL,
    KG_JSON_NUM,
    KG_JSON_STR,
    KG_JSON_ARR,
    KG_JSON_OBJ
} kg_json_type;

typedef struct kg_json kg_json;

struct kg_json {
    kg_json_type type;
    union {
        int       b;
        double    num;
        char     *str;      /* KG_JSON_STR */
        struct { kg_json **items; int count; } arr;
        struct { char **keys; kg_json **vals; int count; } obj;
    } u;
};

/* 解析：成功返回根节点，失败返回 NULL（err 可为 NULL） */
kg_json *kg_json_parse(const char *text, char *err, size_t errsz);
/* 释放（递归） */
void     kg_json_free(kg_json *v);

/* 取值：不存在返回 NULL / def */
kg_json      *kg_json_get(const kg_json *obj, const char *key);
const char   *kg_json_str(const kg_json *obj, const char *key, const char *def);
int           kg_json_int(const kg_json *obj, const char *key, int def);
int           kg_json_bool(const kg_json *obj, const char *key, int def);
kg_json      *kg_json_arr(const kg_json *obj, const char *key);   /* 可能是 NULL */
int           kg_json_arr_count(const kg_json *v);
kg_json      *kg_json_arr_at(const kg_json *v, int idx);

/* 构造 */
kg_json *kg_json_new_obj(void);
kg_json *kg_json_new_arr(void);
kg_json *kg_json_new_str(const char *s);
kg_json *kg_json_new_num(double d);
kg_json *kg_json_new_bool(int b);
void     kg_json_set(kg_json *obj, const char *key, kg_json *val); /* 接管 val */
void     kg_json_push(kg_json *arr, kg_json *val);               /* 接管 val */

/* 序列化：调用方 free() 返回的字符串 */
char    *kg_json_dump(const kg_json *v);

/* ------------------------------------------------------------------ *
 *  动态字符串缓冲
 * ------------------------------------------------------------------ */
typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} kg_buf;

void kg_buf_init(kg_buf *b);
int  kg_buf_append(kg_buf *b, const void *data, size_t n);
int  kg_buf_puts(kg_buf *b, const char *s);
int  kg_buf_printf(kg_buf *b, const char *fmt, ...);
void kg_buf_free(kg_buf *b);

/* ------------------------------------------------------------------ *
 *  日志
 * ------------------------------------------------------------------ */
typedef enum { KG_LOG_DEBUG = 0, KG_LOG_INFO, KG_LOG_WARN, KG_LOG_ERR } kg_loglevel;

void kg_log_init(const char *tag, const char *file);
void kg_log_set_level(kg_loglevel lv);
void kg_logf(kg_loglevel lv, const char *fmt, ...);

/* ------------------------------------------------------------------ *
 *  杂项工具
 * ------------------------------------------------------------------ */
void      kg_sleep_ms(DWORD ms);
char     *kg_strdup(const char *s);
void      kg_strlcpy(char *dst, const char *src, size_t n);
int       kg_streq_ci(const char *a, const char *b);
char     *kg_path_join(char *out, size_t outsz, const char *a, const char *b);
char     *kg_appdata_dir(char *out, size_t outsz);   /* %ProgramData%\KidGuard */
char     *kg_exe_dir(char *out, size_t outsz);
BOOL      kg_file_exists(const char *path);
BOOL      kg_write_file(const char *path, const void *data, size_t n);
char     *kg_read_file(const char *path, size_t *outlen);
BOOL      kg_ensure_dir(const char *path);
BOOL      kg_is_admin(void);
ULONGLONG kg_now_ms(void);

/* 单实例互斥体，返回 NULL 表示已有实例在跑 */
HANDLE    kg_single_instance(const char *name);
#ifdef __cplusplus
}
#endif

#endif /* KG_COMMON_H */
