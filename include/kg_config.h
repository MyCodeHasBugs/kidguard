/*
 * kg_config.h  —  规则集（锁定标题 / 程序黑名单 / 时段 / 开关）
 *
 * 落盘位置： %ProgramData%\KidGuard\rules.json
 */
#ifndef KG_CONFIG_H
#define KG_CONFIG_H

#include "kg_common.h"

#ifdef __cplusplus
extern "C" {
#endif


#define KG_MAX_KILL_ITEMS 64
#define KG_MAX_TITLE      256

typedef struct {
    char  exe[128];          /* 进程名，例如 steam.exe */
    char  display[128];      /* 界面上显示的名字 */
} kg_kill_item;

typedef struct {
    int   lock_enabled;      /* 是否允许锁定功能 */
    char  lock_title[KG_MAX_TITLE];
    char  lock_note[512];    /* 锁定窗口上的说明文字 */
    int   minimize_others;   /* 锁定时最小化其他窗口 */
    int   inject_enabled;    /* 是否启用 DLL 注入增强 */
    int   kill_enabled;      /* 是否启用程序黑名单 */
    kg_kill_item kills[KG_MAX_KILL_ITEMS];
    int   kill_count;
    int   schedule_enabled;  /* 按时段自动锁定 */
    int   lock_start_min;    /* 一天中的起始分钟 */
    int   lock_end_min;      /* 一天中的结束分钟 */
    int   heartbeat_sec;
} kg_rules;

/* 读规则；文件不存在时填入默认值并返回 1（表示"用了默认值"） */
int  kg_rules_load(kg_rules *r);
int  kg_rules_save(const kg_rules *r);
void kg_rules_defaults(kg_rules *r);

/* 把规则写进 JSON / 从 JSON 读出 */
kg_json *kg_rules_to_json(const kg_rules *r);
int      kg_rules_from_json(kg_json *j, kg_rules *r);

/* 当前是否处于"应锁定"的时段 */
int  kg_in_schedule(const kg_rules *r, int minute_of_day);
#ifdef __cplusplus
}
#endif

#endif /* KG_CONFIG_H */
