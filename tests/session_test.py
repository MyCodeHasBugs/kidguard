#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Session 0 双层架构专项测试。

启动 kg-agent.exe --service（launcher -> worker -> UI 子进程），验证：
  1. 后台通过匿名管道下发 LOCK，交互会话里的 UI 子进程弹出锁定窗口
  2. 后台下发 SET_TITLE，UI 子进程标题实时更新
  3. 杀掉 UI 子进程，后台自动重建并重放当前锁定状态
  4. 后台下发 UNLOCK，窗口消失

全程用 ctypes 枚举/终止进程，不依赖 wmic/taskkill 等外部工具。
注：测试环境非 SYSTEM，走 CreateProcessW 回退分支；匿名管道、看护、重放逻辑
    与真机 CreateProcessAsUser 完全一致。
"""
import ctypes
import json
import os
import re
import socket
import struct
import subprocess
import sys
import threading
import time
from ctypes import wintypes

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "dist", "inner")
AGENT = os.path.join(BIN, "kg-agent.exe")
LOG = os.path.join(os.environ["ProgramData"], "KidGuard", "agent.log")
PORT = int(os.environ.get("SESSION_PORT", "54598"))

u32 = ctypes.windll.user32
k32 = ctypes.windll.kernel32
u32.FindWindowW.restype = wintypes.HWND
u32.FindWindowW.argtypes = [wintypes.LPCWSTR, wintypes.LPCWSTR]
u32.GetWindowTextW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]

conn_holder = []
results = []


def check(name, ok, detail=""):
    results.append(ok)
    print(f"{'✅' if ok else '❌'} {name}  {detail}", flush=True)


def send_frame(s, obj):
    b = json.dumps(obj, ensure_ascii=False).encode("utf-8")
    s.sendall(struct.pack(">I", len(b)) + b)


def recv_exact(s, n):
    buf = b""
    while len(buf) < n:
        c = s.recv(n - len(buf))
        if not c:
            return None
        buf += c
    return buf


def recv_frame(s):
    h = recv_exact(s, 4)
    if not h:
        return None
    n = struct.unpack(">I", h)[0]
    p = recv_exact(s, n)
    return None if p is None else json.loads(p.decode("utf-8"))


def client_thread(conn):
    try:
        hello = recv_frame(conn)
        conn_holder.append(conn)
        send_frame(conn, {"cmd": 2, "dev": hello.get("dev")})
        while recv_frame(conn) is not None:
            pass
    except Exception:
        pass


def server_thread():
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", PORT))
    s.listen(8)
    end = time.time() + 60
    while time.time() < end:
        s.settimeout(0.5)
        try:
            c, _ = s.accept()
        except socket.timeout:
            continue
        threading.Thread(target=client_thread, args=(c,), daemon=True).start()


def lock_window():
    h = u32.FindWindowW("KidGuardLockWindow", None)
    if not h:
        return None, ""
    buf = ctypes.create_unicode_buffer(512)
    u32.GetWindowTextW(h, buf, 512)
    return h, buf.value


class PROCESSENTRY32W(ctypes.Structure):
    _fields_ = [("dwSize", wintypes.DWORD), ("cntUsage", wintypes.DWORD),
                ("th32ProcessID", wintypes.DWORD), ("th32DefaultHeapID", ctypes.c_void_p),
                ("th32ModuleID", wintypes.DWORD), ("cntThreads", wintypes.DWORD),
                ("th32ParentProcessID", wintypes.DWORD), ("pcPriClassBase", ctypes.c_long),
                ("dwFlags", wintypes.DWORD), ("szExeFile", wintypes.WCHAR * 260)]


def list_agent_pids():
    snap = k32.CreateToolhelp32Snapshot(0x00000002, 0)
    if snap == ctypes.c_void_p(-1).value:
        return []
    pe = PROCESSENTRY32W()
    pe.dwSize = ctypes.sizeof(pe)
    pids = []
    if k32.Process32FirstW(snap, ctypes.byref(pe)):
        while True:
            if pe.szExeFile.lower() == "kg-agent.exe":
                pids.append(pe.th32ProcessID)
            if not k32.Process32NextW(snap, ctypes.byref(pe)):
                break
    k32.CloseHandle(snap)
    return pids


def kill_pid(pid):
    h = k32.OpenProcess(0x0001, False, pid)   # PROCESS_TERMINATE
    if h:
        k32.TerminateProcess(h, 0)
        k32.CloseHandle(h)


def read_ui_pids_from_log():
    if not os.path.exists(LOG):
        return []
    with open(LOG, "rb") as f:
        txt = f.read().decode("utf-8", errors="replace")
    return [int(x) for x in re.findall(r"UI 子进程已启动 pid=(\d+)", txt)]


def main():
    cfg = os.path.join(os.environ["ProgramData"], "KidGuard", "rules.json")
    if os.path.exists(cfg):
        try:
            os.remove(cfg)
        except OSError:
            pass

    for pid in list_agent_pids():
        kill_pid(pid)
    time.sleep(0.5)

    threading.Thread(target=server_thread, daemon=True).start()
    time.sleep(0.4)

    env = dict(os.environ)
    env["KG_SERVER_HOST"] = "127.0.0.1"
    env["KG_SERVER_PORT"] = str(PORT)
    launcher = subprocess.Popen([AGENT, "--service"], env=env,
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    try:
        t0 = time.time()
        while time.time() - t0 < 12 and not conn_holder:
            time.sleep(0.2)
        check("1. launcher -> worker -> UI 子进程链路启动并连上服务器", len(conn_holder) > 0)
        if not conn_holder:
            return
        time.sleep(1.5)

        c = conn_holder[0]
        send_frame(c, {"cmd": 18, "title": "你的电脑已被锁定"})
        time.sleep(0.8)
        send_frame(c, {"cmd": 16})
        time.sleep(1.8)
        h, title = lock_window()
        check("2. 匿名管道下发 LOCK，UI 子进程弹出锁定窗口",
              h is not None and title == "你的电脑已被锁定", f"标题='{title}'")

        send_frame(c, {"cmd": 18, "title": "双层架构测试标题"})
        time.sleep(1.5)
        h2, title2 = lock_window()
        check("3. 匿名管道下发 TITLE，标题实时更新",
              title2 == "双层架构测试标题", f"标题='{title2}'")

        ui_pids = read_ui_pids_from_log()
        check("4a. 日志中可见 UI 子进程 PID", len(ui_pids) >= 1, f"pids={ui_pids}")
        for pid in ui_pids:
            kill_pid(pid)
        time.sleep(5.0)    # control_thread 每 2 秒 tick
        h3, title3 = lock_window()
        check("4b. UI 子进程被杀后自动重建并重放锁定态",
              h3 is not None and title3 == "双层架构测试标题", f"标题='{title3}'")

        send_frame(c, {"cmd": 17})
        time.sleep(1.5)
        h4, _ = lock_window()
        check("5. 匿名管道下发 UNLOCK，窗口消失", h4 is None)
    finally:
        try:
            if conn_holder:
                send_frame(conn_holder[0], {"cmd": 17})
        except Exception:
            pass
        time.sleep(0.5)
        launcher.terminate()
        try:
            launcher.wait(timeout=3)
        except Exception:
            launcher.kill()
        for pid in list_agent_pids():
            kill_pid(pid)
        if os.path.exists(LOG):
            with open(LOG, "rb") as f:
                txt = f.read().decode("utf-8", errors="replace")
            lines = txt.splitlines()
            idx = max([i for i, l in enumerate(lines) if "启动 mode=service" in l] or [max(0, len(lines) - 40)])
            print("\n---- agent.log（本次启动）----")
            print("\n".join(lines[idx:])[:2500])


if __name__ == "__main__":
    main()
    print(f"\n通过 {sum(results)}/{len(results)}")
    sys.exit(0 if all(results) else 1)
