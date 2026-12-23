@echo off
setlocal enabledelayedexpansion
rem ============================================================
rem  家庭管控套件 —— 本地编译脚本
rem  需要 MinGW-w64 (UCRT64) 环境，gcc 在 PATH 中
rem ============================================================

set CC=gcc
set OUT=build\out
if not exist "%OUT%" mkdir "%OUT%"

set CFLAGS=-O2 -s -Wall -Wextra -Wno-unused-parameter -D_WIN32_WINNT=0x0601 -DWINVER=0x0601 -DUNICODE -D_UNICODE
set LDFLAGS=-lws2_32 -lshell32 -ladvapi32 -lole32 -luser32 -lgdi32 -lcomctl32 -lgdiplus

echo [1/4] 编译公共库...
%CC% %CFLAGS% -Iinclude -c src\common\kg_common.c   -o %OUT%\kg_common.o
%CC% %CFLAGS% -Iinclude -c src\common\kg_protocol.c -o %OUT%\kg_protocol.o
%CC% %CFLAGS% -Iinclude -c src\common\kg_config.c   -o %OUT%\kg_config.o

echo [2/4] 编译孩子端 kg-agent.exe...
%CC% %CFLAGS% -Iinclude -Isrc\agent ^
  src\agent\main.c src\agent\net.c src\agent\control.c src\agent\lockwin.c ^
  src\agent\elevate.c src\agent\service.c src\injector\injector.c ^
  %OUT%\kg_common.o %OUT%\kg_protocol.o %OUT%\kg_config.o ^
  -o %OUT%\kg-agent.exe %LDFLAGS% -mwindows

echo [3/4] 编译 hookdll.dll...
%CC% %CFLAGS% -shared -Isrc\injector ^
  src\injector\hookdll.c ^
  -o %OUT%\hookdll.dll -luser32

echo [4/4] 编译家长端 kg-parent.exe...
%CC% %CFLAGS% -Iinclude -Isrc\parent ^
  src\parent\main.c src\parent\net.c ^
  %OUT%\kg_common.o %OUT%\kg_protocol.o %OUT%\kg_config.o ^
  -o %OUT%\kg-parent.exe %LDFLAGS% -mwindows

echo.
echo 完成，产物在 %OUT%
dir /b %OUT%
endlocal
