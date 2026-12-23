@echo off
setlocal enabledelayedexpansion
rem ============================================================
rem  家庭管控套件 —— MSVC 编译脚本（GitHub Actions 用）
rem  产物为单文件 exe，/MT 静态链接，目标机无需任何运行库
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
if not exist "%OUT%" mkdir "%OUT%"

rem /utf-8  —— 源码是 UTF-8，必须显式指定，否则中文字面量会乱码
rem /wd4996 —— 抑制 getenv/strcpy 之类的弃用警告
set CFLAGS=/nologo /O2 /W3 /MT /GS /utf-8 /D_WIN32_WINNT=0x0601 /DWINVER=0x0601 /DUNICODE /D_UNICODE /wd4996
set LIBS=user32.lib gdi32.lib gdiplus.lib comctl32.lib ws2_32.lib shell32.lib advapi32.lib ole32.lib

echo [1/4] 编译公共库...
cl %CFLAGS% /Iinclude /c src\common\kg_common.c   /Fo"%OUT%\kg_common.obj"   || exit /b 1
cl %CFLAGS% /Iinclude /c src\common\kg_protocol.c /Fo"%OUT%\kg_protocol.obj" || exit /b 1
cl %CFLAGS% /Iinclude /c src\common\kg_config.c   /Fo"%OUT%\kg_config.obj"   || exit /b 1

echo [2/4] 编译孩子端 kg-agent.exe...
cl %CFLAGS% /Iinclude /Isrc\agent /Fe"%OUT%\kg-agent.exe" /Fo"%OUT%\agent_" ^
   src\agent\main.c src\agent\net.c src\agent\control.c src\agent\lockwin.c ^
   src\agent\elevate.c src\agent\service.c src\injector\injector.c ^
   "%OUT%\kg_common.obj" "%OUT%\kg_protocol.obj" "%OUT%\kg_config.obj" ^
   /link %LIBS% || exit /b 1

echo [3/4] 编译 hookdll.dll...
cl %CFLAGS% /LD /Iinclude /Fe"%OUT%\hookdll.dll" src\injector\hookdll.c /link %LIBS% || exit /b 1

echo [4/4] 编译家长端 kg-parent.exe...
cl %CFLAGS% /Iinclude /Isrc\parent /Fe"%OUT%\kg-parent.exe" /Fo"%OUT%\parent_" ^
   src\parent\main.c src\parent\net.c ^
   "%OUT%\kg_common.obj" "%OUT%\kg_protocol.obj" "%OUT%\kg_config.obj" ^
   /link %LIBS% /SUBSYSTEM:WINDOWS || exit /b 1

echo.
echo 编译完成，产物：
dir /b "%OUT%"
endlocal
