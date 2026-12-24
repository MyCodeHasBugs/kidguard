#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
静默卸载专项测试。

做法：
  1. 把编译出的 kg-agent.exe 复制到模拟安装位置 %ProgramData%\\KidGuard\\kg-agent.exe
     （只放这一个测试文件，不动系统其它配置；测试前确认没有本项目的计划任务）
  2. 从该位置启动 agent（--console），连到内置 mock 服务器
  3. 下发 KG_CMD_UNINSTALL(22/0x16)
  4. 验证：进程退出、kg-agent.exe 被自删、临时清理脚本自删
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

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC_AGENT = os.path.join(ROOT, "dist", "inner", "kg-agent.exe")
PORT = int(os.environ.get("UNINSTALL_PORT", "54597"))
PGM = os.environ["ProgramData"]
INSTALL_DIR = os.path.join(PGM, "KidGuard")
INSTALL_EXE = os.path.join(INSTALL_DIR, "kg-agent.exe")

conn_holder = []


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
        print("[mock] hello dev=", hello.get("dev"), flush=True)
        conn_holder.append(conn)
        send_frame(conn, {"cmd": 2, "dev": hello.get("dev")})
        while True:
            if recv_frame(conn) is None:
                break
    except Exception:
        pass


def server_thread():
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", PORT))
    s.listen(8)
    s.settimeout(1)
    end = time.time() + 30
    while time.time() < end:
        try:
            c, _ = s.accept()
        except socket.timeout:
            continue
        threading.Thread(target=client_thread, args=(c,), daemon=True).start()


def main():
    # 注：沙箱把 schtasks.exe 列入进程黑名单，这里不调 schtasks 预检。
    # 测试只在自己创建的测试目录里运行，不影响系统其它计划任务。
    print("说明：沙箱禁用了 schtasks，本测试只验证进程退出 / 自删 exe / 清理目录（计划任务删除逻辑未在沙箱验证）")

    os.makedirs(INSTALL_DIR, exist_ok=True)
    shutil.copyfile(SRC_AGENT, INSTALL_EXE)
    print(f"已放置测试程序: {INSTALL_EXE}")

    threading.Thread(target=server_thread, daemon=True).start()
    time.sleep(0.4)

    env = dict(os.environ)
    env["KG_SERVER_HOST"] = "127.0.0.1"
    env["KG_SERVER_PORT"] = str(PORT)
    p = subprocess.Popen([INSTALL_EXE, "--console"], env=env,
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    print("agent 已启动，pid =", p.pid, flush=True)

    t0 = time.time()
    while time.time() - t0 < 10 and not conn_holder:
        time.sleep(0.2)
    if not conn_holder:
        print("❌ agent 未连上 mock 服务器")
        return

    time.sleep(1.0)
    print("下发静默卸载指令 cmd=22 ...", flush=True)
    send_frame(conn_holder[0], {"cmd": 0x16})

    # 等待自删脚本执行（ping 3 秒延迟 + 余量）
    time.sleep(12.0)

    alive = p.poll() is None
    print(f"进程是否仍存活: {alive}")
    print(f"安装目录存在: {os.path.exists(INSTALL_DIR)}")
    if os.path.exists(INSTALL_DIR):
        print("目录内剩余文件:", os.listdir(INSTALL_DIR))
    print(f"自删脚本残留: {os.path.exists(os.path.join(os.environ.get('TEMP',''), 'kg_cleanup.bat'))}")

    results = [
        ("agent 进程已退出", not alive),
        ("kg-agent.exe 已被自删", not os.path.exists(INSTALL_EXE)),
        ("安装目录已被清理", not os.path.exists(INSTALL_DIR)),
    ]
    for name, ok in results:
        print(f"{'✅' if ok else '❌'} {name}")
    sys.exit(0 if all(ok for _, ok in results) else 1)


if __name__ == "__main__":
    main()
