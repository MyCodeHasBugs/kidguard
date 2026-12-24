#!/usr/bin/env bash
# ============================================================
#  家庭管控套件 —— MSYS2 / MinGW-w64 编译脚本
#  在 MSYS2 UCRT64 环境下运行：  ./build/build.sh
# ============================================================
set -euo pipefail

OUT="build/out"
mkdir -p "$OUT"

CFLAGS="-O2 -s -Wall -Wextra -Wno-unused-parameter -D_WIN32_WINNT=0x0601 -DWINVER=0x0601"
LDFLAGS="-lws2_32 -lshell32 -ladvapi32 -lole32 -luser32 -lgdi32 -lcomctl32 -lgdiplus"

echo "[1/4] 编译公共库..."
gcc $CFLAGS -Iinclude -c src/common/kg_common.c   -o "$OUT/kg_common.o"
gcc $CFLAGS -Iinclude -c src/common/kg_protocol.c -o "$OUT/kg_protocol.o"
gcc $CFLAGS -Iinclude -c src/common/kg_config.c   -o "$OUT/kg_config.o"

echo "[2/4] 编译孩子端 kg-agent.exe..."
gcc $CFLAGS -Iinclude -Isrc/agent \
    src/agent/main.c src/agent/net.c src/agent/control.c src/agent/lockwin.c \
    src/agent/elevate.c src/agent/watchdog.c src/agent/session.c src/injector/injector.c \
    "$OUT/kg_common.o" "$OUT/kg_protocol.o" "$OUT/kg_config.o" \
    -o "$OUT/kg-agent.exe" $LDFLAGS -mwindows

echo "[3/4] 编译 hookdll.dll..."
gcc $CFLAGS -shared -Isrc/injector \
    src/injector/hookdll.c \
    -o "$OUT/hookdll.dll" -luser32

echo "[4/4] 编译家长端 kg-parent.exe..."
# 家长端用 C++：GDI+ 只有 C++ 接口，Win32 没有等价的 C 版抗锯齿圆角绘制
g++ $CFLAGS -Iinclude -Isrc/parent \
    src/parent/main.cpp src/parent/net.c \
    "$OUT/kg_common.o" "$OUT/kg_protocol.o" "$OUT/kg_config.o" \
    -o "$OUT/kg-parent.exe" $LDFLAGS -mwindows

echo "[附加] 编译孩子端静默安装薄壳 kg-install.exe..."
gcc $CFLAGS -c src/installer/kg-install.c -o "$OUT/kg-install.o"
gcc $CFLAGS -o "$OUT/kg-install.exe" "$OUT/kg-install.o" -lshell32 -ladvapi32

echo
echo "完成，产物："
ls -la "$OUT"
