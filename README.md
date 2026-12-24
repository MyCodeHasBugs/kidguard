# 家庭管控（KidGuard）

家长远程管控孩子电脑的 Windows 桌面套件。三端 + 一个中转服务器，全部用 C 编写。

```
      家长端 GUI                中转服务器                孩子端 Agent
   kg-parent.exe        23.147.68.176:54501        kg-agent.exe
   ┌────────────┐        ┌────────────┐        ┌────────────┐
   │ 设备列表    │◀──────▶│  消息路由   │◀──────▶│ SYSTEM 常驻  │
   │ 锁定/解锁   │        │  按 dev 转发│        │ 锁定/黑名单  │
   │ 黑名单/时段 │        └────────────┘        └────────────┘
   └────────────┘             ▲
        本地监听 54501 ─────────┘（局域网直连兜底）
```

## 组件

| 目录 | 产物 | 说明 |
|---|---|---|
| `src/agent/` | `kg-agent.exe` | 装在孩子端。SYSTEM 权限常驻，锁屏、杀黑名单程序 |
| `src/parent/` | `kg-parent.exe` | 家长端 GUI。设备管理、规则下发、标题自定义（UI 用 C++ 仅因 GDI+ 无 C 接口，其余全 C） |
| `src/injector/` | `hookdll.dll` | 可选增强：注入子进程，拦截窗口被拉回 |
| `src/agent/watchdog.c` | — | 双进程互保：launcher / worker 任一崩溃，另一方自动拉起 |
| `src/agent/session.c` | — | Session 0 桥接：SYSTEM 后台在孩子会话拉起 UI 子进程，匿名管道下发命令 |
| `src/installer/` | `kg-install.exe` | 孩子端静默安装薄壳（普通权限，双击即装，无 UAC） |
| `prep-installer.bat` | — | 家长预置脚本（管理员运行一次，建立 SYSTEM 安装任务） |
| `src/server/` | `kg-server` | 中转服务器（Linux/Windows 均可编译） |
| `src/common/` | — | JSON、协议帧、配置、工具函数 |

## 功能

**锁定窗口**
- 全屏置顶，盖住整个虚拟屏幕（多显示器支持）
- 标题默认「你的电脑已被锁定」，家长端随时改
- 附带一句说明文字，同样可改
- 不进任务栏、不参与 Alt+Tab
- 用 `SetWinEventHook(EVENT_OBJECT_CREATE)` 监听新窗口，一出现就最小化 —— 比轮询快，不漏

**程序黑名单**
- 列出进程名（如 `steam.exe`），一旦启动立即 `TerminateProcess`
- 用 `CreateToolhelp32Snapshot` 扫描，比 WMI 快两个数量级
- 家长端在线增删，规则实时下发

**DLL 注入（可选，默认关闭）**
- `CreateRemoteThread` + `LoadLibraryA` 把 `hookdll.dll` 注入目标进程
- hook `ShowWindow` / `SetForegroundWindow`：锁定期间窗口无法被恢复、无法抢前台
- 定位状态通过命名事件 `Global\KidGuardLockActive` 广播
- **默认走无注入路径**（`EnumWindows` + 窗口 API），注入只在需要防"拉回来"时开

**静默卸载**
- 家长端一键下发 → 孩子端删计划任务、停进程、清文件，全程无界面

**提权与持久化**
- 安装时弹**一次** UAC → 创建 SYSTEM 权限计划任务（ONLOGON 主任务 + 每 10 分钟兜底任务）→ 开机自启
- **双进程互保**：计划任务拉起 `launcher`，`launcher` 拉起 `worker`；`launcher` 盯 `worker` 死了就重启，
  `worker` 发现 `launcher` 没了就反向拉起新的 `launcher`。单实例互斥体保证不会起重复进程。
  所以任何一方崩溃都能在几秒内自动恢复。
- **不使用任何 UAC 绕过漏洞利用**：那类方法会被 Defender 直接隔离，微软从 Win10 1903 起陆续封杀，
  且做不到「覆盖 Win10~11 全部版本」。一次提权 + SYSTEM 计划任务的效果一样，且跨版本稳定。
- 安装时自动给 `%ProgramData%\KidGuard` 授予 Users 组修改权限（`icacls`），避免普通权限进程写规则文件失败。

**规则维护原则**
- 规则在启动时从 `rules.json` 读一次，之后**只由服务器下发的指令更新内存**，不再定期从文件覆盖内存
  —— 否则会因文件不可写把刚下发的黑名单重置掉。
- 改标题等配置会尽量落盘持久化，失败只在日志里提示，不影响本次内存生效。

## 通信协议

帧格式：`[4 字节大端长度][UTF-8 JSON]`

```json
{"cmd":16,"dev":"PC-1A2B3C4D","name":"DESKTOP-XYZ","t":1735000000}
```

| 命令 | 方向 | 含义 |
|---|---|---|
| `0x0001 HELLO` | 双向 | 注册握手，带 `role`(parent/child) |
| `0x0003 HEARTBEAT` | 双向 | 心跳 |
| `0x0004 REPORT` | child→server→parent | 状态上报 |
| `0x0010 LOCK` | parent→child | 锁定 |
| `0x0011 UNLOCK` | parent→child | 解锁 |
| `0x0012 SET_TITLE` | parent→child | 改锁定标题 |
| `0x0013 SET_KILL` | parent→child | 改黑名单 |
| `0x0015 SET_RULES` | parent→child | 下发完整规则集 |
| `0x0016 UNINSTALL` | parent→child | 静默卸载 |
| `0x0020 CHILD` | parent→server | 包装路由：`op`=原始命令，`target`=设备 ID |

配置落盘：`%ProgramData%\KidGuard\rules.json`

## 构建

### GitHub Actions（推荐）

推 tag 即出包：

```bash
git tag v1.0.0 && git push --tags
```

产物在 Release 里，含 SHA256 校验文件。

### 本地（MinGW-w64 / MSYS2 UCRT64）

```bash
./build/build.sh          # MSYS2
build\build.bat           # Windows 命令行（需 gcc 在 PATH）
```

产物在 `build/out/`。MinGW 静态链接，**目标机无需装任何运行库**。

## 使用

**1. 部署服务器**

```bash
gcc -O2 -o kg-server src/server/server.c        # Linux
kg-server 54501
```

或直接用现成二进制。防火墙放行 54501。

**2. 装孩子端**（孩子电脑上，以管理员身份）

```cmd
kg-agent.exe --install
```

弹一次 UAC → 建 SYSTEM 计划任务 → 自动连 `23.147.68.176:54501`。

**3. 装家长端**

```cmd
kg-parent.exe
```

自动连服务器，并监听本地 54501 供局域网内直连。

**4. 静默卸载孩子端**

家长端设备卡片上点「卸载」，或命令行：

```cmd
kg-agent.exe --uninstall
```

## 测试

`tests/` 下有两个端到端脚本（用真实编译出的二进制）：

```bash
python tests/agent_mock_test.py   # 内置模拟服务器，只测 agent 功能（7 项）
python tests/e2e_test.py          # 真实 kg-server.exe + agent + 家长端协议，全链路（8 项）
python tests/session_test.py      # Session 0 双层架构：管道下发 / UI 看护重建 / 状态重放（6 项）
python tests/gui_smoke_test.py    # 启动家长端 GUI 并用 PrintWindow 截多页截图，验证界面
python tests/uninstall_test.py    # 静默卸载：验证进程退出、自身 exe 自删、目录清理
```

覆盖：握手注册、黑名单 taskkill 与清除、锁定窗口出现与默认标题、家长端改标题实时生效、解锁、
target 定向路由、GUI 三页截图、静默卸载自删除。

实测说明：
- 以上测试均用 CI 编译出的真实二进制在 Windows 上跑通
- `uninstall_test.py` 会验证进程退出与自删文件；测试环境若禁用 `schtasks.exe`，
  计划任务删除那一步会跳过（真机正常），删 exe / 清目录由后台脚本完成不受影响

## 调试

```cmd
kg-agent.exe --console              前台运行，日志写 %ProgramData%\KidGuard\agent.log
kg-agent.exe --inject notepad.exe   手动触发注入
kg-agent.exe --service              模拟计划任务启动
```

## 后续计划

- [ ] **BYOVD 拦截安全桌面** —— 计划用服务 + 计划任务替代。
      签名易受攻击驱动的方案会被 EDR 全家桶直接封杀，风险收益比不合适。
- [ ] 屏幕使用时间统计与报表
- [ ] 应用使用记录
- [ ] 家长端远程截屏预览

## 安全声明

本项目用于**家长管控自家孩子的设备**，属于正当的家庭管理用途。
请只在自己拥有或已获授权的设备上使用。作者不对任何超授权使用承担责任。
