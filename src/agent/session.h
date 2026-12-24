/*
 * session.h  —  SYSTEM 后台与孩子交互会话 UI 进程之间的桥接
 *
 * Session 0 隔离：以 SYSTEM 运行的计划任务没有交互桌面，
 * 窗口/钩子必须在孩子登录的会话里、以普通权限运行。
 *
 * 通信方式：匿名管道，句柄通过 hStdInput 继承给 CreateProcessAsUser 启动的子进程。
 * 这样只有 SYSTEM 创建的那个 UI 进程持有管道读端，孩子自己起的进程拿不到句柄，
 * 无法伪造 UNLOCK 指令（比开放 DACL 的命名管道安全）。
 */
#ifndef KG_SESSION_H
#define KG_SESSION_H

#include "kg_agent.h"

/* 后台侧：启动/看护 UI 子进程 */
int  kg_session_init(void);
void kg_session_shutdown(void);
void kg_session_tick(void);          /* 定期调用，UI 进程死了就重建 */
int  kg_session_send(const char *cmd);  /* 发送一行命令，例如 "LOCK\n" */

/* UI 子进程侧：从 STD_INPUT_HANDLE 读命令并循环执行 */
void kg_ui_pipe_loop(void);

/* 当前进程是否处在有交互桌面的会话（--console 直接用本地 UI） */
int  kg_session_has_desktop(void);

/* 强制设置锁定状态（后台侧入口：有 UI 子进程则走管道，否则直接本地） */
int  kg_session_set_locked(int locked);
void kg_session_set_title(const char *title, const char *note);
void kg_session_pin(const char *text);

#endif /* KG_SESSION_H */
