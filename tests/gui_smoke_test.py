#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
家长端 GUI 冒烟测试：
  1. 起真实 kg-server.exe
  2. 起一个真实 kg-agent.exe（孩子端上线）
  3. 起真实 kg-parent.exe（连本地测试服务器）
  4. 用 PrintWindow 把家长端窗口抓成 PNG（不干扰用户屏幕）
  5. 检查家长端日志
"""
import ctypes
import os
import struct
import subprocess
import sys
import time
import zlib
from ctypes import wintypes

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "dist", "inner")
PORT = int(os.environ.get("GUI_PORT", "54595"))
LOCAL_PORT = int(os.environ.get("GUI_LOCAL_PORT", "54596"))
SHOT = os.path.join(ROOT, "dist", "parent-gui.png")

u32 = ctypes.windll.user32
g32 = ctypes.windll.gdi32
u32.FindWindowW.restype = wintypes.HWND
u32.FindWindowW.argtypes = [wintypes.LPCWSTR, wintypes.LPCWSTR]
u32.GetWindowRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
u32.GetDC.argtypes = [wintypes.HWND]
u32.GetDC.restype = wintypes.HDC
u32.ReleaseDC.argtypes = [wintypes.HWND, wintypes.HDC]
u32.PrintWindow.argtypes = [wintypes.HWND, wintypes.HDC, wintypes.UINT]
u32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
u32.GetWindowTextW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]

g32.CreateCompatibleDC.argtypes = [wintypes.HDC]
g32.CreateCompatibleDC.restype = wintypes.HDC
g32.CreateCompatibleBitmap.argtypes = [wintypes.HDC, ctypes.c_int, ctypes.c_int]
g32.CreateCompatibleBitmap.restype = wintypes.HBITMAP
g32.SelectObject.argtypes = [wintypes.HDC, wintypes.HANDLE]
g32.SelectObject.restype = wintypes.HANDLE
g32.DeleteObject.argtypes = [wintypes.HANDLE]
g32.DeleteDC.argtypes = [wintypes.HDC]
g32.BitBlt.argtypes = [wintypes.HDC, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                      wintypes.HDC, ctypes.c_int, ctypes.c_int, wintypes.DWORD]


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [("biSize", wintypes.DWORD), ("biWidth", ctypes.c_long), ("biHeight", ctypes.c_long),
                ("biPlanes", wintypes.WORD), ("biBitCount", wintypes.WORD), ("biCompression", wintypes.DWORD),
                ("biSizeImage", wintypes.DWORD), ("biXPelsPerMeter", ctypes.c_long),
                ("biYPelsPerMeter", ctypes.c_long), ("biClrUsed", wintypes.DWORD), ("biClrImportant", wintypes.DWORD)]


class BITMAPINFO(ctypes.Structure):
    _fields_ = [("bmiHeader", BITMAPINFOHEADER), ("bmiColors", wintypes.DWORD * 3)]


g32.GetDIBits.argtypes = [wintypes.HDC, wintypes.HBITMAP, wintypes.UINT, wintypes.UINT,
                         ctypes.c_void_p, ctypes.c_void_p, wintypes.UINT]


def write_png(path, w, h, rgb):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff)
    raw = b"".join(b"\x00" + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))
    png = (b"\x89PNG\r\n\x1a\n"
           + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
           + chunk(b"IDAT", zlib.compress(raw, 6))
           + chunk(b"IEND", b""))
    with open(path, "wb") as f:
        f.write(png)


def capture(hwnd, out):
    rc = wintypes.RECT()
    u32.GetWindowRect(hwnd, ctypes.byref(rc))
    w, h = rc.right - rc.left, rc.bottom - rc.top
    hdc = u32.GetDC(hwnd)
    mem = g32.CreateCompatibleDC(hdc)
    bmp = g32.CreateCompatibleBitmap(hdc, w, h)
    old = g32.SelectObject(mem, bmp)
    # PW_RENDERFULLCONTENT = 2，不依赖 BitBlt 的 DC（用 PrintWindow 更稳）
    u32.PrintWindow(hwnd, mem, 2)
    u32.PrintWindow(hwnd, mem, 0)

    bi = BITMAPINFO()
    bi.bmiHeader.biSize = ctypes.sizeof(BITMAPINFOHEADER)
    bi.bmiHeader.biWidth = w
    bi.bmiHeader.biHeight = -h   # 自上而下
    bi.bmiHeader.biPlanes = 1
    bi.bmiHeader.biBitCount = 32
    bi.bmiHeader.biCompression = 0
    buf = (ctypes.c_ubyte * (w * h * 4))()
    got = g32.GetDIBits(mem, bmp, 0, h, buf, ctypes.byref(bi), 0)

    rgb = bytearray(w * h * 3)
    for i in range(w * h):
        b, g, r = buf[i * 4], buf[i * 4 + 1], buf[i * 4 + 2]
        rgb[i * 3] = r
        rgb[i * 3 + 1] = g
        rgb[i * 3 + 2] = b

    g32.SelectObject(mem, old)
    g32.DeleteObject(bmp)
    g32.DeleteDC(mem)
    u32.ReleaseDC(hwnd, hdc)
    write_png(out, w, h, bytes(rgb))
    return w, h, got


def main():
    srv = subprocess.Popen([os.path.join(BIN, "kg-server.exe"), str(PORT)],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(1)

    env = dict(os.environ)
    env["KG_SERVER_HOST"] = "127.0.0.1"
    env["KG_SERVER_PORT"] = str(PORT)
    agent = subprocess.Popen([os.path.join(BIN, "kg-agent.exe"), "--console"], env=env,
                             stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(1.5)

    penv = dict(env)
    penv["KG_LOCAL_PORT"] = str(LOCAL_PORT)
    parent = subprocess.Popen([os.path.join(BIN, "kg-parent.exe")], env=penv,
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    try:
        time.sleep(6.0)
        hwnd = u32.FindWindowW("KidGuardParent", None)
        if not hwnd:
            print("❌ 未找到家长端窗口（程序可能崩溃）")
            return
        buf = ctypes.create_unicode_buffer(256)
        u32.GetWindowTextW(hwnd, buf, 256)
        print(f"窗口标题: {buf.value}")
        w, h, got = capture(hwnd, SHOT)
        print(f"已截图: {SHOT}  ({w}x{h})")

        # 依次切到「锁定管控」「程序黑名单」页截图，验证各页面渲染
        for page_idx, name in [(1, "lock"), (2, "kill")]:
            x = 100
            y = 100 + page_idx * 48 + 19
            lp = (y << 16) | (x & 0xFFFF)
            u32.PostMessageW(hwnd, 0x0201, 1, lp)    # WM_LBUTTONDOWN
            u32.PostMessageW(hwnd, 0x0202, 0, lp)    # WM_LBUTTONUP
            time.sleep(1.2)
            out2 = os.path.join(ROOT, "dist", f"parent-gui-{name}.png")
            capture(hwnd, out2)
            print("已截图:", out2)

        plog = os.path.join(os.environ["ProgramData"], "KidGuard", "parent.log")
        if os.path.exists(plog):
            with open(plog, "rb") as f:
                txt = f.read().decode("utf-8", errors="replace")
            print("parent.log 行数:", len(txt.splitlines()))
    finally:
        parent.terminate()
        agent.terminate()
        srv.terminate()
        for p in (parent, agent, srv):
            try:
                p.wait(timeout=3)
            except Exception:
                p.kill()


if __name__ == "__main__":
    main()
