# 协议与设计说明

## 一、整体架构

```
   家长端 (kg-parent.exe)              中转服务器 (kg-server)            孩子端 (kg-agent.exe)
 ┌───────────────────────┐          ┌────────────────────┐         ┌──────────────────────┐
 │ 设备列表 / 锁定 / 解锁 │──cmd=20──▶│ 按 target 匹配设备   │──cmd=16──▶│ SYSTEM 服务           │
 │ 黑名单 / 时段 / 标题   │          │ 解包 op → cmd       │          │ 锁屏 / taskkill       │
 │ 本地监听 54501         │          │ 维护设备在线表      │◀─hello───│ 静默卸载              │
 └───────────────────────┘          └────────────────────┘         └──────────────────────┘
```

家长端与孩子端**不直接互连**，全部经服务器路由。这样家长在外网也能控制家里的小孩，
孩子端不需要知道家长在哪。

服务器同时维护两类连接：
- `role=parent` —— 家长端，可接收设备列表与孩子端消息
- `role=child` —— 孩子端，按 `dev` 唯一标识

## 二、帧格式

```
+--------+--------+--------+--------+---------------------------+
|  len (4 bytes, big-endian )  |  UTF-8 JSON payload         |
+--------+--------+--------+--------+---------------------------+
```

- 长度只算 payload，不含 4 字节头
- 上限 1 MiB，超限直接断开（防内存炸弹）
- 每条 TCP 连接内是连续的帧流，接收端自己做拆包

## 三、消息

### 3.1 握手

孩子端：
```json
{"cmd":1,"role":"child","dev":"PC-1A2B3C4D","name":"DESKTOP-XYZ","ver":"1.0.0"}
```

家长端：
```json
{"cmd":1,"role":"parent","ver":"1.0.0"}
```

服务器收到后：
- 家长端 → 回 `{"cmd":33,"type":"list","devices":[...]}`
- 孩子端 → 广播 `{"cmd":33,"type":"hello","dev":"...","name":"..."}` 给所有家长端

### 3.2 家长端 → 服务器 → 孩子端

家长端直接发送目标命令，并在消息里附加 `"target"` 字段：

```json
{"cmd":16,"t":1735000000,"target":"PC-1A2B3C4D"}
```

- `target` = 目标设备 ID，`*` 表示广播
- **服务器原样转发 payload，不做任何字段修改或解包**
  —— 避免手写 JSON 字段切分在遇到嵌套对象（如 `rules`）时切错
- 设备列表请求：家长端发 `{"cmd":33,"type":"list"}`，服务器回 `{"cmd":33,"type":"list","devices":[...]}`

### 3.3 孩子端 → 服务器 → 家长端

```json
{"cmd":4,"dev":"PC-1A2B3C4D","name":"DESKTOP-XYZ","locked":false,"admin":true,"kills":3}
```

服务器原样转发给所有家长端。

## 四、命令码表

| 码 | 名称 | 方向 | 载荷 |
|---|---|---|---|
| 1 | HELLO | 双向 | role, dev, name, ver |
| 2 | HELLO_ACK | server→client | dev |
| 3 | HEARTBEAT | 双向 | — |
| 4 | REPORT | child→parent | dev, name, locked, admin, kills |
| 16 | LOCK | parent→child | — |
| 17 | UNLOCK | parent→child | — |
| 18 | SET_TITLE | parent→child | title |
| 19 | SET_KILL | parent→child | kills[] |
| 20 | SET_RULES | parent→child | rules{} |
| 21 | UNINSTALL | parent→child | — |
| 22 | RESTART | parent→child | — |
| 24 | LIST_PROC | child→parent | — |
| 32 | CHILD | parent→server | op, target, ... |
| 33 | CHILD_ACK | server→parent | type, devices[] |
| 255 | ERROR | — | msg |

## 五、规则集（rules.json）

落盘：`%ProgramData%\KidGuard\rules.json`

```json
{
  "lock_enabled": true,
  "lock_title": "你的电脑已被锁定",
  "lock_note": "家长已锁定此设备。如需使用，请联系家长。",
  "minimize_others": true,
  "inject_enabled": false,
  "kill_enabled": true,
  "schedule_enabled": false,
  "lock_start_min": 1200,
  "lock_end_min": 1320,
  "heartbeat_sec": 15,
  "kills": [
    {"exe": "steam.exe", "display": "Steam"},
    {"exe": "discord.exe", "display": "Discord"}
  ]
}
```

时段用「一天中的第几分钟」表示，`lock_start_min=1200` 即 20:00。
`lock_start_min > lock_end_min` 表示跨午夜（如 22:00→06:00）。

## 六、锁定机制的实现细节

### 6.1 窗口

- 类名 `KidGuardLockWindow`，样式 `WS_POPUP`
- 扩展样式 `WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE`
  - `TOPMOST` → 永远在最上层
  - `TOOLWINDOW` → 不出现在任务栏和 Alt+Tab
  - `NOACTIVATE` → 不抢走当前输入焦点（避免打断系统输入）
- 覆盖整个虚拟屏幕（`SM_CXVIRTUALSCREEN`），多显示器无缝覆盖
- 每秒重绘一次刷新时钟

### 6.2 其他窗口最小化

用 `SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_SHOW, ..., WINEVENT_OUTOFCONTEXT)`
监听新窗口对象的创建与显示事件。事件一到就取 `GA_ROOT` 顶层窗口并 `ShowWindow(SW_MINIMIZE)`。

比定时轮询 `EnumWindows` 的优势：
- 窗口弹出的瞬间就被最小化，孩子来不及点
- 不占 CPU

排除对象：Progman、WorkerW、Shell_TrayWnd、Shell_SecondaryTrayWnd、Windows.UI.Core.CoreWindow（任务视图/开始菜单）。

### 6.3 键盘封堵

低级键盘钩子（`WH_KEYBOARD_LL`）拦截：Win 键、Alt+Tab、Ctrl+Esc、Alt+F4。

### 6.4 锁定状态广播

创建命名事件 `Global\KidGuardLockActive`（手动复位事件，锁定期间保持有信号）。
被注入的 `hookdll.dll` 检查该事件是否存在，决定是否拦截 `ShowWindow` / `SetForegroundWindow`。

## 七、DLL 注入

标准三步：
1. `OpenProcess` 拿到目标进程句柄
2. `VirtualAllocEx` + `WriteProcessMemory` 把 DLL 路径写进目标进程
3. `CreateRemoteThread` 调用 `kernel32!LoadLibraryA`

被注入的 DLL 在 `DllMain` 里起线程装钩子：
- `ShowWindowW`：锁定期间，`SW_RESTORE`/`SW_SHOW`/`SW_MAXIMIZE` 一律改写成 `SW_MINIMIZE`
- `SetForegroundWindow`：锁定期间直接返回 FALSE

**默认关闭**。原因是：
- 注入会触发大量 AV/EAC 误报（游戏尤其敏感）
- 纯窗口 API 路径已经能覆盖绝大部分场景

## 八、提权与持久化

| 方式 | 说明 |
|---|---|
| **计划任务（主）** | `KidGuardAgent`：ONLOGON，SYSTEM 权限（`/RU SYSTEM /RL HIGHEST`） |
| **计划任务（兜底）** | `KidGuardAgent-Tick`：每 10 分钟触发一次，防进程全部消失后无人拉起 |
| **双进程看门狗** | `launcher` 看护 `worker`，`worker` 反向看护 `launcher`，对称互保 |

目录 ACL：安装时执行 `icacls "<dir>" /grant Users:(OI)(CI)M /T`，确保配置目录对 Users 可写。

**不使用 UAC 绕过漏洞**。理由：
- 那类方法会被 Defender 直接判定为恶意并隔离
- 微软从 Windows 10 1903 起陆续封杀，无法覆盖 Win10~11 全部版本
- 一次提权 + SYSTEM 计划任务 + 进程互保的最终效果相同，且跨版本稳定

## 九、文件布局

| 路径 | 内容 |
|---|---|
| `%ProgramData%\KidGuard\kg-agent.exe` | 孩子端主程序（服务宿主） |
| `%ProgramData%\KidGuard\rules.json` | 规则集 |
| `%ProgramData%\KidGuard\agent.log` | 孩子端日志 |
| `%ProgramData%\KidGuard\parent.log` | 家长端日志 |
| `%ProgramData%\KidGuard\hookdll.dll` | 注入用 DLL（可选） |

## 十、未实现 / 后续

- **BYOVD 拦截安全桌面**：计划用服务 + 计划任务替代。签名易受攻击驱动的方案会被 EDR 全家桶直接封杀。
- 屏幕使用时间统计
- 家长端远程截屏预览
- 规则模板（按年龄预置黑名单）
