/*
 * kg_config.c  —  规则集持久化
 */
#include "kg_config.h"

void kg_rules_defaults(kg_rules *r)
{
    memset(r, 0, sizeof(*r));
    r->lock_enabled    = 1;
    kg_strlcpy(r->lock_title, "你的电脑已被锁定", sizeof(r->lock_title));
    kg_strlcpy(r->lock_note,
               "家长已锁定此设备。如需使用，请联系家长。",
               sizeof(r->lock_note));
    r->minimize_others = 1;
    r->inject_enabled  = 0;
    r->kill_enabled    = 1;
    r->schedule_enabled = 0;
    r->lock_start_min  = 20 * 60;   /* 20:00 */
    r->lock_end_min    = 22 * 60;   /* 22:00 */
    r->heartbeat_sec   = 15;
}

kg_json *kg_rules_to_json(const kg_rules *r)
{
    kg_json *root = kg_json_new_obj();
    if (!root) return NULL;
    kg_json_set(root, "lock_enabled",    kg_json_new_bool(r->lock_enabled));
    kg_json_set(root, "lock_title",      kg_json_new_str(r->lock_title));
    kg_json_set(root, "lock_note",       kg_json_new_str(r->lock_note));
    kg_json_set(root, "minimize_others", kg_json_new_bool(r->minimize_others));
    kg_json_set(root, "inject_enabled",  kg_json_new_bool(r->inject_enabled));
    kg_json_set(root, "kill_enabled",    kg_json_new_bool(r->kill_enabled));
    kg_json_set(root, "schedule_enabled",kg_json_new_bool(r->schedule_enabled));
    kg_json_set(root, "lock_start_min",  kg_json_new_num(r->lock_start_min));
    kg_json_set(root, "lock_end_min",    kg_json_new_num(r->lock_end_min));
    kg_json_set(root, "heartbeat_sec",   kg_json_new_num(r->heartbeat_sec));

    kg_json *arr = kg_json_new_arr();
    for (int i = 0; i < r->kill_count; i++) {
        kg_json *it = kg_json_new_obj();
        kg_json_set(it, "exe",     kg_json_new_str(r->kills[i].exe));
        kg_json_set(it, "display", kg_json_new_str(r->kills[i].display));
        kg_json_push(arr, it);
    }
    kg_json_set(root, "kills", arr);
    return root;
}

int kg_rules_from_json(kg_json *j, kg_rules *r)
{
    if (!j || j->type != KG_JSON_OBJ) return -1;
    kg_rules_defaults(r);
    r->lock_enabled    = kg_json_bool(j, "lock_enabled", r->lock_enabled);
    r->minimize_others = kg_json_bool(j, "minimize_others", r->minimize_others);
    r->inject_enabled  = kg_json_bool(j, "inject_enabled", r->inject_enabled);
    r->kill_enabled    = kg_json_bool(j, "kill_enabled", r->kill_enabled);
    r->schedule_enabled= kg_json_bool(j, "schedule_enabled", r->schedule_enabled);
    r->lock_start_min  = kg_json_int(j, "lock_start_min", r->lock_start_min);
    r->lock_end_min    = kg_json_int(j, "lock_end_min", r->lock_end_min);
    r->heartbeat_sec   = kg_json_int(j, "heartbeat_sec", r->heartbeat_sec);
    if (r->heartbeat_sec < 5)   r->heartbeat_sec = 5;
    if (r->heartbeat_sec > 600) r->heartbeat_sec = 600;

    const char *t = kg_json_str(j, "lock_title", NULL);
    if (t) kg_strlcpy(r->lock_title, t, sizeof(r->lock_title));
    t = kg_json_str(j, "lock_note", NULL);
    if (t) kg_strlcpy(r->lock_note, t, sizeof(r->lock_note));

    kg_json *arr = kg_json_arr(j, "kills");
    r->kill_count = 0;
    if (arr) {
        int n = kg_json_arr_count(arr);
        for (int i = 0; i < n && r->kill_count < KG_MAX_KILL_ITEMS; i++) {
            kg_json *it = kg_json_arr_at(arr, i);
            if (!it) continue;
            const char *exe = kg_json_str(it, "exe", NULL);
            if (!exe || !*exe) continue;
            kg_kill_item *k = &r->kills[r->kill_count++];
            kg_strlcpy(k->exe, exe, sizeof(k->exe));
            const char *dp = kg_json_str(it, "display", "");
            kg_strlcpy(k->display, (*dp ? dp : exe), sizeof(k->display));
        }
    }
    return 0;
}

static char *rules_path(void)
{
    static char path[KG_PATH_MAX];
    if (!path[0]) {
        char dir[KG_PATH_MAX];
        kg_appdata_dir(dir, sizeof(dir));
        kg_path_join(path, sizeof(path), dir, "rules.json");
    }
    return path;
}

int kg_rules_load(kg_rules *r)
{
    char *txt = kg_read_file(rules_path(), NULL);
    if (!txt) { kg_rules_defaults(r); return 1; }
    char err[128];
    kg_json *j = kg_json_parse(txt, err, sizeof(err));
    free(txt);
    if (!j) {
        kg_logf(KG_LOG_WARN, "rules.json 解析失败(%s)，用默认值", err);
        kg_rules_defaults(r);
        return 1;
    }
    kg_rules_from_json(j, r);
    kg_json_free(j);
    return 0;
}

int kg_rules_save(const kg_rules *r)
{
    char dir[KG_PATH_MAX];
    kg_appdata_dir(dir, sizeof(dir));
    kg_ensure_dir(dir);

    kg_json *j = kg_rules_to_json(r);
    if (!j) return -1;
    char *txt = kg_json_dump(j);
    kg_json_free(j);
    if (!txt) return -1;
    int r2 = kg_write_file(rules_path(), txt, strlen(txt));
    free(txt);
    return r2 ? 0 : -1;
}

int kg_in_schedule(const kg_rules *r, int minute_of_day)
{
    if (!r->schedule_enabled) return 0;
    int s = r->lock_start_min, e = r->lock_end_min;
    if (s < 0) s = 0;
    if (e < 0) e = 0;
    if (s == e) return 0;
    if (s < e) return minute_of_day >= s && minute_of_day < e;
    /* 跨午夜，例如 22:00 -> 06:00 */
    return minute_of_day >= s || minute_of_day < e;
}
