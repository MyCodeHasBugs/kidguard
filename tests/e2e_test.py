#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
端到端测试 v2：真实 kg-server.exe + 真实 kg-agent.exe + 脚本扮演的家长端协议。

链路：  测试脚本(家长端协议) <---> kg-server.exe <---> kg-agent.exe

验证：
  1. 服务器能看到孩子端上线（设备列表推送 / 拉取）
  2. 定向命令路由：黑名单 taskkill（测试进程被杀）与清除黑名单
  3. 锁定指令 -> 全屏锁定窗口出现，标题为默认「你的电脑已被锁定」
  4. 家长端改标题 -> 锁定窗口标题实时变为新值
  5. 解锁 -> 窗口消失

说明：第 3~5 步会真的锁定屏幕约 5 秒，期间最小化其他窗口，随后自动解锁恢复。
"""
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
PORT = int(os.environ.get("E2E_PORT", "54592"))
AGENT = os.path.join(BIN, "kg-agent.exe")
SERVER = os.path.join(BIN, "kg-server.exe")

u32 = ctypes.windll.user32
u32.FindWindowW.restype = wintypes.HWND
u32.GetWindowTextW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]

inbox = queue.Queue()
results = []


def check(name, ok, detail=""):
    results.append(ok)
    print(f"{'✅' if ok else '❌'} {name}  {detail}", flush=True)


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
    p = recv_exact(sock, n)
    if p is None:
        return None
    return json.loads(p.decode("utf-8"))


def reader_loop(sock):
    try:
        while True:
            m = recv_frame(sock)
            if m is None:
                break
            inbox.put(m)
    except Exception:
        pass


def find_lock_window():
    h = u32.FindWindowW("KidGuardLockWindow", None)
    if not h:
        return None, ""
    buf = ctypes.create_unicode_buffer(512)
    u32.GetWindowTextW(h, buf, 512)
    return h, buf.value


def collect(seconds):
    out = []
    t0 = time.time()
    while time.time() - t0 < seconds:
        try:
            out.append(inbox.get(timeout=0.1))
        except queue.Empty:
            pass
    return out


def drain_list():
    while True:
        try:
            inbox.get_nowait()
        except queue.Empty:
            return


def main():
    if not (os.path.exists(AGENT) and os.path.exists(SERVER)):
        print("缺少编译产物", AGENT, SERVER)
        sys.exit(2)

    srv_log = open(os.path.join(os.environ["TEMP"], "kg-e2e-server.log"), "wb")
    srv_proc = subprocess.Popen([SERVER, str(PORT)], stdout=srv_log,
                                stderr=subprocess.STDOUT)
    time.sleep(1.0)
    print(f"server pid={srv_proc.pid}", flush=True)

    cfg = os.path.join(os.environ["ProgramData"], "KidGuard", "rules.json")
    if os.path.exists(cfg):
        try:
            os.remove(cfg)
        except OSError:
            pass

    env = dict(os.environ)
    env["KG_SERVER_HOST"] = "127.0.0.1"
    env["KG_SERVER_PORT"] = str(PORT)
    agent = subprocess.Popen([AGENT, "--console"], env=env,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE)

    psock = None
    try:
        # 等 agent 连上服务器
        time.sleep(2.5)

        # 家长端（脚本模拟）连服务器
        psock = socket.create_connection(("127.0.0.1", PORT), timeout=5)
        threading.Thread(target=reader_loop, args=(psock,), daemon=True).start()
        send_frame(psock, {"cmd": 1, "role": "parent", "ver": "1.0.0"})
        msgs = collect(2.0)

        devs = []
        for m in msgs:
            if m.get("type") in ("list", "hello") and m.get("devices"):
                devs = [d["dev"] for d in m["devices"]]
            if m.get("type") == "hello" and m.get("dev"):
                devs.append(m["dev"])
        devs = list(dict.fromkeys(devs))

        # 主动拉一次列表确认
        send_frame(psock, {"cmd": 33, "type": "list"})
        for m in collect(1.5):
            if m.get("type") == "list":
                devs = [d["dev"] for d in m.get("devices", [])]
        print("设备列表:", devs, flush=True)
        check("1. 孩子端在服务器上线且家长端可见", len(devs) >= 1, f"devs={devs}")
        target = devs[0] if devs else "*"

        # 2) 黑名单测试
        tmpdir = os.path.join(os.environ["TEMP"], "kg-e2e")
        os.makedirs(tmpdir, exist_ok=True)
        fake = os.path.join(tmpdir, "kge2efake.exe")
        shutil.copyfile(r"C:\Windows\System32\ping.exe", fake)

        send_frame(psock, {"cmd": 19, "target": target, "kills": []})
        time.sleep(0.6)
        p = subprocess.Popen([fake, "-t", "127.0.0.1"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(1.2)
        check("2a. 未设黑名单时测试程序正常运行", p.poll() is None)

        send_frame(psock, {"cmd": 19, "target": target,
                           "kills": [{"exe": "kge2efake.exe", "display": "测试程序"}]})
        time.sleep(2.8)
        check("2b. 下发黑名单后进程被终止", p.poll() is not None, f"返回码={p.poll()}")
        try:
            p.kill()
        except Exception:
            pass

        send_frame(psock, {"cmd": 19, "target": target, "kills": []})
        time.sleep(0.8)
        p2 = subprocess.Popen([fake, "-t", "127.0.0.1"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(2.0)
        check("2c. 清空黑名单后不再误杀", p2.poll() is None)
        if p2.poll() is None:
            p2.kill()

        # 3) 锁定
        send_frame(psock, {"cmd": 18, "target": target, "title": "你的电脑已被锁定"})
        time.sleep(0.6)
        send_frame(psock, {"cmd": 16, "target": target})
        time.sleep(1.6)
        h, title = find_lock_window()
        check("3. 锁定后窗口出现且标题正确", h is not None and title == "你的电脑已被锁定",
              f"标题='{title}'")

        # 4) 改标题
        send_frame(psock, {"cmd": 18, "target": target, "title": "家长测试：该睡觉了"})
        time.sleep(1.6)
        h2, title2 = find_lock_window()
        check("4. 家长端改标题实时生效", title2 == "家长测试：该睡觉了", f"标题='{title2}'")

        # 5) 解锁
        send_frame(psock, {"cmd": 17, "target": target})
        time.sleep(1.5)
        h3, _ = find_lock_window()
        check("5. 解锁后锁定窗口消失", h3 is None)

        # 定向性验证：故意发给不存在的设备，不应锁定
        send_frame(psock, {"cmd": 16, "target": "不存在的设备XYZ"})
        time.sleep(1.5)
        h4, _ = find_lock_window()
        check("6. target 定向路由正确（非目标设备不执行）", h4 is None)

        # 兜底解锁
        send_frame(psock, {"cmd": 17, "target": "*"})

    finally:
        if psock:
            try:
                send_frame(psock, {"cmd": 17, "target": "*"})
            except Exception:
                pass
            time.sleep(0.8)
            psock.close()
        agent.terminate()
        try:
            agent.wait(timeout=5)
        except Exception:
            agent.kill()
        srv_proc.terminate()
        try:
            srv_log.close()
        except Exception:
            pass
        try:
            srv_proc.wait(timeout=3)
        except Exception:
            srv_proc.kill()

        sl = os.path.join(os.environ["TEMP"], "kg-e2e-server.log")
        if os.path.exists(sl):
            with open(sl, "rb") as f:
                print("\n---- server.log ----")
                print(f.read().decode("utf-8", errors="replace")[-1500:])

        logp = os.path.join(os.environ["ProgramData"], "KidGuard", "agent.log")
        if os.path.exists(logp):
            with open(logp, "rb") as f:
                data = f.read().decode("utf-8", errors="replace")
            print("\n---- agent.log 尾部 ----")
            print("\n".join(data.splitlines()[-22:]))


if __name__ == "__main__":
    main()
    failed = sum(1 for r in results if not r)
    print("\n" + "=" * 50)
    print(f"通过 {len(results) - failed}/{len(results)}")
    sys.exit(1 if failed else 0)
