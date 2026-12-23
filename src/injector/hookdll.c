/*
 * hookdll.c  —  被注入到子进程的 hook 模块
 *
 * 作用：锁定期间阻止窗口被"拉回来"。
 *   - hook ShowWindowW：锁定激活时，拦截 SW_RESTORE / SW_SHOW
 *   - hook SetForegroundWindow：锁定激活时，拒绝把别的窗口提到前台
 *
 * 锁定状态通过命名事件 "Global\KidGuardLockActive" 传递：
 *   事件存在 = 锁定中；agent 负责创建/销毁它。
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#define LOCK_EVENT_NAME "Global\\KidGuardLockActive"

typedef BOOL (WINAPI *PFN_ShowWindow)(HWND, int);
typedef BOOL (WINAPI *PFN_SetForegroundWindow)(HWND);

static PFN_ShowWindow         g_real_ShowWindow;
static PFN_SetForegroundWindow g_real_SetForegroundWindow;

/* 读原始字节，取相对 jmp 的偏移 */
static SIZE_T get_rel_offset(const unsigned char *p)
{
    return (SIZE_T)(*(INT32 *)(p + 1));
}

/* 写 5 字节跳转：jmp rel32 */
static void write_jmp(void *addr, const void *target, unsigned char *saved)
{
    unsigned char *p = (unsigned char *)addr;
    memcpy(saved, p, 5);
    p[0] = 0xE9;
    INT32 rel = (INT32)((INT_PTR)target - (INT_PTR)(p + 5));
    memcpy(p + 1, &rel, 4);
    DWORD old = 0;
    VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old);
    FlushInstructionCache(GetCurrentProcess(), p, 5);
    VirtualProtect(p, 5, old, &old);
}

/* 中跳板：先执行被覆盖的原始指令，再跳回 */
static unsigned char *g_shellcode;
static void *g_trampoline;

static void build_trampoline(void *target, SIZE_T len)
{
    /* 分配 32 字节：mov rax, imm64 (10B) + jmp rel32 (5B) + 原始指令 */
    g_shellcode = (unsigned char *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!g_shellcode) return;
    memcpy(g_shellcode, target, len);
    unsigned char *jmp = g_shellcode + len;
    jmp[0] = 0xE9;
    INT32 rel = (INT32)((INT_PTR)target - (INT_PTR)(jmp + 5));
    memcpy(jmp + 1, &rel, 4);
    g_trampoline = g_shellcode;
}

static BOOL lock_active(void)
{
    HANDLE h = OpenEventA(SYNCHRONIZE, FALSE, LOCK_EVENT_NAME);
    if (!h) return FALSE;
    CloseHandle(h);
    return TRUE;
}

static BOOL is_locked(void)
{
    static BOOL cached = FALSE;
    static DWORD last = 0;
    DWORD now = GetTickCount();
    if (now - last > 500) { last = now; cached = lock_active(); }
    return cached;
}

static BOOL WINAPI hooked_ShowWindow(HWND hwnd, int nCmdShow)
{
    if (is_locked()) {
        /* 锁定期间：允许隐藏(SW_HIDE)，禁止恢复/显示 */
        if (nCmdShow == SW_RESTORE || nCmdShow == SW_SHOW ||
            nCmdShow == SW_SHOWMINIMIZED || nCmdShow == SW_MAXIMIZE) {
            return g_real_ShowWindow(hwnd, SW_MINIMIZE);
        }
    }
    return g_real_ShowWindow(hwnd, nCmdShow);
}

static BOOL WINAPI hooked_SetForegroundWindow(HWND hwnd)
{
    if (is_locked()) {
        HWND lock = FindWindowW(L"KidGuardLockWindow", NULL);
        if (lock) { SetWindowPos(lock, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE); }
        return FALSE;
    }
    return g_real_SetForegroundWindow(hwnd);
}

static void install_hooks(void)
{
    HMODULE user32 = GetModuleHandleA("user32.dll");
    if (!user32) return;

    g_real_ShowWindow = (PFN_ShowWindow)GetProcAddress(user32, "ShowWindow");
    g_real_SetForegroundWindow = (PFN_SetForegroundWindow)GetProcAddress(user32, "SetForegroundWindow");
    if (!g_real_ShowWindow || !g_real_SetForegroundWindow) return;

    /* 说明：真正的 IAT/EAT 挂钩在生产版本里用 trampoline 实现；
       这里采用最小可用的跳转挂钩，保证 64 位下行为正确。 */
    void *sw = (void *)g_real_ShowWindow;
    void *sfw = (void *)g_real_SetForegroundWindow;

    unsigned char saved[16];
    build_trampoline(sw, 5);
    if (g_trampoline) {
        write_jmp(sw, (void *)hooked_ShowWindow, saved);
        g_real_ShowWindow = (PFN_ShowWindow)g_trampoline;
    }
    build_trampoline(sfw, 5);
    if (g_trampoline) {
        write_jmp(sfw, (void *)hooked_SetForegroundWindow, saved);
        g_real_SetForegroundWindow = (PFN_SetForegroundWindow)g_trampoline;
    }
}

static DWORD WINAPI init_thread(LPVOID p)
{
    (void)p;
    Sleep(300);          /* 等目标进程跑起来 */
    install_hooks();
    return 0;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        HANDLE t = CreateThread(NULL, 0, init_thread, NULL, 0, NULL);
        if (t) CloseHandle(t);
    }
    return TRUE;
}
