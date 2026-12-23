/*
 * kg_common.c  —  公共实现：动态缓冲、极简 JSON、日志、工具函数
 */
#include "kg_common.h"
#include <stdarg.h>
#include <ctype.h>
#include <math.h>
#include <shlobj.h>

/* ================================================================== *
 *  动态字符串缓冲
 * ================================================================== */
void kg_buf_init(kg_buf *b)
{
    b->data = NULL; b->len = 0; b->cap = 0;
}

static int kg_buf_reserve(kg_buf *b, size_t need)
{
    if (b->cap - b->len >= need + 1) return 0;
    size_t cap = b->cap ? b->cap : 256;
    while (cap - b->len < need + 1) {
        if (cap > (size_t)1 << 30) return -1;       /* 防止溢出 */
        cap *= 2;
    }
    char *p = (char *)realloc(b->data, cap);
    if (!p) return -1;
    b->data = p; b->cap = cap;
    return 0;
}

int kg_buf_append(kg_buf *b, const void *data, size_t n)
{
    if (kg_buf_reserve(b, n) != 0) return -1;
    memcpy(b->data + b->len, data, n);
    b->len += n;
    b->data[b->len] = '\0';
    return 0;
}

int kg_buf_puts(kg_buf *b, const char *s)
{
    return kg_buf_append(b, s, strlen(s));
}

int kg_buf_printf(kg_buf *b, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char stackbuf[1024];
    int n = vsnprintf(stackbuf, sizeof(stackbuf), fmt, ap);
    va_end(ap);
    if (n < 0) return -1;
    if ((size_t)n < sizeof(stackbuf))
        return kg_buf_append(b, stackbuf, (size_t)n);

    char *heap = (char *)malloc((size_t)n + 1);
    if (!heap) return -1;
    va_start(ap, fmt);
    vsnprintf(heap, (size_t)n + 1, fmt, ap);
    va_end(ap);
    int r = kg_buf_append(b, heap, (size_t)n);
    free(heap);
    return r;
}

void kg_buf_free(kg_buf *b)
{
    free(b->data);
    b->data = NULL; b->len = b->cap = 0;
}

/* ================================================================== *
 *  JSON
 * ================================================================== */
typedef struct {
    const char *p;
    const char *end;
    char       *err;
    size_t      errsz;
    int         depth;
} jctx;

#define JSON_MAX_DEPTH 64

static kg_json *jparse_value(jctx *c);

static void jerr(jctx *c, const char *msg)
{
    if (c->err && c->errsz && !c->err[0]) {
        snprintf(c->err, c->errsz, "%s", msg);
    }
}

static void jskip_ws(jctx *c)
{
    while (c->p < c->end &&
           (*c->p == ' ' || *c->p == '\t' || *c->p == '\r' || *c->p == '\n'))
        c->p++;
}

static kg_json *jnode(kg_json_type t)
{
    kg_json *v = (kg_json *)calloc(1, sizeof(kg_json));
    if (v) v->type = t;
    return v;
}

/* 读取 \uXXXX，输出 UTF-8 */
static int jpush_utf8(kg_buf *out, unsigned cp)
{
    char t[4];
    if (cp < 0x80) {
        t[0] = (char)cp;
        return kg_buf_append(out, t, 1);
    } else if (cp < 0x800) {
        t[0] = (char)(0xC0 | (cp >> 6));
        t[1] = (char)(0x80 | (cp & 0x3F));
        return kg_buf_append(out, t, 2);
    } else if (cp < 0x10000) {
        t[0] = (char)(0xE0 | (cp >> 12));
        t[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        t[2] = (char)(0x80 | (cp & 0x3F));
        return kg_buf_append(out, t, 3);
    }
    t[0] = (char)(0xF0 | (cp >> 18));
    t[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    t[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    t[3] = (char)(0x80 | (cp & 0x3F));
    return kg_buf_append(out, t, 4);
}

static int jhex4(const char *s, unsigned *out)
{
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        char c = s[i];
        v <<= 4;
        if (c >= '0' && c <= '9')      v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        else return -1;
    }
    *out = v;
    return 0;
}

/* 解析字符串，调用方保证 p 指向 '"' */
static char *jparse_string_raw(jctx *c)
{
    if (c->p >= c->end || *c->p != '"') { jerr(c, "期望字符串"); return NULL; }
    c->p++;
    kg_buf b; kg_buf_init(&b);
    while (c->p < c->end) {
        char ch = *c->p++;
        if (ch == '"') {
            if (!b.data) { kg_buf_append(&b, "", 0); }
            return b.data ? b.data : (char *)calloc(1, 1);
        }
        if (ch != '\\') {
            kg_buf_append(&b, &ch, 1);
            continue;
        }
        if (c->p >= c->end) break;
        char e = *c->p++;
        switch (e) {
            case '"':  kg_buf_append(&b, "\"", 1); break;
            case '\\': kg_buf_append(&b, "\\", 1); break;
            case '/':  kg_buf_append(&b, "/", 1);  break;
            case 'b':  kg_buf_append(&b, "\b", 1); break;
            case 'f':  kg_buf_append(&b, "\f", 1); break;
            case 'n':  kg_buf_append(&b, "\n", 1); break;
            case 'r':  kg_buf_append(&b, "\r", 1); break;
            case 't':  kg_buf_append(&b, "\t", 1); break;
            case 'u': {
                unsigned cp;
                if (c->end - c->p < 4 || jhex4(c->p, &cp) != 0) {
                    jerr(c, "\\u 转义非法"); kg_buf_free(&b); return NULL;
                }
                c->p += 4;
                /* 代理对 */
                if (cp >= 0xD800 && cp <= 0xDBFF &&
                    c->end - c->p >= 6 && c->p[0] == '\\' && c->p[1] == 'u') {
                    unsigned lo;
                    if (jhex4(c->p + 2, &lo) == 0 && lo >= 0xDC00 && lo <= 0xDFFF) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        c->p += 6;
                    }
                }
                jpush_utf8(&b, cp);
                break;
            }
            default:
                jerr(c, "非法转义"); kg_buf_free(&b); return NULL;
        }
    }
    jerr(c, "字符串未闭合");
    kg_buf_free(&b);
    return NULL;
}

static kg_json *jparse_value(jctx *c)
{
    if (++c->depth > JSON_MAX_DEPTH) { jerr(c, "嵌套过深"); c->depth--; return NULL; }
    jskip_ws(c);
    if (c->p >= c->end) { jerr(c, "内容意外结束"); c->depth--; return NULL; }

    kg_json *v = NULL;
    char ch = *c->p;

    if (ch == '{') {
        c->p++;
        v = jnode(KG_JSON_OBJ);
        if (!v) { c->depth--; return NULL; }
        jskip_ws(c);
        if (c->p < c->end && *c->p == '}') { c->p++; c->depth--; return v; }
        for (;;) {
            jskip_ws(c);
            char *key = jparse_string_raw(c);
            if (!key) goto obj_fail;
            jskip_ws(c);
            if (c->p >= c->end || *c->p != ':') { free(key); jerr(c, "期望 ':'"); goto obj_fail; }
            c->p++;
            kg_json *val = jparse_value(c);
            if (!val) { free(key); goto obj_fail; }
            kg_json *old = (kg_json *)kg_json_get(v, key);
            if (old) kg_json_free(old);
            kg_json_set(v, key, val);
            free(key);
            jskip_ws(c);
            if (c->p < c->end && *c->p == ',') { c->p++; continue; }
            if (c->p < c->end && *c->p == '}') { c->p++; break; }
            jerr(c, "对象缺少 ',' 或 '}'");
            goto obj_fail;
        }
        c->depth--;
        return v;
    obj_fail:
        kg_json_free(v);
        c->depth--;
        return NULL;
    }

    if (ch == '[') {
        c->p++;
        v = jnode(KG_JSON_ARR);
        if (!v) { c->depth--; return NULL; }
        jskip_ws(c);
        if (c->p < c->end && *c->p == ']') { c->p++; c->depth--; return v; }
        for (;;) {
            kg_json *item = jparse_value(c);
            if (!item) goto arr_fail;
            kg_json_push(v, item);
            jskip_ws(c);
            if (c->p < c->end && *c->p == ',') { c->p++; continue; }
            if (c->p < c->end && *c->p == ']') { c->p++; break; }
            jerr(c, "数组缺少 ',' 或 ']'");
            goto arr_fail;
        }
        c->depth--;
        return v;
    arr_fail:
        kg_json_free(v);
        c->depth--;
        return NULL;
    }

    if (ch == '"') {
        char *s = jparse_string_raw(c);
        if (!s) { c->depth--; return NULL; }
        v = jnode(KG_JSON_STR);
        if (!v) { free(s); c->depth--; return NULL; }
        v->u.str = s;
        c->depth--;
        return v;
    }

    if ((size_t)(c->end - c->p) >= 4 && memcmp(c->p, "true", 4) == 0) {
        c->p += 4; v = jnode(KG_JSON_BOOL); if (v) v->u.b = 1; c->depth--; return v;
    }
    if ((size_t)(c->end - c->p) >= 5 && memcmp(c->p, "false", 5) == 0) {
        c->p += 5; v = jnode(KG_JSON_BOOL); if (v) v->u.b = 0; c->depth--; return v;
    }
    if ((size_t)(c->end - c->p) >= 4 && memcmp(c->p, "null", 4) == 0) {
        c->p += 4; v = jnode(KG_JSON_NULL); c->depth--; return v;
    }

    if (ch == '-' || (ch >= '0' && ch <= '9')) {
        char tmp[64];
        size_t n = 0;
        while (c->p < c->end && n + 1 < sizeof(tmp) &&
               (isdigit((unsigned char)*c->p) || *c->p == '-' || *c->p == '+' ||
                *c->p == '.' || *c->p == 'e' || *c->p == 'E')) {
            tmp[n++] = *c->p++;
        }
        tmp[n] = '\0';
        char *stop = NULL;
        double d = strtod(tmp, &stop);
        if (stop == tmp) { jerr(c, "非法数字"); c->depth--; return NULL; }
        v = jnode(KG_JSON_NUM);
        if (v) v->u.num = d;
        c->depth--;
        return v;
    }

    jerr(c, "无法识别的 token");
    c->depth--;
    return NULL;
}

kg_json *kg_json_parse(const char *text, char *err, size_t errsz)
{
    if (err && errsz) err[0] = '\0';
    if (!text) return NULL;
    jctx c;
    c.p = text; c.end = text + strlen(text);
    c.err = err; c.errsz = errsz; c.depth = 0;
    kg_json *v = jparse_value(&c);
    if (!v) return NULL;
    jskip_ws(&c);
    if (c.p != c.end) {
        jerr(&c, "尾部有多余内容");
        kg_json_free(v);
        return NULL;
    }
    return v;
}

void kg_json_free(kg_json *v)
{
    if (!v) return;
    switch (v->type) {
    case KG_JSON_STR:
        free(v->u.str);
        break;
    case KG_JSON_ARR:
        for (int i = 0; i < v->u.arr.count; i++) kg_json_free(v->u.arr.items[i]);
        free(v->u.arr.items);
        break;
    case KG_JSON_OBJ:
        for (int i = 0; i < v->u.obj.count; i++) {
            free(v->u.obj.keys[i]);
            kg_json_free(v->u.obj.vals[i]);
        }
        free(v->u.obj.keys);
        free(v->u.obj.vals);
        break;
    default:
        break;
    }
    free(v);
}

kg_json *kg_json_get(const kg_json *obj, const char *key)
{
    if (!obj || obj->type != KG_JSON_OBJ || !key) return NULL;
    for (int i = 0; i < obj->u.obj.count; i++)
        if (strcmp(obj->u.obj.keys[i], key) == 0) return obj->u.obj.vals[i];
    return NULL;
}

const char *kg_json_str(const kg_json *obj, const char *key, const char *def)
{
    kg_json *v = kg_json_get(obj, key);
    return (v && v->type == KG_JSON_STR) ? v->u.str : def;
}

int kg_json_int(const kg_json *obj, const char *key, int def)
{
    kg_json *v = kg_json_get(obj, key);
    if (!v) return def;
    if (v->type == KG_JSON_NUM) return (int)v->u.num;
    if (v->type == KG_JSON_BOOL) return v->u.b;
    if (v->type == KG_JSON_STR) return (int)strtol(v->u.str, NULL, 10);
    return def;
}

int kg_json_bool(const kg_json *obj, const char *key, int def)
{
    kg_json *v = kg_json_get(obj, key);
    if (!v) return def;
    if (v->type == KG_JSON_BOOL) return v->u.b;
    if (v->type == KG_JSON_NUM)  return v->u.num != 0;
    return def;
}

kg_json *kg_json_arr(const kg_json *obj, const char *key)
{
    kg_json *v = kg_json_get(obj, key);
    return (v && v->type == KG_JSON_ARR) ? v : NULL;
}

int kg_json_arr_count(const kg_json *v)
{
    return (v && v->type == KG_JSON_ARR) ? v->u.arr.count : 0;
}

kg_json *kg_json_arr_at(const kg_json *v, int idx)
{
    if (!v || v->type != KG_JSON_ARR || idx < 0 || idx >= v->u.arr.count) return NULL;
    return v->u.arr.items[idx];
}

kg_json *kg_json_new_obj(void)  { return jnode(KG_JSON_OBJ); }
kg_json *kg_json_new_arr(void)  { return jnode(KG_JSON_ARR); }

kg_json *kg_json_new_str(const char *s)
{
    kg_json *v = jnode(KG_JSON_STR);
    if (v) v->u.str = kg_strdup(s ? s : "");
    return v;
}

kg_json *kg_json_new_num(double d)
{
    kg_json *v = jnode(KG_JSON_NUM);
    if (v) v->u.num = d;
    return v;
}

kg_json *kg_json_new_bool(int b)
{
    kg_json *v = jnode(KG_JSON_BOOL);
    if (v) v->u.b = b ? 1 : 0;
    return v;
}

void kg_json_set(kg_json *obj, const char *key, kg_json *val)
{
    if (!obj || obj->type != KG_JSON_OBJ || !key) { kg_json_free(val); return; }
    for (int i = 0; i < obj->u.obj.count; i++) {
        if (strcmp(obj->u.obj.keys[i], key) == 0) {
            kg_json_free(obj->u.obj.vals[i]);
            obj->u.obj.vals[i] = val;
            return;
        }
    }
    char **nk = (char **)realloc(obj->u.obj.keys, sizeof(char *) * (size_t)(obj->u.obj.count + 1));
    if (!nk) { kg_json_free(val); return; }
    obj->u.obj.keys = nk;
    kg_json **nv = (kg_json **)realloc(obj->u.obj.vals, sizeof(kg_json *) * (size_t)(obj->u.obj.count + 1));
    if (!nv) { kg_json_free(val); return; }
    obj->u.obj.vals = nv;
    obj->u.obj.keys[obj->u.obj.count] = kg_strdup(key);
    obj->u.obj.vals[obj->u.obj.count] = val;
    obj->u.obj.count++;
}

void kg_json_push(kg_json *arr, kg_json *val)
{
    if (!arr || arr->type != KG_JSON_ARR) { kg_json_free(val); return; }
    kg_json **nv = (kg_json **)realloc(arr->u.arr.items, sizeof(kg_json *) * (size_t)(arr->u.arr.count + 1));
    if (!nv) { kg_json_free(val); return; }
    arr->u.arr.items = nv;
    arr->u.arr.items[arr->u.arr.count++] = val;
}

static void dump_string(kg_buf *b, const char *s)
{
    kg_buf_append(b, "\"", 1);
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
        case '"':  kg_buf_append(b, "\\\"", 2); break;
        case '\\': kg_buf_append(b, "\\\\", 2); break;
        case '\n': kg_buf_append(b, "\\n", 2);  break;
        case '\r': kg_buf_append(b, "\\r", 2);  break;
        case '\t': kg_buf_append(b, "\\t", 2);  break;
        case '\b': kg_buf_append(b, "\\b", 2);  break;
        case '\f': kg_buf_append(b, "\\f", 2);  break;
        default:
            if (*p < 0x20) kg_buf_printf(b, "\\u%04x", *p);
            else           kg_buf_append(b, p, 1);
        }
    }
    kg_buf_append(b, "\"", 1);
}

static void dump_value(kg_buf *b, const kg_json *v)
{
    if (!v) { kg_buf_puts(b, "null"); return; }
    switch (v->type) {
    case KG_JSON_NULL: kg_buf_puts(b, "null"); break;
    case KG_JSON_BOOL: kg_buf_puts(b, v->u.b ? "true" : "false"); break;
    case KG_JSON_NUM: {
        double d = v->u.num;
        if (d == (double)(long long)d && fabs(d) < 1e15)
            kg_buf_printf(b, "%lld", (long long)d);
        else
            kg_buf_printf(b, "%.10g", d);
        break;
    }
    case KG_JSON_STR: dump_string(b, v->u.str); break;
    case KG_JSON_ARR:
        kg_buf_append(b, "[", 1);
        for (int i = 0; i < v->u.arr.count; i++) {
            if (i) kg_buf_append(b, ",", 1);
            dump_value(b, v->u.arr.items[i]);
        }
        kg_buf_append(b, "]", 1);
        break;
    case KG_JSON_OBJ:
        kg_buf_append(b, "{", 1);
        for (int i = 0; i < v->u.obj.count; i++) {
            if (i) kg_buf_append(b, ",", 1);
            dump_string(b, v->u.obj.keys[i]);
            kg_buf_append(b, ":", 1);
            dump_value(b, v->u.obj.vals[i]);
        }
        kg_buf_append(b, "}", 1);
        break;
    }
}

char *kg_json_dump(const kg_json *v)
{
    kg_buf b; kg_buf_init(&b);
    dump_value(&b, v);
    if (!b.data) b.data = kg_strdup("");
    return b.data;
}

/* ================================================================== *
 *  日志
 * ================================================================== */
static char  g_log_tag[32] = "kg";
static char  g_log_file[KG_PATH_MAX] = "";
static HANDLE g_log_file_h = INVALID_HANDLE_VALUE;
static kg_loglevel g_log_level = KG_LOG_INFO;
static CRITICAL_SECTION g_log_lock;
static BOOL g_log_lock_init = FALSE;

void kg_log_init(const char *tag, const char *file)
{
    if (tag)  { kg_strlcpy(g_log_tag, tag, sizeof(g_log_tag)); }
    if (file) {
        kg_strlcpy(g_log_file, file, sizeof(g_log_file));
        g_log_file_h = CreateFileA(g_log_file, FILE_APPEND_DATA,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    }
    if (!g_log_lock_init) { InitializeCriticalSection(&g_log_lock); g_log_lock_init = TRUE; }
}

void kg_log_set_level(kg_loglevel lv) { g_log_level = lv; }

void kg_logf(kg_loglevel lv, const char *fmt, ...)
{
    if (lv < g_log_level) return;
    char body[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(body, sizeof(body), fmt, ap);
    va_end(ap);

    SYSTEMTIME st;
    GetLocalTime(&st);
    char line[2300];
    int n = snprintf(line, sizeof(line), "[%02d:%02d:%02d.%03d][%s][%s] %s\r\n",
                     st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                     g_log_tag,
                     lv == KG_LOG_ERR ? "ERR" : lv == KG_LOG_WARN ? "WRN" :
                     lv == KG_LOG_INFO ? "INF" : "DBG",
                     body);
    if (n <= 0) return;

    if (g_log_lock_init) EnterCriticalSection(&g_log_lock);
    OutputDebugStringA(line);
    if (g_log_file_h != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(g_log_file_h, line, (DWORD)n, &written, NULL);
    }
    if (g_log_lock_init) LeaveCriticalSection(&g_log_lock);
}

/* ================================================================== *
 *  工具
 * ================================================================== */
void kg_sleep_ms(DWORD ms) { Sleep(ms); }

char *kg_strdup(const char *s)
{
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

void kg_strlcpy(char *dst, const char *src, size_t n)
{
    if (!dst || !n) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t len = strlen(src);
    if (len >= n) len = n - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

int kg_streq_ci(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        a++; b++;
    }
    return *a == *b;
}

char *kg_path_join(char *out, size_t outsz, const char *a, const char *b)
{
    if (!out || !outsz) return out;
    if (!a || !*a) { kg_strlcpy(out, b ? b : "", outsz); return out; }
    if (!b || !*b) { kg_strlcpy(out, a, outsz); return out; }
    size_t la = strlen(a);
    int need_sep = (la > 0 && a[la - 1] != '\\' && a[la - 1] != '/');
    snprintf(out, outsz, "%s%s%s", a, need_sep ? "\\" : "", b);
    return out;
}

char *kg_appdata_dir(char *out, size_t outsz)
{
    char base[KG_PATH_MAX];
    if (!SHGetFolderPathA(NULL, CSIDL_COMMON_APPDATA, NULL, 0, base)) {
        kg_strlcpy(base, "C:\\ProgramData", sizeof(base));
    }
    snprintf(out, outsz, "%s\\%s", base, KG_APP_NAME);
    return out;
}

char *kg_exe_dir(char *out, size_t outsz)
{
    DWORD n = GetModuleFileNameA(NULL, out, (DWORD)outsz);
    if (!n || n >= outsz) { out[0] = '\0'; return out; }
    char *slash = strrchr(out, '\\');
    if (slash) *slash = '\0';
    return out;
}

BOOL kg_file_exists(const char *path)
{
    return path && *path && GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}

BOOL kg_write_file(const char *path, const void *data, size_t n)
{
    HANDLE h = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    DWORD w = 0;
    BOOL ok = WriteFile(h, data, (DWORD)n, &w, NULL);
    CloseHandle(h);
    return ok && w == n;
}

char *kg_read_file(const char *path, size_t *outlen)
{
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    DWORD size = GetFileSize(h, NULL);
    if (size == INVALID_FILE_SIZE || size == 0) { CloseHandle(h); return kg_strdup(""); }
    char *buf = (char *)malloc((size_t)size + 1);
    if (!buf) { CloseHandle(h); return NULL; }
    DWORD read = 0;
    BOOL ok = ReadFile(h, buf, size, &read, NULL);
    CloseHandle(h);
    if (!ok) { free(buf); return NULL; }
    buf[read] = '\0';
    if (outlen) *outlen = read;
    return buf;
}

BOOL kg_ensure_dir(const char *path)
{
    if (!path || !*path) return FALSE;
    if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) return TRUE;
    char tmp[KG_PATH_MAX];
    kg_strlcpy(tmp, path, sizeof(tmp));
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '\\') {
            *p = '\0';
            CreateDirectoryA(tmp, NULL);
            *p = '\\';
        }
    }
    return CreateDirectoryA(tmp, NULL) || GetFileAttributesA(tmp) != INVALID_FILE_ATTRIBUTES;
}

BOOL kg_is_admin(void)
{
    BOOL admin = FALSE;
    SID_IDENTIFIER_AUTHORITY ntAuth = SECURITY_NT_AUTHORITY;
    PSID adminGroup = NULL;
    if (!AllocateAndInitializeSid(&ntAuth, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                   DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &adminGroup))
        return FALSE;
    if (!CheckTokenMembership(NULL, adminGroup, &admin)) admin = FALSE;
    FreeSid(adminGroup);
    return admin;
}

ULONGLONG kg_now_ms(void)
{
    return (ULONGLONG)GetTickCount64();
}

HANDLE kg_single_instance(const char *name)
{
    char mu[128];
    snprintf(mu, sizeof(mu), "Global\\%s_%s", KG_APP_NAME, name ? name : "inst");
    HANDLE h = CreateMutexA(NULL, TRUE, mu);
    if (!h) return NULL;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(h);
        return NULL;
    }
    return h;
}
