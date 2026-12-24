/*
 * control.c  —  管控执行：锁定/解锁、程序黑名单、时段
 */
#include "kg_agent.h"
#include "session.h"
#include <tlhelp32.h>

kg_agent_state g_agent;

/* ---------------- 程序黑名单 ---------------- */

static int exe_matches(const char *proc_name, const kg_kill_item *item)
{
    /* proc_name 是进程可执行文件名（不含路径），比较不区分大小写 */
    return kg_streq_ci(proc_name, item->exe);
}

/*
 * 扫描进程表，命中黑名单的进程直接终止。
 * 返回被杀掉的进程数。
 */
int kg_control_kill_blacklisted_ex(const kg_rules *r)
{
    if (!r || !r->kill_enabled || r->kill_count <= 0) return 0;

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;

    /* 显式用 W 版结构体与函数（MSVC 的 tlhelp32.h 没有 PROCESSENTRY32A 这个名字），
       进程名再转成 UTF-8 处理，避免 /DUNICODE 下的类型混用 */
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    int killed = 0;

    if (Process32FirstW(snap, &pe)) {
        do {
            char name[520];
            WideCharToMultiByte(CP_UTF8, 0, pe.szExeFile, -1, name, (int)sizeof(name), NULL, NULL);

            for (int i = 0; i < r->kill_count; i++) {
                if (!exe_matches(name, &r->kills[i])) continue;

                DWORD pid = pe.th32ProcessID;
                if (pid == 0 || pid == GetCurrentProcessId()) continue;

                /* 拿到完整路径用于日志 */
                char full[MAX_PATH];
                full[0] = 0;
                HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
                if (hp) {
                    DWORD sz = MAX_PATH;
                    if (QueryFullProcessImageNameA(hp, 0, full, &sz))
                        kg_logf(KG_LOG_WARN, "命中黑名单，终止进程: %s (pid %lu)",
                                full, (unsigned long)pid);
                    CloseHandle(hp);
                } else {
                    kg_logf(KG_LOG_WARN, "命中黑名单，终止进程: %s (pid %lu)",
                            name, (unsigned long)pid);
                }

                /* 先温和关闭，失败再强杀 */
                HANDLE hp2 = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
                if (hp2) {
                    if (!TerminateProcess(hp2, 0)) {
                        /* 再试一次强杀 */
                        TerminateProcess(hp2, 1);
                    }
                    CloseHandle(hp2);
                    killed++;
                }
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return killed;
}

void kg_control_kill_blacklisted(void)
{
    kg_control_kill_blacklisted_ex(&g_agent.rules);
}

/* ---------------- 锁定控制 ---------------- */

int kg_control_set_locked(int locked)
{
    if (locked) {
        if (kg_lock_show(g_agent.rules.lock_title, g_agent.rules.lock_note) == 0) {
            g_agent.locked = TRUE;
            InterlockedExchange(&g_agent.lock_requested, 0);
            InterlockedExchange(&g_agent.unlock_requested, 0);
            return 0;
        }
        return -1;
    }
    kg_lock_hide();
    g_agent.locked = FALSE;
    InterlockedExchange(&g_agent.lock_requested, 0);
    InterlockedExchange(&g_agent.unlock_requested, 0);
    return 0;
}

/* ---------------- 周期任务 ---------------- */

void kg_control_tick(void)
{
    /* 1) 黑名单扫描 */
    kg_control_kill_blacklisted();

    /* 2) 时段自动锁定 */
    if (g_agent.rules.schedule_enabled) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        int minute = st.wHour * 60 + st.wMinute;
        int should = kg_in_schedule(&g_agent.rules, minute);
        if (should && !g_agent.locked)
            kg_session_set_locked(1);
        else if (!should && g_agent.locked &&
                 !InterlockedCompareExchange(&g_agent.unlock_requested, 0, 0))
            /* 时段结束不自动解锁 —— 锁由家长显式解除，避免孩子钻空子 */
            ;
    }
}

void kg_control_apply_rules(void)
{
    /* 规则更新后：重设标题（若正在锁定），重新挂黑名单 */
    if (g_agent.locked) {
        kg_strlcpy(g_agent.rules.lock_title,
                   g_agent.rules.lock_title[0] ? g_agent.rules.lock_title
                                              : "你的电脑已被锁定",
                   sizeof(g_agent.rules.lock_title));
        kg_lock_show(g_agent.rules.lock_title, g_agent.rules.lock_note);
    }
    kg_control_kill_blacklisted();
}
