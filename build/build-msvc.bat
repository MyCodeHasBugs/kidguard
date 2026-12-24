@echo off
setlocal enabledelayedexpansion
rem ============================================================
rem  家庭管控套件 —— MSVC 编译脚本（GitHub Actions 用）
rem  产物为单文件 exe，/MT 静态链接，目标机无需任何运行库
rem
rem  分两步：先 /c 逐个编译成 .obj，再统一链接。
rem  （MSVC 的 /Fo 前缀形式不支持一次传多个源文件）
rem ============================================================

rem ---- 定位 Visual Studio ----
set "VSPATH="
for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if "%VSPATH%"=="" (
  for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath`) do set "VSPATH=%%i"
)
if "%VSPATH%"=="" (
  echo [FATAL] 找不到 Visual Studio
  exit /b 1
)
echo VS: %VSPATH%
call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1

set OUT=build\out
set OBJ=%OUT%\obj
if not exist "%OUT%" mkdir "%OUT%"
if not exist "%OBJ%" mkdir "%OBJ%"

rem /utf-8  —— 源码是 UTF-8，必须显式指定，否则中文字面量会乱码
rem /wd4996 —— 抑制 getenv/strcpy 之类的弃用警告
set CFLAGS=/nologo /O2 /W3 /MT /GS /utf-8 /D_WIN32_WINNT=0x0601 /DWINVER=0x0601 /DUNICODE /D_UNICODE /wd4996
set LIBS=user32.lib gdi32.lib gdiplus.lib comctl32.lib ws2_32.lib shell32.lib advapi32.lib ole32.lib

echo [1/4] 编译公共库...
cl %CFLAGS% /Iinclude /c src\common\kg_common.c   /Fo"%OBJ%\kg_common.obj"   || exit /b 1
cl %CFLAGS% /Iinclude /c src\common\kg_protocol.c /Fo"%OBJ%\kg_protocol.obj" || exit /b 1
cl %CFLAGS% /Iinclude /c src\common\kg_config.c   /Fo"%OBJ%\kg_config.obj"   || exit /b 1

echo [2/4] 编译孩子端 kg-agent.exe...
cl %CFLAGS% /Iinclude /Isrc\agent /c src\agent\main.c            /Fo"%OBJ%\agent_main.obj"      || exit /b 1
cl %CFLAGS% /Iinclude /Isrc\agent /c src\agent\net.c             /Fo"%OBJ%\agent_net.obj"       || exit /b 1
cl %CFLAGS% /Iinclude /Isrc\agent /c src\agent\control.c         /Fo"%OBJ%\agent_control.obj"   || exit /b 1
cl %CFLAGS% /Iinclude /Isrc\agent /c src\agent\lockwin.c         /Fo"%OBJ%\agent_lockwin.obj"   || exit /b 1
cl %CFLAGS% /Iinclude /Isrc\agent /c src\agent\elevate.c         /Fo"%OBJ%\agent_elevate.obj"   || exit /b 1
cl %CFLAGS% /Iinclude /Isrc\agent /c src\agent\watchdog.c        /Fo"%OBJ%\agent_watchdog.obj"  || exit /b 1
cl %CFLAGS% /Iinclude /Isrc\agent /c src\agent\session.c         /Fo"%OBJ%\agent_session.obj"   || exit /b 1
cl %CFLAGS% /Iinclude /Isrc\agent /Isrc\injector /c src\injector\injector.c   /Fo"%OBJ%\agent_injector.obj"  || exit /b 1
cl %CFLAGS% /Fe"%OUT%\kg-agent.exe" "%OBJ%\agent_*.obj" "%OBJ%\kg_common.obj" "%OBJ%\kg_protocol.obj" "%OBJ%\kg_config.obj" /link %LIBS% || exit /b 1

echo [3/4] 编译 hookdll.dll...
cl %CFLAGS% /LD /Iinclude /c src\injector\hookdll.c /Fo"%OBJ%\hookdll.obj" || exit /b 1
cl %CFLAGS% /LD /Fe"%OUT%\hookdll.dll" "%OBJ%\hookdll.obj" /link %LIBS% || exit /b 1

echo [4/4] 编译家长端 kg-parent.exe...
cl %CFLAGS% /EHsc /Iinclude /Isrc\parent /c src\parent\main.cpp /Fo"%OBJ%\parent_main.obj" || exit /b 1
cl %CFLAGS% /Iinclude /Isrc\parent /c src\parent\net.c  /Fo"%OBJ%\parent_net.obj"  || exit /b 1
cl %CFLAGS% /Fe"%OUT%\kg-parent.exe" "%OBJ%\parent_*.obj" "%OBJ%\kg_common.obj" "%OBJ%\kg_protocol.obj" "%OBJ%\kg_config.obj" /link %LIBS% /SUBSYSTEM:WINDOWS || exit /b 1

echo [附加] 编译中转服务器 kg-server.exe...
cl %CFLAGS% /c src\server\server.c /Fo"%OBJ%\server.obj" || exit /b 1
cl %CFLAGS% /Fe"%OUT%\kg-server.exe" "%OBJ%\server.obj" /link ws2_32.lib || exit /b 1

echo [附加] 编译孩子端静默安装薄壳 kg-install.exe...
cl %CFLAGS% /c src\installer\kg-install.c /Fo"%OBJ%\install.obj" || exit /b 1
cl %CFLAGS% /Fe"%OUT%\kg-install.exe" "%OBJ%\install.obj" /link shell32.lib advapi32.lib || exit /b 1

echo.
echo 编译完成，产物：
dir /b "%OUT%"
endlocal
