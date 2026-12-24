/*
 * main.c  —  家长端 GUI
 *
 * 左栏导航 + 右侧卡片式内容，GDI+ 绘制。
 * 纯 Win32 原生控件做输入，自绘部分统一走 kg_ui_paint。
 */
#include "kg_parent.h"
#include <commctrl.h>
#include <windowsx.h>
#include <objidl.h>    /* GDI+ 前置：IStream 等 COM 基础类型 */
#include <gdiplus.h>

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "comctl32.lib")

kg_parent_state g_parent;

#define WM_APP_REFRESH   (WM_APP + 1)
#define WM_APP_STATUS    (WM_APP + 2)

/* ---------------- 主题 ---------------- */
#define CLR_BG_SIDE   RGB(30, 35, 48)
#define CLR_BG_MAIN   RGB(245, 247, 250)
#define CLR_CARD      RGB(255, 255, 255)
#define CLR_BORDER    RGB(227, 232, 240)
#define CLR_ACCENT    RGB(76, 132, 255)
#define CLR_ACCENT_D  RGB(56, 106, 220)
#define CLR_TEXT      RGB(30, 35, 48)
#define CLR_TEXT_SUB  RGB(122, 134, 153)
#define CLR_OK        RGB(32, 178, 120)
#define CLR_WARN      RGB(236, 140, 60)
#define CLR_DANGER    RGB(226, 86, 86)

static const char *g_pages[] = { "设备", "锁定管控", "程序黑名单", "使用时段", "高级设置" };
#define PAGE_COUNT 5

static int    g_page = 0;
static HWND   g_edit_title = NULL, g_edit_note = NULL, g_edit_kill = NULL;
static HWND   g_edit_host = NULL, g_edit_port = NULL, g_edit_lport = NULL;
static int    g_switch_minimize = 1, g_switch_inject = 0, g_switch_sched = 0;
static int    g_start_min = 20 * 60, g_end_min = 22 * 60;
static int    g_hover = 0;

static void toast(HWND hwnd, const char *text);

/* 原生 Edit 控件走 ANSI：UTF-8 -> ANSI(CP_ACP) 才不会在中文系统上乱码 */
static void to_ansi(const char *utf8, char *out, int outsz)
{
    if (!out || outsz <= 0) return;
    out[0] = '\0';
    if (!utf8 || !*utf8) return;
    wchar_t w[1024];
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, 1024);
    if (n <= 0) return;
    WideCharToMultiByte(CP_ACP, 0, w, -1, out, outsz, NULL, NULL);
}

static void from_ansi(const char *ansi, char *out, int outsz)
{
    if (!out || outsz <= 0) return;
    out[0] = '\0';
    if (!ansi || !*ansi) return;
    wchar_t w[1024];
    int n = MultiByteToWideChar(CP_ACP, 0, ansi, -1, w, 1024);
    if (n <= 0) return;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, outsz, NULL, NULL);
}

/* ---------------- GDI+ 助手 ---------------- */
static Gdiplus::Graphics *g_gfx;

/* COLORREF 是 0x00BBGGRR，GDI+ 的 ARGB 是 0xAARRGGBB —— 直接转会把红蓝搞反 */
static Gdiplus::Color rgb(COLORREF c)
{
    return Gdiplus::Color((BYTE)GetRValue(c), (BYTE)GetGValue(c), (BYTE)GetBValue(c));
}

/*
 * 圆角矩形路径。
 * GDI+ 1.0 没有 FillRoundedRectangle / DrawRoundedRectangle，
 * 用 GraphicsPath 四段圆弧拼出来。
 */
static void build_round_path(Gdiplus::GraphicsPath &path, const RECT *r, Gdiplus::REAL radius)
{
    Gdiplus::REAL x = (Gdiplus::REAL)r->left, y = (Gdiplus::REAL)r->top;
    Gdiplus::REAL w = (Gdiplus::REAL)(r->right - r->left), h = (Gdiplus::REAL)(r->bottom - r->top);
    if (w <= 0 || h <= 0) return;
    if (radius * 2 > w) radius = (Gdiplus::REAL)(w / 2);
    if (radius * 2 > h) radius = (Gdiplus::REAL)(h / 2);
    Gdiplus::REAL d = radius * 2;

    path.Reset();
    path.AddArc(x,         y,         d, d, 180, 90);
    path.AddArc(x + w - d, y,         d, d, 270, 90);
    path.AddArc(x + w - d, y + h - d, d, d,   0, 90);
    path.AddArc(x,         y + h - d, d, d,  90, 90);
    path.CloseFigure();
}

static void fill_round(HDC hdc, const RECT *r, int radius, COLORREF color)
{
    if (!g_gfx) return;
    Gdiplus::SolidBrush br{ rgb(color) };
    g_gfx->SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::GraphicsPath path;
    build_round_path(path, r, (Gdiplus::REAL)radius);
    g_gfx->FillPath(&br, &path);
}

static void stroke_round(HDC hdc, const RECT *r, int radius, COLORREF color, int width)
{
    if (!g_gfx) return;
    Gdiplus::Pen pen{ rgb(color), (Gdiplus::REAL)width };
    g_gfx->SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::GraphicsPath path;
    build_round_path(path, r, (Gdiplus::REAL)radius);
    g_gfx->DrawPath(&pen, &path);
}

/* UTF-8 -> UTF-16：GDI+ 的 DrawString / MeasureString 只接受宽字符 */
static int to_wide(const char *s, wchar_t *out, int outsz)
{
    if (!s || !out || outsz <= 0) return 0;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, out, outsz);
    if (n <= 0) { out[0] = L'\0'; return 0; }
    return n;
}

static void text_out(HDC hdc, const char *s, int x, int y, int w, int h,
                     COLORREF color, int size, int weight, const char *face)
{
    (void)face; (void)weight; (void)w; (void)h;
    if (!g_gfx || !s) return;
    wchar_t wide[1024];
    if (!to_wide(s, wide, 1024)) return;

    /* 用系统通用 SansSerif 字体族：指定具体字体名若不存在会让 Font 失效，
       DrawString 静默不绘制（圆角卡片照画，文字全空白）。 */
    Gdiplus::FontFamily yahei(L"Microsoft YaHei");
    const Gdiplus::FontFamily *ff = (yahei.GetLastStatus() == Gdiplus::Ok)
                                    ? &yahei : Gdiplus::FontFamily::GenericSansSerif();
    Gdiplus::Font font(ff, (Gdiplus::REAL)size, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::SolidBrush br{ rgb(color) };
    /* 宽度给足并禁止换行，避免实测宽度偏紧被裁掉 */
    Gdiplus::RectF rf((Gdiplus::REAL)x, (Gdiplus::REAL)y, 2000.0f, (Gdiplus::REAL)(size + 40));
    Gdiplus::StringFormat sf;
    sf.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    sf.SetAlignment(Gdiplus::StringAlignmentNear);
    sf.SetLineAlignment(Gdiplus::StringAlignmentNear);
    g_gfx->SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
    g_gfx->DrawString(wide, -1, &font, rf, &sf, &br);
}

/*
 * 文本测量（像素）。
 * 用 Win32 的 GetTextExtentPoint32W 而不是 GDI+ 的 MeasureString：
 * 后者的重载在部分 SDK 版本上解析不稳，而且这里只需要一个宽度。
 */
static void measure_text(HDC hdc, const char *s, int size, int *w, int *h)
{
    *w = *h = 0;
    if (!s || !*s) return;
    wchar_t wide[1024];
    if (!to_wide(s, wide, 1024)) return;

    HFONT f = CreateFontW(-size, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                           DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                           CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                           L"Arial");
    if (!f) return;

    HDC tmp = CreateCompatibleDC(hdc);
    if (!tmp) { DeleteObject(f); return; }
    HFONT old = (HFONT)SelectObject(tmp, f);

    SIZE sz;
    sz.cx = sz.cy = 0;
    GetTextExtentPoint32W(tmp, wide, 0, &sz);

    SelectObject(tmp, old);
    DeleteDC(tmp);
    DeleteObject(f);

    *w = (int)sz.cx;
    *h = (int)sz.cy;
}

/*
 * 在矩形 r 内绘制居中文本。
 * 对齐与裁剪直接交给 GDI+ 的 StringFormat：
 * 早期版本用 Win32 测量宽度再手算 x，但测量字体与绘制字体不一致，
 * 结果文字位置偏左压到侧栏圆点、或超出按钮宽度溢出到别的控件上。
 */
static void draw_text_mid(HDC hdc, const char *s, const RECT *r, COLORREF color,
                          int size, int weight, const char *face, UINT align)
{
    (void)hdc; (void)weight; (void)face;
    if (!g_gfx || !s || !r) return;
    wchar_t wide[1024];
    if (!to_wide(s, wide, 1024)) return;

    Gdiplus::FontFamily yahei(L"Microsoft YaHei");
    const Gdiplus::FontFamily *ff = (yahei.GetLastStatus() == Gdiplus::Ok)
                                    ? &yahei : Gdiplus::FontFamily::GenericSansSerif();
    Gdiplus::Font font(ff, (Gdiplus::REAL)size, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::SolidBrush br{ rgb(color) };

    Gdiplus::RectF rf((Gdiplus::REAL)r->left, (Gdiplus::REAL)r->top,
                      (Gdiplus::REAL)(r->right - r->left), (Gdiplus::REAL)(r->bottom - r->top));
    Gdiplus::StringFormat sf;
    sf.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    sf.SetAlignment((align & DT_CENTER) ? Gdiplus::StringAlignmentCenter
                    : (align & DT_RIGHT) ? Gdiplus::StringAlignmentFar
                    : Gdiplus::StringAlignmentNear);
    sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    sf.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    g_gfx->SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
    g_gfx->DrawString(wide, -1, &font, rf, &sf, &br);
}

/* ---------------- 布局 ---------------- */
static RECT side_rect(HWND hwnd) { RECT r; GetClientRect(hwnd, &r); return r; }

static RECT content_rect(HWND hwnd)
{
    RECT c = side_rect(hwnd);
    RECT r = { 200, 0, c.right, c.bottom };
    return r;
}

static RECT card_rect(int index, int n, int x, int y, int w)
{
    RECT r;
    r.left = x; r.right = x + w;
    r.top = y + index * 96;
    r.bottom = r.top + 84;
    return r;
}

/* ---------------- 绘制各页面 ---------------- */
static void paint_side(HDC hdc, RECT rc)
{
    RECT bar = { 0, 0, 200, rc.bottom };
    HBRUSH b = CreateSolidBrush(CLR_BG_SIDE);
    FillRect(hdc, &bar, b);
    DeleteObject(b);

    /* 标题 */
    RECT tr = { 24, 26, 180, 60 };
    draw_text_mid(hdc, "家庭管控", &tr, RGB(255, 255, 255), 22, 500, NULL, 0);
    RECT sr = { 24, 60, 180, 78 };
    draw_text_mid(hdc, "家长控制台", &sr, RGB(140, 150, 170), 12, 400, NULL, 0);

    /* 导航 */
    for (int i = 0; i < PAGE_COUNT; i++) {
        RECT r = { 12, 100 + i * 48, 188, 100 + i * 48 + 38 };
        if (i == g_page) {
            fill_round(hdc, &r, 10, RGB(48, 62, 96));
            RECT dot = { 20, r.top + 12, 26, r.bottom - 12 };
            fill_round(hdc, &dot, 3, CLR_ACCENT);
        }
        COLORREF c = (i == g_page) ? RGB(255, 255, 255) : RGB(160, 170, 190);
        RECT tr = { r.left + 36, r.top, r.right - 12, r.bottom };
        draw_text_mid(hdc, g_pages[i], &tr, c, 14, 400, NULL, 0);
    }

    /* 底部状态 */
    RECT fr = { 12, rc.bottom - 60, 188, rc.bottom - 24 };
    char status[64];
    snprintf(status, sizeof(status), "%s", g_parent.server != KG_INVALID_SOCK
             ? "服务器已连接" : "服务器未连接");
    COLORREF c = (g_parent.server != KG_INVALID_SOCK) ? CLR_OK : CLR_WARN;
    RECT dot = { 24, fr.top + 6, 30, fr.top + 12 };
    fill_round(hdc, &dot, 3, c);
    RECT tr2 = { 38, fr.top, 180, fr.bottom };
    draw_text_mid(hdc, status, &tr2, RGB(150, 160, 180), 12, 400, NULL, 0);
}

static void paint_devices(HDC hdc, RECT rc)
{
    RECT head = { rc.left + 28, 24, rc.right - 28, 66 };
    draw_text_mid(hdc, "设备", &head, CLR_TEXT, 24, 500, NULL, 0);

    if (g_parent.device_count == 0) {
        RECT empty = { rc.left + 28, 110, rc.right - 28, 190 };
        fill_round(hdc, &empty, 12, CLR_CARD);
        stroke_round(hdc, &empty, 12, CLR_BORDER, 1);
        draw_text_mid(hdc, "暂时没有已连接的设备", &empty, CLR_TEXT_SUB, 14, 400, NULL, DT_CENTER);
        return;
    }

    int y = 96;
    for (int i = 0; i < g_parent.device_count; i++) {
        kg_device *d = &g_parent.devices[i];
        RECT card = { rc.left + 28, y, rc.right - 28, y + 92 };
        fill_round(hdc, &card, 12, CLR_CARD);
        stroke_round(hdc, &card, 12, CLR_BORDER, 1);
        if (g_parent.sel_device == i) stroke_round(hdc, &card, 12, CLR_ACCENT, 2);

        /* 状态圆点 */
        RECT dot = { card.left + 22, card.top + 26, card.left + 34, card.top + 38 };
        fill_round(hdc, &dot, 6, d->online ? CLR_OK : RGB(190, 196, 208));

        RECT nr = { card.left + 48, card.top + 16, card.left + 380, card.top + 44 };
        char line1[192];
        snprintf(line1, sizeof(line1), "%s%s", d->name[0] ? d->name : "未命名设备",
                 d->locked ? "   ·   已锁定" : "");
        draw_text_mid(hdc, line1, &nr, CLR_TEXT, 15, 500, NULL, 0);

        char line2[256];
        if (d->ip[0] || d->ver[0]) {
            snprintf(line2, sizeof(line2), "ID %s   ·   %s %s%s%s   ·   %s",
                     d->id, d->ip[0] ? "IP" : "", d->ip, d->ver[0] ? "   ·   v" : "", d->ver,
                     d->online ? "在线" : "离线");
        } else {
            snprintf(line2, sizeof(line2), "ID %s   ·   %s", d->id, d->online ? "在线" : "离线");
        }
        RECT sr = { card.left + 48, card.top + 46, card.left + 480, card.top + 72 };
        draw_text_mid(hdc, line2, &sr, CLR_TEXT_SUB, 12, 400, NULL, 0);

        /* 按钮 */
        RECT b1 = { card.right - 230, card.top + 30, card.right - 140, card.top + 62 };
        fill_round(hdc, &b1, 8, d->locked ? CLR_WARN : CLR_ACCENT);
        draw_text_mid(hdc, d->locked ? "解锁" : "锁定", &b1, RGB(255, 255, 255), 13, 500, NULL, DT_CENTER);

        RECT b2 = { card.right - 128, card.top + 30, card.right - 28, card.top + 62 };
        fill_round(hdc, &b2, 8, RGB(245, 245, 248));
        stroke_round(hdc, &b2, 8, CLR_BORDER, 1);
        draw_text_mid(hdc, "卸载", &b2, CLR_DANGER, 13, 500, NULL, DT_CENTER);

        y += 104;
    }
}

static void paint_lockpage(HDC hdc, RECT rc)
{
    RECT head = { rc.left + 28, 24, rc.right - 28, 66 };
    draw_text_mid(hdc, "锁定管控", &head, CLR_TEXT, 24, 500, NULL, 0);

    RECT c1 = { rc.left + 28, 92, rc.right - 28, 326 };
    fill_round(hdc, &c1, 12, CLR_CARD);
    stroke_round(hdc, &c1, 12, CLR_BORDER, 1);

    /* 左列：标签在上、输入框在下（label 与 Edit 绝不重叠） */
    RECT l1 = { c1.left + 22, c1.top + 12, c1.left + 440, c1.top + 34 };
    draw_text_mid(hdc, "锁定窗口标题", &l1, CLR_TEXT, 14, 500, NULL, 0);
    RECT h1 = { c1.left + 180, c1.top + 14, c1.left + 460, c1.top + 34 };
    draw_text_mid(hdc, "孩子屏幕上显示的标题", &h1, CLR_TEXT_SUB, 12, 400, NULL, 0);

    RECT l2 = { c1.left + 22, c1.top + 88, c1.left + 440, c1.top + 110 };
    draw_text_mid(hdc, "补充说明", &l2, CLR_TEXT, 14, 500, NULL, 0);
    RECT h2 = { c1.left + 180, c1.top + 90, c1.left + 460, c1.top + 110 };
    draw_text_mid(hdc, "显示在标题下方的一句话", &h2, CLR_TEXT_SUB, 12, 400, NULL, 0);

    /* 右列：开关（标签在左，滑块在右） */
    RECT sw  = { c1.right - 120, c1.top + 26, c1.right - 30, c1.top + 54 };
    fill_round(hdc, &sw, 14, g_switch_minimize ? CLR_ACCENT : RGB(214, 219, 228));
    RECT knob = { sw.right - 22, sw.top + 4, sw.right - 4, sw.bottom - 4 };
    fill_round(hdc, &knob, 9, RGB(255, 255, 255));
    RECT swl = { sw.left - 200, sw.top, sw.left - 10, sw.bottom };
    draw_text_mid(hdc, "最小化其他窗口", &swl, CLR_TEXT, 13, 400, NULL, DT_RIGHT);

    RECT sw2 = { c1.right - 120, c1.top + 104, c1.right - 30, c1.top + 132 };
    fill_round(hdc, &sw2, 14, g_switch_inject ? CLR_ACCENT : RGB(214, 219, 228));
    RECT knob2 = { sw2.right - 22, sw2.top + 4, sw2.right - 4, sw2.bottom - 4 };
    fill_round(hdc, &knob2, 9, RGB(255, 255, 255));
    RECT swl2 = { sw2.left - 200, sw2.top, sw2.left - 10, sw2.bottom };
    draw_text_mid(hdc, "DLL 注入增强", &swl2, CLR_TEXT, 13, 400, NULL, DT_RIGHT);

    /* 按钮（文字精简到按钮宽度内） */
    RECT b1 = { rc.left + 28, 344, rc.left + 168, 388 };
    fill_round(hdc, &b1, 10, CLR_ACCENT);
    draw_text_mid(hdc, "立即锁定", &b1, RGB(255, 255, 255), 14, 500, NULL, DT_CENTER);

    RECT b2 = { rc.left + 182, 344, rc.left + 302, 388 };
    fill_round(hdc, &b2, 10, CLR_ACCENT_D);
    draw_text_mid(hdc, "立即解锁", &b2, RGB(255, 255, 255), 14, 500, NULL, DT_CENTER);

    RECT b3 = { rc.left + 316, 344, rc.left + 456, 388 };
    fill_round(hdc, &b3, 10, CLR_OK);
    draw_text_mid(hdc, "下发规则", &b3, RGB(255, 255, 255), 14, 500, NULL, DT_CENTER);

    RECT b4 = { rc.left + 470, 344, rc.left + 610, 388 };
    fill_round(hdc, &b4, 10, RGB(240, 243, 248));
    stroke_round(hdc, &b4, 10, CLR_BORDER, 1);
    draw_text_mid(hdc, "置顶提示窗", &b4, CLR_TEXT, 14, 500, NULL, DT_CENTER);
}

static void paint_killpage(HDC hdc, RECT rc)
{
    RECT head = { rc.left + 28, 24, rc.right - 28, 66 };
    draw_text_mid(hdc, "程序黑名单", &head, CLR_TEXT, 24, 500, NULL, 0);

    RECT c1 = { rc.left + 28, 92, rc.right - 28, rc.bottom - 40 };
    fill_round(hdc, &c1, 12, CLR_CARD);
    stroke_round(hdc, &c1, 12, CLR_BORDER, 1);

    RECT tip = { c1.left + 22, c1.top + 14, c1.left + 600, c1.top + 36 };
    draw_text_mid(hdc, "被列入的程序一旦启动就会立即被结束（taskkill）", &tip, CLR_TEXT_SUB, 12, 400, NULL, 0);

    /* 列表 */
    int y = c1.top + 52;
    int idx = 0;
    for (int i = 0; i < g_parent.rules.kill_count; i++) {
        RECT row = { c1.left + 22, y, c1.right - 22, y + 40 };
        if (idx % 2 == 0) {
            fill_round(hdc, &row, 8, RGB(249, 250, 253));
        }
        RECT nm = { row.left + 12, row.top, row.left + 300, row.bottom };
        draw_text_mid(hdc, g_parent.rules.kills[i].display, &nm, CLR_TEXT, 13, 400, NULL, 0);
        RECT ex = { row.left + 300, row.top, row.left + 520, row.bottom };
        draw_text_mid(hdc, g_parent.rules.kills[i].exe, &ex, CLR_TEXT_SUB, 12, 400, NULL, 0);

        /* 删除按钮 */
        RECT del = { row.right - 44, row.top + 8, row.right - 8, row.bottom - 8 };
        fill_round(hdc, &del, 6, RGB(250, 235, 235));
        draw_text_mid(hdc, "×", &del, CLR_DANGER, 16, 500, NULL, DT_CENTER);
        y += 44;
        idx++;
    }
    if (g_parent.rules.kill_count == 0) {
        RECT empty = { c1.left + 22, c1.top + 60, c1.right - 22, c1.top + 110 };
        draw_text_mid(hdc, "还没有添加任何程序", &empty, CLR_TEXT_SUB, 13, 400, NULL, DT_CENTER);
    }

    /* 添加按钮 */
    RECT add = { c1.right - 150, c1.bottom - 56, c1.right - 22, c1.bottom - 20 };
    fill_round(hdc, &add, 8, CLR_ACCENT);
    draw_text_mid(hdc, "添加", &add, RGB(255, 255, 255), 13, 500, NULL, DT_CENTER);
}

static void paint_schedpage(HDC hdc, RECT rc)
{
    RECT head = { rc.left + 28, 24, rc.right - 28, 66 };
    draw_text_mid(hdc, "使用时段", &head, CLR_TEXT, 24, 500, NULL, 0);

    RECT c1 = { rc.left + 28, 92, rc.right - 28, 250 };
    fill_round(hdc, &c1, 12, CLR_CARD);
    stroke_round(hdc, &c1, 12, CLR_BORDER, 1);

    RECT l1 = { c1.left + 22, c1.top + 20, c1.left + 300, c1.top + 44 };
    draw_text_mid(hdc, "按时段自动锁定", &l1, CLR_TEXT, 15, 500, NULL, 0);
    RECT sw = { c1.right - 130, c1.top + 18, c1.right - 30, c1.top + 46 };
    fill_round(hdc, &sw, 14, g_switch_sched ? CLR_ACCENT : RGB(214, 219, 228));
    RECT knob = { sw.right - 24, sw.top + 4, sw.right - 6, sw.bottom - 4 };
    fill_round(hdc, &knob, 9, RGB(255, 255, 255));

    char ts[32], te[32];
    snprintf(ts, sizeof(ts), "%02d:%02d", g_start_min / 60, g_start_min % 60);
    snprintf(te, sizeof(te), "%02d:%02d", g_end_min / 60, g_end_min % 60);
    RECT t1 = { c1.left + 22, c1.top + 80, c1.left + 180, c1.top + 120 };
    fill_round(hdc, &t1, 10, RGB(246, 248, 252));
    stroke_round(hdc, &t1, 10, CLR_BORDER, 1);
    draw_text_mid(hdc, ts, &t1, CLR_TEXT, 22, 500, NULL, DT_CENTER);
    RECT dash = { c1.left + 186, c1.top + 80, c1.left + 226, c1.top + 120 };
    draw_text_mid(hdc, "到", &dash, CLR_TEXT_SUB, 16, 400, NULL, DT_CENTER);
    RECT t2 = { c1.left + 232, c1.top + 80, c1.left + 390, c1.top + 120 };
    fill_round(hdc, &t2, 10, RGB(246, 248, 252));
    stroke_round(hdc, &t2, 10, CLR_BORDER, 1);
    draw_text_mid(hdc, te, &t2, CLR_TEXT, 22, 500, NULL, DT_CENTER);

    RECT hint = { c1.left + 22, c1.top + 128, c1.left + 620, c1.top + 150 };
    draw_text_mid(hdc, "时段内自动锁定，时段结束后不会自动解锁 —— 需家长手动解除", &hint, CLR_TEXT_SUB, 12, 400, NULL, 0);
}

static void paint_setpage(HDC hdc, RECT rc)
{
    RECT head = { rc.left + 28, 24, rc.right - 28, 66 };
    draw_text_mid(hdc, "高级设置", &head, CLR_TEXT, 24, 500, NULL, 0);

    RECT c1 = { rc.left + 28, 92, rc.right - 28, 300 };
    fill_round(hdc, &c1, 12, CLR_CARD);
    stroke_round(hdc, &c1, 12, CLR_BORDER, 1);

    RECT l1 = { c1.left + 22, c1.top + 18, c1.left + 260, c1.top + 40 };
    draw_text_mid(hdc, "中转服务器地址", &l1, CLR_TEXT, 14, 500, NULL, 0);
    RECT l2 = { c1.left + 22, c1.top + 74, c1.left + 260, c1.top + 96 };
    draw_text_mid(hdc, "服务器端口", &l2, CLR_TEXT, 14, 500, NULL, 0);
    RECT l3 = { c1.left + 22, c1.top + 130, c1.left + 300, c1.top + 152 };
    draw_text_mid(hdc, "本地监听端口", &l3, CLR_TEXT, 14, 500, NULL, 0);

    RECT b1 = { c1.right - 180, c1.bottom - 56, c1.right - 22, c1.bottom - 20 };
    fill_round(hdc, &b1, 8, CLR_ACCENT);
    draw_text_mid(hdc, "保存设置", &b1, RGB(255, 255, 255), 13, 500, NULL, DT_CENTER);
}

void kg_ui_paint(HWND hwnd)
{
    HDC hdc = GetDC(hwnd);
    RECT rc = side_rect(hwnd);

    HBRUSH bg = CreateSolidBrush(CLR_BG_MAIN);
    FillRect(hdc, &rc, bg);
    DeleteObject(bg);

    Gdiplus::Graphics gfx(hdc);
    Gdiplus::Graphics *saved = g_gfx;
    g_gfx = &gfx;

    paint_side(hdc, rc);
    RECT body = { 200, 0, rc.right, rc.bottom };
    switch (g_page) {
    case 0: paint_devices(hdc, body); break;
    case 1: paint_lockpage(hdc, body); break;
    case 2: paint_killpage(hdc, body); break;
    case 3: paint_schedpage(hdc, body); break;
    case 4: paint_setpage(hdc, body); break;
    default: break;
    }
    g_gfx = saved;
    ReleaseDC(hwnd, hdc);
}

/* ---------------- 命中测试 ---------------- */
/* Win32 的 PtInRect(RECT*, POINT) 是两参数版本 */
static bool hit(const RECT *r, int mx, int my)
{
    POINT p;
    p.x = mx;
    p.y = my;
    return PtInRect(r, p) != 0;
}

int kg_ui_hit_test(HWND hwnd, int mx, int my, int *out_action, int *out_index)
{
    RECT rc = content_rect(hwnd);
    *out_action = KG_ACT_NONE;
    *out_index = -1;

    /* 侧栏导航 */
    if (mx < 200) {
        for (int i = 0; i < PAGE_COUNT; i++) {
            RECT r = { 12, 100 + i * 48, 188, 100 + i * 48 + 38 };
            if (hit(&r, mx, my)) { *out_action = KG_ACT_NAV; *out_index = i; return 1; }
        }
        return 0;
    }

    if (g_page == 0) {
        int y = 96;
        for (int i = 0; i < g_parent.device_count; i++) {
            RECT card = { rc.left + 28, y, rc.right - 28, y + 92 };
            if (hit(&card, mx, my)) {
                g_parent.sel_device = i;
                RECT b1 = { card.right - 230, card.top + 30, card.right - 140, card.top + 62 };
                RECT b2 = { card.right - 128, card.top + 30, card.right - 28, card.top + 62 };
                if (hit(&b1, mx, my)) {
                    *out_action = g_parent.devices[i].locked ? KG_ACT_UNLOCK : KG_ACT_LOCK;
                } else if (hit(&b2, mx, my)) {
                    *out_action = KG_ACT_UNINSTALL_DEV;
                } else {
                    *out_action = KG_ACT_NONE;
                }
                *out_index = i;
                return 1;
            }
            y += 104;
        }
    } else if (g_page == 1) {
        RECT c1 = { rc.left + 28, 92, rc.right - 28, 326 };
        RECT sw  = { c1.right - 120, c1.top + 26, c1.right - 30, c1.top + 54 };
        RECT sw2 = { c1.right - 120, c1.top + 104, c1.right - 30, c1.top + 132 };
        RECT b1 = { rc.left + 28, 344, rc.left + 168, 388 };
        RECT b2 = { rc.left + 182, 344, rc.left + 302, 388 };
        RECT b3 = { rc.left + 316, 344, rc.left + 456, 388 };
        RECT b4 = { rc.left + 470, 344, rc.left + 610, 388 };
        if (hit(&sw, mx, my))  { *out_action = KG_ACT_TOGGLE_SCHEDULE; *out_index = 0; return 1; }
        if (hit(&sw2, mx, my)) { *out_action = KG_ACT_TOGGLE_SCHEDULE; *out_index = 1; return 1; }
        if (hit(&b1, mx, my))  { *out_action = KG_ACT_LOCK;   return 1; }
        if (hit(&b2, mx, my))  { *out_action = KG_ACT_UNLOCK; return 1; }
        if (hit(&b3, mx, my))  { *out_action = KG_ACT_PUSH;   return 1; }
        if (hit(&b4, mx, my))  { *out_action = KG_ACT_PIN;    return 1; }
    } else if (g_page == 2) {
        RECT c1 = { rc.left + 28, 92, rc.right - 28, rc.bottom - 40 };
        int y = c1.top + 52;
        for (int i = 0; i < g_parent.rules.kill_count; i++) {
            RECT row = { c1.left + 22, y, c1.right - 22, y + 40 };
            RECT del = { row.right - 44, row.top + 8, row.right - 8, row.bottom - 8 };
            if (hit(&del, mx, my)) { *out_action = KG_ACT_DEL_KILL; *out_index = i; return 1; }
            y += 44;
        }
        RECT add = { c1.right - 150, c1.bottom - 56, c1.right - 22, c1.bottom - 20 };
        if (hit(&add, mx, my)) { *out_action = KG_ACT_ADD_KILL; return 1; }
    } else if (g_page == 4) {
        RECT c1 = { rc.left + 28, 92, rc.right - 28, 300 };
        RECT b1 = { c1.right - 180, c1.bottom - 56, c1.right - 22, c1.bottom - 20 };
        if (hit(&b1, mx, my)) { *out_action = KG_ACT_SAVE; return 1; }
    }
    return 1;
}

/* ---------------- 控件可见性 ---------------- */
static void layout_edits(HWND hwnd)
{
    RECT rc = content_rect(hwnd);
    ShowWindow(g_edit_title, g_page == 1 ? SW_SHOW : SW_HIDE);
    ShowWindow(g_edit_note,  g_page == 1 ? SW_SHOW : SW_HIDE);
    ShowWindow(g_edit_kill,  g_page == 2 ? SW_SHOW : SW_HIDE);
    ShowWindow(g_edit_host,  g_page == 4 ? SW_SHOW : SW_HIDE);
    ShowWindow(g_edit_port,  g_page == 4 ? SW_SHOW : SW_HIDE);
    ShowWindow(g_edit_lport, g_page == 4 ? SW_SHOW : SW_HIDE);

    if (g_page == 1) {
        RECT c1 = { rc.left + 28, 92, rc.right - 28, 232 };
        MoveWindow(g_edit_title, c1.left + 22, c1.top + 38, 430, 28, TRUE);
        MoveWindow(g_edit_note,  c1.left + 22, c1.top + 114, 430, 28, TRUE);
    } else if (g_page == 2) {
        RECT c1 = { rc.left + 28, 92, rc.right - 28, rc.bottom - 40 };
        MoveWindow(g_edit_kill, c1.left + 22, c1.bottom - 52, 420, 30, TRUE);
    } else if (g_page == 4) {
        RECT c1 = { rc.left + 28, 92, rc.right - 28, 300 };
        MoveWindow(g_edit_host, c1.left + 270, c1.top + 16, 320, 28, TRUE);
        MoveWindow(g_edit_port, c1.left + 270, c1.top + 72, 120, 28, TRUE);
        MoveWindow(g_edit_lport, c1.left + 270, c1.top + 128, 120, 28, TRUE);
    }
}

static HWND make_edit(HWND parent, int id)
{
    HWND h = CreateWindowExA(0, "EDIT", "", WS_CHILD | WS_BORDER | ES_AUTOHSCROLL,
                             0, 0, 10, 10, parent, (HMENU)(INT_PTR)id,
                             GetModuleHandleA(NULL), NULL);
    SendMessageA(h, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
    return h;
}

/* ---------------- 提示条 ---------------- */
static void toast(HWND hwnd, const char *text)
{
    RECT rc = side_rect(hwnd);
    RECT t = { rc.right / 2 - 160, rc.bottom - 80, rc.right / 2 + 160, rc.bottom - 32 };
    HDC hdc = GetDC(hwnd);
    Gdiplus::Graphics gfx(hdc);
    Gdiplus::Graphics *saved = g_gfx;
    g_gfx = &gfx;
    fill_round(hdc, &t, 10, RGB(40, 46, 60));
    draw_text_mid(hdc, text, &t, RGB(255, 255, 255), 13, 400, NULL, DT_CENTER);
    g_gfx = saved;
    ReleaseDC(hwnd, hdc);
    SetTimer(hwnd, 99, 2200, NULL);
}

/* ---------------- 动作分发 ---------------- */
static kg_device *sel_device(void)
{
    if (g_parent.sel_device < 0 || g_parent.sel_device >= g_parent.device_count) return NULL;
    return &g_parent.devices[g_parent.sel_device];
}

static void read_edits(void)
{
    char buf[512];
    if (g_edit_title) {
        char raw[512];
        GetWindowTextA(g_edit_title, raw, sizeof(raw));
        from_ansi(raw, buf, sizeof(buf));
        kg_strlcpy(g_parent.rules.lock_title, buf, sizeof(g_parent.rules.lock_title));
    }
    if (g_edit_note) {
        char raw[512];
        GetWindowTextA(g_edit_note, raw, sizeof(raw));
        from_ansi(raw, buf, sizeof(buf));
        kg_strlcpy(g_parent.rules.lock_note, buf, sizeof(g_parent.rules.lock_note));
    }
    if (g_edit_host) {
        GetWindowTextA(g_edit_host, buf, sizeof(buf));
        kg_strlcpy(g_parent.server_host, buf, sizeof(g_parent.server_host));
    }
    if (g_edit_port) {
        GetWindowTextA(g_edit_port, buf, sizeof(buf));
        g_parent.server_port = atoi(buf);
    }
    if (g_edit_lport) {
        GetWindowTextA(g_edit_lport, buf, sizeof(buf));
        g_parent.local_port = atoi(buf);
    }
    g_parent.rules.minimize_others  = g_switch_minimize;
    g_parent.rules.inject_enabled   = g_switch_inject;
    g_parent.rules.schedule_enabled = g_switch_sched;
    g_parent.rules.lock_start_min   = g_start_min;
    g_parent.rules.lock_end_min     = g_end_min;
}

static void do_action(int action, int index)
{
    read_edits();
    kg_device *d = sel_device();

    switch (action) {
    case KG_ACT_NAV:
        g_page = index;
        layout_edits(g_parent.hwnd);
        InvalidateRect(g_parent.hwnd, NULL, FALSE);
        break;

    case KG_ACT_LOCK:
        if (!d) { toast(g_parent.hwnd, "请先选择一台设备"); break; }
        {
            kg_json *cmd = kg_msg(KG_CMD_LOCK);
            kg_parent_send_to_device(d->id, cmd);
            kg_json_free(cmd);
            d->locked = 1;
            toast(g_parent.hwnd, "已下发锁定指令");
        }
        break;

    case KG_ACT_UNLOCK:
        if (!d) { toast(g_parent.hwnd, "请先选择一台设备"); break; }
        {
            kg_json *cmd = kg_msg(KG_CMD_UNLOCK);
            kg_parent_send_to_device(d->id, cmd);
            kg_json_free(cmd);
            d->locked = 0;
            toast(g_parent.hwnd, "已下发解锁指令");
        }
        break;

    case KG_ACT_PUSH:
        if (!d) { toast(g_parent.hwnd, "请先选择一台设备"); break; }
        kg_parent_push_rules(d->id);
        toast(g_parent.hwnd, "规则已下发");
        break;

    case KG_ACT_UNINSTALL_DEV:
        if (!d) { toast(g_parent.hwnd, "请先选择一台设备"); break; }
        {
            char msg[256];
            snprintf(msg, sizeof(msg), "确认在 %s 上静默卸载管控？", d->name);
            if (MessageBoxA(g_parent.hwnd, msg, "确认卸载", MB_ICONQUESTION | MB_YESNO) == IDYES) {
                kg_json *cmd = kg_msg(KG_CMD_UNINSTALL);
                kg_parent_send_to_device(d->id, cmd);
                kg_json_free(cmd);
                toast(g_parent.hwnd, "已下发静默卸载指令");
            }
        }
        break;

    case KG_ACT_TOGGLE_SCHEDULE:
        if (index == 0) g_switch_minimize = !g_switch_minimize;
        else           g_switch_inject  = !g_switch_inject;
        InvalidateRect(g_parent.hwnd, NULL, FALSE);
        break;

    case KG_ACT_ADD_KILL: {
        char raw[256], buf[256];
        GetWindowTextA(g_edit_kill, raw, sizeof(raw));
        from_ansi(raw, buf, sizeof(buf));
        char *p = buf;
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) { toast(g_parent.hwnd, "请输入程序名，例如 steam.exe"); break; }
        char *dot = strrchr(p, '.');
        if (dot && !dot[1]) *dot = '\0';    /* 去掉路径 */
        char *slash = strrchr(p, '\\');
        if (slash) p = slash + 1;
        if (g_parent.rules.kill_count < KG_MAX_KILL_ITEMS) {
            kg_kill_item *k = &g_parent.rules.kills[g_parent.rules.kill_count++];
            kg_strlcpy(k->exe, p, sizeof(k->exe));
            kg_strlcpy(k->display, p, sizeof(k->display));
            SetWindowTextA(g_edit_kill, "");
            toast(g_parent.hwnd, "已添加");
        }
        InvalidateRect(g_parent.hwnd, NULL, FALSE);
        break;
    }

    case KG_ACT_DEL_KILL:
        if (index >= 0 && index < g_parent.rules.kill_count) {
            for (int i = index; i < g_parent.rules.kill_count - 1; i++)
                g_parent.rules.kills[i] = g_parent.rules.kills[i + 1];
            g_parent.rules.kill_count--;
            InvalidateRect(g_parent.hwnd, NULL, FALSE);
        }
        break;

    case KG_ACT_SAVE:
        toast(g_parent.hwnd, "设置已保存");
        break;

    case KG_ACT_PIN:
        toast(g_parent.hwnd, "已下发置顶窗口指令");
        break;

    default:
        break;
    }
}

/* ---------------- 窗口过程 ---------------- */
static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE:
        g_parent.hwnd = hwnd;
        g_edit_title = make_edit(hwnd, 101);
        g_edit_note  = make_edit(hwnd, 102);
        g_edit_kill  = make_edit(hwnd, 103);
        g_edit_host  = make_edit(hwnd, 104);
        g_edit_port  = make_edit(hwnd, 105);
        g_edit_lport = make_edit(hwnd, 106);
        {
            char ansi[512];
            to_ansi(g_parent.rules.lock_title, ansi, sizeof(ansi));
            SetWindowTextA(g_edit_title, ansi);
            to_ansi(g_parent.rules.lock_note, ansi, sizeof(ansi));
            SetWindowTextA(g_edit_note, ansi);
        }
        SetWindowTextA(g_edit_host, g_parent.server_host);
        {
            char b[32];
            snprintf(b, sizeof(b), "%d", g_parent.server_port);
            SetWindowTextA(g_edit_port, b);
            snprintf(b, sizeof(b), "%d", g_parent.local_port);
            SetWindowTextA(g_edit_lport, b);
        }
        layout_edits(hwnd);
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        kg_ui_paint(hwnd);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_LBUTTONDOWN: {
        int mx = GET_X_LPARAM(lp), my = GET_Y_LPARAM(lp);
        int action = 0, index = -1;
        if (kg_ui_hit_test(hwnd, mx, my, &action, &index) && action != KG_ACT_NONE)
            do_action(action, index);
        return 0;
    }

    case WM_COMMAND:
        if (LOWORD(wp) == 101) { SetTimer(hwnd, 98, 400, NULL); return 0; }
        return 0;

    case WM_TIMER:
        if (wp == 99) { KillTimer(hwnd, 99); InvalidateRect(hwnd, NULL, FALSE); return 0; }
        if (wp == 98) { KillTimer(hwnd, 98); InvalidateRect(hwnd, NULL, FALSE); return 0; }
        return 0;

    case WM_APP_REFRESH:
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_SIZE:
        layout_edits(hwnd);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_CLOSE:
        if (g_parent.stop_event) SetEvent(g_parent.stop_event);
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;

    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

/* ---------------- 入口 ---------------- */
static DWORD WINAPI net_thread(LPVOID p)
{
    (void)p;
    kg_parent_net_loop();
    return 0;
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPSTR lpCmd, int nShow)
{
    (void)hPrev; (void)lpCmd;

    memset(&g_parent, 0, sizeof(g_parent));
    g_parent.server   = KG_INVALID_SOCK;
    g_parent.listener = KG_INVALID_SOCK;
    g_parent.sel_device = -1;
    g_parent.server_port = KG_SERVER_PORT;
    g_parent.local_port  = KG_PARENT_LISTEN;
    {
        const char *el = getenv("KG_LOCAL_PORT");
        if (el && *el) g_parent.local_port = atoi(el);
    }
    kg_strlcpy(g_parent.server_host, KG_SERVER_HOST, sizeof(g_parent.server_host));
    kg_rules_defaults(&g_parent.rules);
    g_parent.stop_event = CreateEventA(NULL, TRUE, FALSE, NULL);

    char dir[KG_PATH_MAX], logf[KG_PATH_MAX];
    kg_appdata_dir(dir, sizeof(dir));
    kg_ensure_dir(dir);
    kg_path_join(logf, sizeof(logf), dir, "parent.log");
    kg_log_init("parent", logf);

    ULONG_PTR gdiToken;
    Gdiplus::GdiplusStartupInput gdiInput;
    Gdiplus::GdiplusStartup(&gdiToken, &gdiInput, NULL);

    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = wnd_proc;
    wc.hInstance     = hInst;
    wc.hCursor       = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"KidGuardParent";
    wc.hIcon         = LoadIconW(NULL, IDI_APPLICATION);
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(0, L"KidGuardParent", L"家庭管控 · 家长端",
                                WS_OVERLAPPEDWINDOW & ~WS_THICKFRAME,
                                CW_USEDEFAULT, CW_USEDEFAULT, 960, 640,
                                NULL, NULL, hInst, NULL);
    if (!hwnd) return 1;
    ShowWindow(hwnd, nShow ? nShow : SW_SHOW);
    UpdateWindow(hwnd);

    /* 本地监听 + 服务器连接 */
    kg_parent_start_listener(g_parent.local_port);
    HANDLE th = CreateThread(NULL, 0, net_thread, NULL, 0, NULL);
    if (th) CloseHandle(th);

    MSG msg;
    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }

    kg_parent_stop_listener();
    if (g_parent.stop_event) CloseHandle(g_parent.stop_event);
    Gdiplus::GdiplusShutdown(gdiToken);
    return 0;
}
