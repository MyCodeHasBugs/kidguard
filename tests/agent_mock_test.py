#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""只测 agent 侧功能（内置正确的 mock 服务器，绕开中转 server 排查 agent）"""
import ctypes
import json
import os
import queue
import shutil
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
PORT = int(os.environ.get("MOCK_PORT", "54593"))

u32 = ctypes.windll.user32
u32.FindWindowW.restype = wintypes.HWND
u32.GetWindowTextW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]

child_conn = []
results = []
lock = threading.Lock()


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
        print("[mock] 收到 hello:", hello, flush=True)
        dev = hello.get("dev", "test")
        with lock:
            child_conn.append(conn)
        send_frame(conn, {"cmd": 2, "dev": dev})
        while True:
            m = recv_frame(conn)
            if m is None:
                break
            print("[mock] 上报:", m.get("cmd"), "locked=", m.get("locked"), flush=True)
    except Exception as e:
        print("[mock] 异常:", e, flush=True)


def server_thread():
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", PORT))
    s.listen(8)
    while True:
        c, _ = s.accept()
        threading.Thread(target=client_thread, args=(c,), daemon=True).start()


def to_child(obj):
    with lock:
        targets = list(child_conn)
    for c in targets:
        send_frame(c, obj)


def find_lock():
    h = u32.FindWindowW("KidGuardLockWindow", None)
    if not h:
        return None, ""
    buf = ctypes.create_unicode_buffer(512)
    u32.GetWindowTextW(h, buf, 512)
    return h, buf.value


def check(name, ok, detail=""):
    results.append(ok)
    print(f"{'✅' if ok else '❌'} {name}  {detail}", flush=True)


def main():
    threading.Thread(target=server_thread, daemon=True).start()
    time.sleep(0.4)

    # 清理残留规则文件，保证默认标题断言可重复
    cfg = os.path.join(os.environ["ProgramData"], "KidGuard", "rules.json")
    if os.path.exists(cfg):
        try:
            os.remove(cfg)
        except OSError as e:
            print("删除旧 rules.json 失败:", e)

    env = dict(os.environ)
    env["KG_SERVER_HOST"] = "127.0.0.1"
    env["KG_SERVER_PORT"] = str(PORT)
    agent = subprocess.Popen([AGENT, "--console"], env=env,
                             stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        t0 = time.time()
        while time.time() - t0 < 8 and not child_conn:
            time.sleep(0.2)
        check("1. agent 连接并注册到服务器", len(child_conn) > 0)
        if not child_conn:
            return
        time.sleep(1.2)

        # 黑名单
        tmpdir = os.path.join(os.environ["TEMP"], "kg-e2e")
        os.makedirs(tmpdir, exist_ok=True)
        fake = os.path.join(tmpdir, "kge2efake.exe")
        shutil.copyfile(r"C:\Windows\System32\ping.exe", fake)

        to_child({"cmd": 19, "kills": []})
        time.sleep(0.6)
        p = subprocess.Popen([fake, "-t", "127.0.0.1"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(1.5)
        check("2a. 未设黑名单时测试进程正常", p.poll() is None)

        to_child({"cmd": 19, "kills": [{"exe": "kge2efake.exe", "display": "测试"}]})
        time.sleep(3.0)
        check("2b. 下发黑名单后进程被终止", p.poll() is not None, f"返回码={p.poll()}")
        if p.poll() is None:
            p.kill()

        to_child({"cmd": 19, "kills": []})
        time.sleep(0.8)
        p2 = subprocess.Popen([fake, "-t", "127.0.0.1"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(2.5)
        check("2c. 清空黑名单后不再误杀", p2.poll() is None)
        if p2.poll() is None:
            p2.kill()

        # 显式下发默认标题再锁定（避免受历史配置影响）
        to_child({"cmd": 18, "title": "你的电脑已被锁定"})
        time.sleep(0.6)
        # 锁定
        to_child({"cmd": 16})
        time.sleep(1.6)
        h, t = find_lock()
        check("3. 锁定窗口出现且标题为默认标题", h is not None and t == "你的电脑已被锁定", f"标题='{t}'")

        # 改标题
        to_child({"cmd": 18, "title": "家长测试：该睡觉了"})
        time.sleep(1.6)
        h2, t2 = find_lock()
        check("4. 改标题实时生效", t2 == "家长测试：该睡觉了", f"标题='{t2}'")

        # 解锁
        to_child({"cmd": 17})
        time.sleep(1.5)
        h3, _ = find_lock()
        check("5. 解锁后锁定窗口消失", h3 is None)
        to_child({"cmd": 17})
    finally:
        try:
            to_child({"cmd": 17})
        except Exception:
            pass
        time.sleep(0.5)
        logp = os.path.join(os.environ["ProgramData"], "KidGuard", "agent.log")
        if os.path.exists(logp):
            with open(logp, "rb") as f:
                data = f.read().decode("utf-8", errors="replace")
            lines = data.splitlines()
            # 只看本次启动之后的
            idx = max([i for i, l in enumerate(lines) if "启动 mode=" in l] or [0])
            print("\n---- agent.log（本次启动）----")
            print("\n".join(lines[idx:])[:3000])
        agent.terminate()
        try:
            agent.wait(timeout=4)
        except Exception:
            agent.kill()


if __name__ == "__main__":
    main()
    print(f"\n通过 {sum(results)}/{len(results)}")
    sys.exit(0 if all(results) else 1)
