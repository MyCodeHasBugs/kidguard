@echo off
setlocal
chcp 65001 >nul

rem ============================================================
rem  家长预置脚本（只需在家长账号下以管理员身份运行一次）
rem  作用：建立 SYSTEM 权限的按需安装任务 + 放开配置目录 ACL
rem  之后孩子双击 kg-install.exe 即可静默安装，全程无 UAC 弹窗
rem ============================================================

set "DIR=%ProgramData%\KidGuard"
if not exist "%DIR%" mkdir "%DIR%"

copy /y "%~dp0kg-agent.exe" "%DIR%\kg-agent.exe" >nul
if exist "%~dp0hookdll.dll" copy /y "%~dp0hookdll.dll" "%DIR%\hookdll.dll" >nul

rem 允许普通权限进程（孩子双击的薄壳、UI 子进程）写配置与清单
icacls "%DIR%" /grant Users:(OI)(CI)M /T >nul

rem 按需触发的安装任务：SC ONCE 时间设在过去，不会自动跑，只能由 /Run 触发
schtasks /Create /TN "KidGuard-Installer" /TR "\"%DIR%\kg-agent.exe\" --install-from-file" /SC ONCE /ST 00:00 /RU SYSTEM /RL HIGHEST /F

echo.
echo [OK] 家长预置完成。
echo 之后把 kg-install.exe + kg-agent.exe + hookdll.dll 放一起交给孩子，
echo 双击 kg-install.exe 即静默安装，无 UAC 弹窗。
echo 安装日志：%DIR%\install.log
pause
