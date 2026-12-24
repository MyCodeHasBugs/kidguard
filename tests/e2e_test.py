#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
端到端测试：用真实编译出的 kg-agent.exe 验证
  1. 连接与握手（agent 连 mock 服务器并注册）
  2. 黑名单 taskkill（启动一个测试进程，下发黑名单后观察它被杀掉）
  3. 锁定窗口出现 + 标题为默认值
  4. 家长端改标题 -> 锁定窗口标题实时变更
  5. 解锁 -> 锁定窗口消失
  6. 黑名单移除后不再误杀

副作用提示：第 3~5 步会真的弹出全屏锁定窗口约 6 秒，并最小化其他窗口，
随后自动解锁恢复。
"""
import ctypes
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import threading
import time
from ctypes import wintypes

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "dist", "win")
PORT = int(os.environ.get("E2E_PORT", "54591"))
AGENT = os.path.join(BIN, "kg-agent.exe")

u32 = ctypes.windll.user32
u32.FindWindowW.restype = wintypes.HWND
u32.GetWindowTextW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]

children = []
lock = threading.Lock()
stop_flag = False


def send_frame(sock, obj):
    b = json.dumps(obj, ensure_ascii=False).encode("utf-8")
    sock.sendall(struct.pack(">I", len(b)) + b)


def recv_exact(sock, n):
    buf = b""
    while len(buf) < n:
        c = sock.recv(n - len(buf))
        if not c:
            return None
        buf += c
    return buf


def recv_frame(sock):
    h = recv_exact(sock, 4)
    if not h:
        return None
    n = struct.unpack(">I", h)[0]
    if n > 1024 * 1024:
        return None
    p = recv_exact(sock, n)
    if p is None:
        return None
    return json.loads(p.decode("utf-8"))


def serve_conn(conn, addr):
    try:
        m = recv_frame(conn)
        if not m:
            return
        role = m.get("role", "child")
        print(f"[server] 新连接 role={role} msg={m}", flush=True)
        if role != "child":
            return
        dev = m.get("dev") or f"test-{addr[1]}"
        send_frame(conn, {"cmd": 2, "dev": dev})
        with lock:
            children.append((dev, conn))
        print(f"[server] 孩子端注册成功 dev={dev} name={m.get('name')}", flush=True)
        # 继续收状态上报
        while not stop_flag:
            msg = recv_frame(conn)
            if msg is None:
                break
            print(f"[server] 收到上报 cmd={msg.get('cmd')} locked={msg.get('locked')}", flush=True)
    except Exception as e:
        print("[server] 连接异常:", e, flush=True)
    finally:
        try:
            conn.close()
        except Exception:
            pass


def server_loop():
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", PORT))
    srv.listen(8)
    srv.settimeout(1)
    print(f"[server] 监听 127.0.0.1:{PORT}", flush=True)
    while not stop_flag:
        try:
            c, a = srv.accept()
        except socket.timeout:
            continue
        threading.Thread(target=serve_conn, args=(c, a), daemon=True).start()
    srv.close()


def find_lock_window():
    h = u32.FindWindowW("KidGuardLockWindow", None)
    if not h:
        return None, ""
    buf = ctypes.create_unicode_buffer(512)
    u32.GetWindowTextW(h, buf, 512)
    return h, buf.value


def broadcast(cmd_obj):
    with lock:
        targets = list(children)
    for dev, conn in targets:
        try:
            send_frame(conn, cmd_obj)
        except Exception as e:
            print("发送失败:", e)


def wait_child(timeout=10):
    t0 = time.time()
    while time.time() - t0 < timeout:
        with lock:
            if children:
                return True
        time.sleep(0.2)
    return False


results = []


def check(name, ok, detail=""):
    results.append((name, ok, detail))
    print(f"{'✅' if ok else '❌'} {name}  {detail}", flush=True)


def main():
    global stop_flag
    if not os.path.exists(AGENT):
        print("找不到", AGENT)
        sys.exit(2)

    threading.Thread(target=server_loop, daemon=True).start()
    time.sleep(0.5)

    env = dict(os.environ)
    env["KG_SERVER_HOST"] = "127.0.0.1"
    env["KG_SERVER_PORT"] = str(PORT)
    agent = subprocess.Popen([AGENT, "--console"], env=env,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    print(f"agent pid={agent.pid}", flush=True)

    try:
        # 1) 握手
        ok = wait_child(10)
        check("1. agent 连接并注册到服务器", ok)
        if not ok:
            return

        time.sleep(1.5)  # 等黑名单首轮扫描

        # 2) 黑名单：复制一个 explorer 子进程副本（用无害的 timeout/ping 命令副本）
        tmpdir = os.path.join(os.environ["TEMP"], "kg-e2e")
        os.makedirs(tmpdir, exist_ok=True)
        fake = os.path.join(tmpdir, "kge2efake.exe")
        shutil.copyfile(r"C:\Windows\System32\notepad.exe", fake)

        # 先设空黑名单，启动它，确认能活着
        broadcast({"cmd": 19, "kills": []})
        time.sleep(0.5)
        p = subprocess.Popen([fake], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(1.5)
        alive_before = p.poll() is None
        check("2a. 未设黑名单时测试进程正常运行", alive_before)

        # 下发黑名单
        broadcast({"cmd": 19, "kills": [{"exe": "kge2efake.exe", "display": "测试程序"}]})
        time.sleep(2.5)
        killed = p.poll() is not None
        check("2b. 下发黑名单后进程被 taskkill", killed, f"返回码={p.poll()}")

        # 移出黑名单再测一次（不杀）
        broadcast({"cmd": 19, "kills": []})
        time.sleep(0.5)
        p2 = subprocess.Popen([fake], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(2.0)
        check("2c. 清空黑名单后不再误杀", p2.poll() is None)
        if p2.poll() is None:
            p2.kill()
        try:
            p.kill()
        except Exception:
            pass

        # 3) 锁定
        broadcast({"cmd": 16})
        time.sleep(1.5)
        h, title = find_lock_window()
        check("3. 锁定后窗口出现且标题正确", h is not None and title == "你的电脑已被锁定",
              f"标题='{title}'")

        # 4) 家长端改标题
        broadcast({"cmd": 18, "title": "家长测试：该睡觉了"})
        time.sleep(1.5)
        h2, title2 = find_lock_window()
        check("4. 家长端改标题实时生效", title2 == "家长测试：该睡觉了", f"标题='{title2}'")

        # 5) 解锁
        broadcast({"cmd": 17})
        time.sleep(1.5)
        h3, _ = find_lock_window()
        check("5. 解锁后锁定窗口消失", h3 is None)

        # 确保一定解锁（兜底）
        broadcast({"cmd": 17})
    finally:
        try:
            broadcast({"cmd": 17})
        except Exception:
            pass
        agent.terminate()
        try:
            agent.wait(timeout=5)
        except Exception:
            agent.kill()
        time.sleep(0.5)
        logp = os.path.join(os.environ["ProgramData"], "KidGuard", "agent.log")
        if os.path.exists(logp):
            print("\n---- agent.log 尾部 ----")
            with open(logp, "rb") as f:
                data = f.read().decode("utf-8", errors="replace")
            print("\n".join(data.splitlines()[-25:]))


if __name__ == "__main__":
    main()
    failed = [r for r in results if not r[1]]
    print("\n" + "=" * 50)
    print(f"通过 {len(results) - len(failed)}/{len(results)}")
    sys.exit(1 if failed else 0)
