/*
 * lockwin.c  —  锁定窗口 / 置顶窗口 / 其他窗口自动最小化
 *
 * 设计要点：
 *  - 锁定窗口为 WS_EX_TOOLWINDOW | WS_EX_TOPMOST，不进任务栏、不参与 Alt+Tab
 *  - 覆盖整个虚拟屏幕（支持多显示器）
 *  - 用 SetWinEventHook(EVENT_OBJECT_CREATE) 监听新窗口，
 *    一出现就最小化 —— 比轮询快，也不会漏
 *  - 键盘侧封堵：吞掉 Alt+Tab / Ctrl+Esc / Win 键
 */
#include "kg_agent.h"

#define LOCK_CLASS_W L"KidGuardLockWindow"
#define PIN_CLASS_W  L"KidGuardPinWindow"

static HWND         g_lock_hwnd = NULL;
static HWND         g_pin_hwnd  = NULL;
static HWINEVENTHOOK g_hook     = NULL;
static HHOOK        g_kb_hook   = NULL;
static HANDLE       g_lock_event = NULL;   /* 广播锁定状态给 hookdll */
static char         g_lock_title[KG_MAX_TITLE];
static char         g_lock_note[512];
static BOOL         g_minimize_others = TRUE;

/* 排除的窗口：桌面、任务栏、我们自己的窗口 */
static BOOL is_excluded(HWND h)
{
    if (!h || h == g_lock_hwnd || h == g_pin_hwnd) return TRUE;
    if (GetAncestor(h, GA_ROOTOWNER) == g_lock_hwnd) return TRUE;

    WCHAR cls[128];
    cls[0] = 0;
    GetClassNameW(h, cls, 128);
    if (wcscmp(cls, L"Progman") == 0)   return TRUE;
    if (wcscmp(cls, L"WorkerW") == 0)   return TRUE;
    if (wcscmp(cls, L"Shell_TrayWnd") == 0) return TRUE;
    if (wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0) return TRUE;
    if (wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0) return TRUE;
    if (wcscmp(cls, L"ApplicationFrameWindow") == 0) return FALSE; /* UWP 应用要管 */

    /* 无标题的辅助窗口一般不动 */
    wchar_t title[256];
    GetWindowTextW(h, title, 256);
    if (title[0] == 0 && wcscmp(cls, L"Windows.UI.Core.CoreWindow") != 0) {
        /* 允许无标题但可见的窗口被最小化（游戏等） */
    }
    return FALSE;
}

static void minimize_window(HWND h)
{
    if (is_excluded(h)) return;
    if (!IsWindowVisible(h)) return;
    if (IsIconic(h)) return;
    ShowWindow(h, SW_MINIMIZE);
}

static void CALLBACK win_event_proc(HWINEVENTHOOK hook, DWORD event,
                                    HWND hwnd, LONG id, LONG data,
                                    DWORD mask)
{
    (void)hook; (void)id; (void)data; (void)mask;
    if (event != EVENT_OBJECT_CREATE && event != EVENT_OBJECT_SHOW) return;
    if (!hwnd) return;
    HWND root = GetAncestor(hwnd, GA_ROOT);
    if (!root) return;
    minimize_window(root);
}

/* 低级键盘钩子：拦 Alt+Tab / Ctrl+Esc / Win */
static LRESULT CALLBACK kb_proc(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN)) {
        KBDLLHOOKSTRUCT *ks = (KBDLLHOOKSTRUCT *)lp;
        if (!ks) return CallNextHookEx(g_kb_hook, code, wp, lp);
        BOOL alt  = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
        BOOL ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
        BOOL win  = (GetAsyncKeyState(VK_LWIN) & 0x8000) != 0 ||
                    (GetAsyncKeyState(VK_RWIN) & 0x8000) != 0;
        if (win) return 1;                                  /* Win 键 */
        if (alt && ks->vkCode == VK_TAB) return 1;           /* Alt+Tab */
        if (ctrl && ks->vkCode == VK_ESCAPE) return 1;       /* Ctrl+Esc */
        if (alt && ks->vkCode == VK_F4) return 1;            /* Alt+F4 关窗口 */
    }
    return CallNextHookEx(g_kb_hook, code, wp, lp);
}

/* ---------------- 绘制 ---------------- */
/* 协议里中文是 UTF-8；绘制走宽字符 API，否则 GBK 系统上会显示乱码 */
static int utf8_to_wide(const char *s, wchar_t *out, int outsz)
{
    if (!s || !out || outsz <= 0) return 0;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, out, outsz);
    if (n <= 0) { out[0] = L'\0'; return 0; }
    return n;
}

static void draw_centered(HDC hdc, RECT *rc, const char *text,
                          HFONT font, COLORREF color, int dy)
{
    if (!text || !*text) return;
    wchar_t wide[1024];
    if (!utf8_to_wide(text, wide, 1024)) return;

    SetTextColor(hdc, color);
    SetBkMode(hdc, TRANSPARENT);
    HFONT old = (HFONT)SelectObject(hdc, font);
    int y = rc->top + dy;
    SIZE sz;
    GetTextExtentPoint32W(hdc, wide, 0, &sz);
    int x = rc->left + ((rc->right - rc->left) - sz.cx) / 2;
    TextOutW(hdc, x, y, wide, (int)wcslen(wide));
    SelectObject(hdc, old);
}

static LRESULT CALLBACK lock_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)wp; (void)lp;
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);

        /* 深色渐层背景：用两层色块近似，避免依赖 DWM */
        HBRUSH b1 = CreateSolidBrush(RGB(18, 20, 28));
        FillRect(hdc, &rc, b1);
        DeleteObject(b1);

        /* 顶部强调条 */
        RECT bar = rc;
        bar.bottom = rc.top + 4;
        HBRUSH b2 = CreateSolidBrush(RGB(72, 132, 255));
        FillRect(hdc, &bar, b2);
        DeleteObject(b2);

        LOGFONTW lf;
        memset(&lf, 0, sizeof(lf));
        lf.lfHeight = -44;
        lf.lfWeight = FW_SEMIBOLD;
        lf.lfQuality = CLEARTYPE_QUALITY;
        lstrcpyW(lf.lfFaceName, L"Microsoft YaHei UI");
        HFONT fBig = CreateFontIndirectW(&lf);

        memset(&lf, 0, sizeof(lf));
        lf.lfHeight = -20;
        lf.lfQuality = CLEARTYPE_QUALITY;
        lstrcpyW(lf.lfFaceName, L"Microsoft YaHei UI");
        HFONT fMid = CreateFontIndirectW(&lf);

        memset(&lf, 0, sizeof(lf));
        lf.lfHeight = -72;
        lf.lfWeight = FW_LIGHT;
        lf.lfQuality = CLEARTYPE_QUALITY;
        lstrcpyW(lf.lfFaceName, L"Consolas");
        HFONT fClock = CreateFontIndirectW(&lf);

        int cx = (rc.right - rc.left) / 2;
        int cy = (rc.bottom - rc.top) / 2;

        /* 时钟 */
        SYSTEMTIME st;
        GetLocalTime(&st);
        char clock[32];
        snprintf(clock, sizeof(clock), "%02d:%02d", st.wHour, st.wMinute);
        RECT cr = rc;
        cr.top = cy - 150;
        draw_centered(hdc, &cr, clock, fClock, RGB(236, 240, 250), 0);

        /* 标题 */
        RECT tr = rc;
        tr.top = cy - 20;
        draw_centered(hdc, &tr, g_lock_title, fBig, RGB(255, 255, 255), 0);

        /* 说明 */
        RECT nr = rc;
        nr.top = cy + 44;
        draw_centered(hdc, &nr, g_lock_note, fMid, RGB(150, 162, 186), 0);

        DeleteObject(fBig);
        DeleteObject(fMid);
        DeleteObject(fClock);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_TIMER:
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;

    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

static LRESULT CALLBACK pin_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        HBRUSH b = CreateSolidBrush(RGB(20, 22, 30));
        FillRect(hdc, &rc, b);
        DeleteObject(b);
        RECT edge = rc;
        edge.left = rc.left; edge.right = rc.right;
        edge.top = rc.top; edge.bottom = rc.top + 2;
        HBRUSH b2 = CreateSolidBrush(RGB(72, 132, 255));
        FillRect(hdc, &edge, b2);
        DeleteObject(b2);
        SetTextColor(hdc, RGB(240, 244, 252));
        SetBkMode(hdc, TRANSPARENT);
        HFONT f = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        HFONT old = (HFONT)SelectObject(hdc, f);
        wchar_t wide[1024];
        if (utf8_to_wide(g_lock_title, wide, 1024))
            DrawTextW(hdc, wide, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(hdc, old);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_TIMER:
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

static void get_virtual_screen(RECT *r)
{
    r->left   = GetSystemMetrics(SM_XVIRTUALSCREEN);
    r->top    = GetSystemMetrics(SM_YVIRTUALSCREEN);
    r->right  = r->left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
    r->bottom = r->top + GetSystemMetrics(SM_CYVIRTUALSCREEN);
}

int kg_lock_init(void)
{
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = lock_proc;
    wc.hInstance     = GetModuleHandleA(NULL);
    wc.hCursor       = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = NULL;
    wc.lpszClassName = LOCK_CLASS_W;
    if (!RegisterClassExW(&wc)) {
        if (GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return -1;
    }
    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = pin_proc;
    wc.hInstance     = GetModuleHandleA(NULL);
    wc.hbrBackground = NULL;
    wc.lpszClassName = PIN_CLASS_W;
    RegisterClassExW(&wc);
    return 0;
}

int kg_lock_show(const char *title, const char *note)
{
    if (g_lock_hwnd) {
        /* 窗口已存在：更新标题与说明并立即重绘（家长端改标题指令走这里） */
        if (title) kg_strlcpy(g_lock_title, title, sizeof(g_lock_title));
        if (note)  kg_strlcpy(g_lock_note, note, sizeof(g_lock_note));
        wchar_t wtitle[KG_MAX_TITLE];
        utf8_to_wide(g_lock_title, wtitle, KG_MAX_TITLE);
        SetWindowTextW(g_lock_hwnd, wtitle);
        InvalidateRect(g_lock_hwnd, NULL, FALSE);
        kg_logf(KG_LOG_INFO, "锁定标题已更新: %s", g_lock_title);
        return 0;
    }
    kg_strlcpy(g_lock_title, title && *title ? title : "你的电脑已被锁定",
               sizeof(g_lock_title));
    kg_strlcpy(g_lock_note, note ? note : "", sizeof(g_lock_note));

    RECT vr;
    get_virtual_screen(&vr);

    wchar_t wtitle[KG_MAX_TITLE];
    utf8_to_wide(g_lock_title, wtitle, KG_MAX_TITLE);

    g_lock_hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        LOCK_CLASS_W, wtitle,
        WS_POPUP,
        vr.left, vr.top, vr.right - vr.left, vr.bottom - vr.top,
        NULL, NULL, GetModuleHandleA(NULL), NULL);
    if (!g_lock_hwnd) return -1;

    SetWindowPos(g_lock_hwnd, HWND_TOPMOST, vr.left, vr.top,
                 vr.right - vr.left, vr.bottom - vr.top,
                 SWP_SHOWWINDOW | SWP_NOACTIVATE);
    SetTimer(g_lock_hwnd, 1, 1000, NULL);

    /* 监听新窗口并最小化 */
    if (g_minimize_others && !g_hook) {
        g_hook = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_SHOW, NULL,
                                 win_event_proc, 0, 0,
                                 WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    }
    /* 键盘封堵 */
    if (!g_kb_hook)
        g_kb_hook = SetWindowsHookExA(WH_KEYBOARD_LL, kb_proc, GetModuleHandleA(NULL), 0);

    /* 广播"锁定中"状态：被注入的 hookdll.dll 靠这个事件决定是否拦截窗口恢复 */
    if (!g_lock_event)
        g_lock_event = CreateEventA(NULL, TRUE, FALSE, KG_LOCK_EVENT);
    else
        SetEvent(g_lock_event);

    kg_logf(KG_LOG_INFO, "锁定窗口已显示: %s", g_lock_title);
    return 0;
}

void kg_lock_hide(void)
{
    if (g_lock_event) { ResetEvent(g_lock_event); CloseHandle(g_lock_event); g_lock_event = NULL; }
    if (g_hook) { UnhookWinEvent(g_hook); g_hook = NULL; }
    if (g_kb_hook) { UnhookWindowsHookEx(g_kb_hook); g_kb_hook = NULL; }
    if (g_lock_hwnd) {
        KillTimer(g_lock_hwnd, 1);
        DestroyWindow(g_lock_hwnd);
        g_lock_hwnd = NULL;
    }
    kg_logf(KG_LOG_INFO, "锁定已解除");
}

int kg_lock_is_visible(void)
{
    return g_lock_hwnd && IsWindowVisible(g_lock_hwnd);
}

int kg_pin_show(const char *text)
{
    if (g_pin_hwnd) { SetWindowPos(g_pin_hwnd, HWND_TOPMOST, 0,0,0,0, SWP_NOMOVE|SWP_NOSIZE|SWP_SHOWWINDOW); return 0; }
    kg_strlcpy(g_lock_title, text ? text : "提示", sizeof(g_lock_title));
    int w = 360, h = 64;
    int x = GetSystemMetrics(SM_CXSCREEN) - w - 40;
    int y = 60;
    wchar_t wtitle[KG_MAX_TITLE];
    utf8_to_wide(g_lock_title, wtitle, KG_MAX_TITLE);
    g_pin_hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        PIN_CLASS_W, wtitle, WS_POPUP | WS_CAPTION,
        x, y, w, h, NULL, NULL, GetModuleHandleA(NULL), NULL);
    if (!g_pin_hwnd) return -1;
    SetWindowPos(g_pin_hwnd, HWND_TOPMOST, x, y, w, h, SWP_SHOWWINDOW);
    SetTimer(g_pin_hwnd, 1, 2000, NULL);
    return 0;
}

void kg_pin_hide(void)
{
    if (g_pin_hwnd) {
        KillTimer(g_pin_hwnd, 1);
        DestroyWindow(g_pin_hwnd);
        g_pin_hwnd = NULL;
    }
}

void kg_lock_shutdown(void)
{
    kg_lock_hide();
    kg_pin_hide();
    UnregisterClassW(LOCK_CLASS_W, GetModuleHandleA(NULL));
    UnregisterClassW(PIN_CLASS_W, GetModuleHandleA(NULL));
}
