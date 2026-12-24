/*
 * session.c  —  SYSTEM 后台 <-> 孩子交互会话 UI 子进程
 *
 * 为什么需要这个模块：
 *   Session 0 隔离让 SYSTEM 计划任务无法把窗口画到用户桌面，也无法安装
 *   SetWinEventHook / WH_KEYBOARD_LL。因此桌面类功能必须放到孩子登录会话里
 *   的一个普通权限子进程，由 SYSTEM 通过匿名管道下发命令。
 *
 * 安全设计：
 *   父进程创建匿名管道，把读端作为 hStdInput 传给 CreateProcessAsUser 启动的
 *   子进程。只有这一个子进程持有读端句柄；孩子在任务管理器里新起的进程拿不到
 *   句柄，因此无法伪造 UNLOCK 命令。
 *
 * 权限回退：
 *   非 SYSTEM 环境下 WTSQueryUserToken 会失败，此时回退到同会话 CreateProcessW，
 *   管道机制完全一致 —— 便于本地端到端测试，真机 SYSTEM 下自动走 AsUser。
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wtsapi32.h>
#include <userenv.h>
#include "session.h"

#pragma comment(lib, "wtsapi32.lib")
#pragma comment(lib, "userenv.lib")

static HANDLE g_ui_proc = NULL;       /* UI 子进程句柄 */
static HANDLE g_ui_pipe = NULL;       /* 管道写端（后台持有） */
static int    g_ui_enabled = 0;       /* 后台是否维持 UI 子进程 */
static int    g_ui_locked = 0;        /* 当前期望锁定状态（UI 重建后重放） */
static char   g_ui_title[KG_MAX_TITLE] = "你的电脑已被锁定";
static char   g_ui_note[512] = "";

/* UI 子进程侧保存的当前标题/说明 */
static char   g_local_title[KG_MAX_TITLE] = "你的电脑已被锁定";
static char   g_local_note[512] = "";

int kg_session_has_desktop(void)
{
    DWORD sess = WTSGetActiveConsoleSessionId();
    DWORD cur  = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &cur);
    return (sess != 0xFFFFFFFF && cur == sess);
}

/* 启动一个 UI 子进程，把管道读端作为 hStdInput 交给它 */
static int spawn_ui_child(void)
{
    WCHAR self[KG_PATH_MAX];
    GetModuleFileNameW(NULL, self, KG_PATH_MAX);

    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;         /* 读端要被子进程继承 */

    HANDLE hRead = NULL, hWrite = NULL;
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) {
        kg_logf(KG_LOG_ERR, "创建 UI 管道失败 err=%lu", GetLastError());
        return -1;
    }
    /* 写端不能被子进程继承（只留读端给它） */
    SetHandleInformation(hWrite, HANDLE_FLAG_INHERIT, 0);

    WCHAR cmdline[KG_PATH_MAX + 32];
    swprintf(cmdline, KG_PATH_MAX + 32, L"\"%s\" --ui", self);

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput  = hRead;
    si.hStdOutput = NULL;
    si.hStdError  = NULL;

    BOOL ok = FALSE;
    DWORD sess = WTSGetActiveConsoleSessionId();
    HANDLE token = NULL;

    if (sess != 0xFFFFFFFF && WTSQueryUserToken(sess, &token)) {
        HANDLE dup = NULL;
        if (DuplicateTokenEx(token, TOKEN_ASSIGN_PRIMARY | TOKEN_ALL_ACCESS, NULL,
                             SecurityImpersonation, TokenPrimary, &dup)) {
            LPVOID env = NULL;
            if (CreateEnvironmentBlock(&env, dup, FALSE)) {
                WCHAR dir[KG_PATH_MAX];
                wcscpy(dir, self);
                WCHAR *slash = wcsrchr(dir, L'\\');
                if (slash) *slash = L'\0';

                ok = CreateProcessAsUserW(dup, self, cmdline, NULL, NULL, TRUE,
                                          CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                                          env, dir, &si, &pi);
                if (!ok)
                    kg_logf(KG_LOG_ERR, "CreateProcessAsUserW 失败 err=%lu", GetLastError());
                DestroyEnvironmentBlock(env);
            }
            CloseHandle(dup);
        }
        CloseHandle(token);
    } else {
        /* 非 SYSTEM：回退到同会话同权限启动，管道机制一致 */
        ok = CreateProcessW(self, cmdline, NULL, NULL, TRUE,
                            CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
        if (!ok)
            kg_logf(KG_LOG_ERR, "CreateProcessW 失败 err=%lu", GetLastError());
    }

    CloseHandle(hRead);   /* 父进程只保留写端 */
    if (!ok) {
        CloseHandle(hWrite);
        return -1;
    }

    CloseHandle(pi.hThread);
    g_ui_proc = pi.hProcess;
    g_ui_pipe = hWrite;
    kg_logf(KG_LOG_INFO, "UI 子进程已启动 pid=%lu（会话 %lu）",
            (unsigned long)pi.dwProcessId, (unsigned long)sess);

    /* 重放当前状态，避免 UI 重启后锁定状态丢失 */
    if (g_ui_locked) kg_session_send("LOCK\n");
    return 0;
}

int kg_session_init(void)
{
    g_ui_enabled = 1;
    return spawn_ui_child();
}

void kg_session_shutdown(void)
{
    g_ui_enabled = 0;
    if (g_ui_pipe) { CloseHandle(g_ui_pipe); g_ui_pipe = NULL; }
    if (g_ui_proc) {
        TerminateProcess(g_ui_proc, 0);
        CloseHandle(g_ui_proc);
        g_ui_proc = NULL;
    }
}

void kg_session_tick(void)
{
    if (!g_ui_enabled) return;
    if (g_ui_proc && WaitForSingleObject(g_ui_proc, 0) == WAIT_OBJECT_0) {
        kg_logf(KG_LOG_WARN, "UI 子进程退出，正在重建");
        CloseHandle(g_ui_proc); g_ui_proc = NULL;
        if (g_ui_pipe) { CloseHandle(g_ui_pipe); g_ui_pipe = NULL; }
    }
    if (!g_ui_proc) {
        if (spawn_ui_child() == 0) {
            /* 重放标题与锁定态 */
            char cmd[KG_MAX_TITLE + 32];
            snprintf(cmd, sizeof(cmd), "TITLE:%s\nNOTE:%s\n", g_ui_title, g_ui_note);
            kg_session_send(cmd);
            if (g_ui_locked) kg_session_send("LOCK\n");
        }
    }
}

int kg_session_send(const char *cmd)
{
    if (!cmd || !g_ui_pipe) return -1;
    DWORD written = 0;
    if (!WriteFile(g_ui_pipe, cmd, (DWORD)strlen(cmd), &written, NULL)) {
        kg_logf(KG_LOG_WARN, "向 UI 管道写命令失败 err=%lu", GetLastError());
        return -1;
    }
    return 0;
}

/* ---------------- 后台侧入口 ---------------- */

int kg_session_set_locked(int locked)
{
    g_ui_locked = locked ? 1 : 0;
    g_agent.locked = g_ui_locked;   /* 状态上报给家长端用 */
    if (g_ui_pipe) {
        return kg_session_send(locked ? "LOCK\n" : "UNLOCK\n");
    }
    /* 无 UI 子进程（例如 --console 调试）：直接本地操作 */
    return kg_control_set_locked(locked);
}

void kg_session_set_title(const char *title, const char *note)
{
    if (title) kg_strlcpy(g_ui_title, title, sizeof(g_ui_title));
    if (note)  kg_strlcpy(g_ui_note, note, sizeof(g_ui_note));
    if (g_ui_pipe) {
        char cmd[KG_MAX_TITLE + 64];
        snprintf(cmd, sizeof(cmd), "TITLE:%s\nNOTE:%s\n", g_ui_title, g_ui_note);
        kg_session_send(cmd);
        /* UI 侧收到 TITLE 后自己会刷新窗口 */
    } else {
        kg_lock_show(g_ui_title, g_ui_note);
    }
}

void kg_session_pin(const char *text)
{
    if (g_ui_pipe) {
        char cmd[KG_MAX_TITLE + 32];
        snprintf(cmd, sizeof(cmd), "PIN:%s\n", text ? text : g_ui_title);
        kg_session_send(cmd);
    } else {
        kg_pin_show(text);
    }
}

/* ---------------- UI 子进程侧 ---------------- */

static void ui_apply_title(const char *utf8)
{
    kg_strlcpy(g_local_title, utf8, sizeof(g_local_title));
    if (kg_lock_is_visible())
        kg_lock_show(g_local_title, g_local_note);
}

void kg_ui_pipe_loop(void)
{
    HANDLE hPipe = GetStdHandle(STD_INPUT_HANDLE);
    if (hPipe == INVALID_HANDLE_VALUE) {
        kg_logf(KG_LOG_ERR, "UI 进程没有收到管道句柄");
        return;
    }
    kg_logf(KG_LOG_INFO, "UI 管道循环启动");

    char buf[2048];
    size_t used = 0;

    for (;;) {
        DWORD got = 0;
        if (!ReadFile(hPipe, buf + used, (DWORD)(sizeof(buf) - used - 1), &got, NULL) || got == 0) {
            break;   /* 后台关闭了管道或退出了 */
        }
        used += got;
        buf[used] = '\0';

        char *line = buf;
        char *nl;
        while ((nl = strchr(line, '\n')) != NULL) {
            *nl = '\0';
            size_t llen = strlen(line);
            if (llen && line[llen - 1] == '\r') line[--llen] = '\0';

            if (strcmp(line, "LOCK") == 0) {
                kg_lock_show(g_local_title, g_local_note);
            } else if (strcmp(line, "UNLOCK") == 0) {
                kg_lock_hide();
            } else if (strncmp(line, "TITLE:", 6) == 0) {
                ui_apply_title(line + 6);
            } else if (strncmp(line, "NOTE:", 5) == 0) {
                kg_strlcpy(g_local_note, line + 5, sizeof(g_local_note));
                if (kg_lock_is_visible())
                    kg_lock_show(g_local_title, g_local_note);
            } else if (strncmp(line, "PIN:", 4) == 0) {
                kg_pin_show(line + 4);
            }
            line = nl + 1;
        }
        /* 把未完成的半行挪到缓冲开头 */
        if (line != buf) {
            size_t rem = strlen(line);
            memmove(buf, line, rem);
            used = rem;
        }
    }
    kg_lock_hide();
    kg_logf(KG_LOG_INFO, "UI 管道关闭，子进程退出");
}
