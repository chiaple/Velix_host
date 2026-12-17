# Velix 完整网页版方案（方案 A：原生核心引擎 + 完整 Web 工作台）

## 目标

在不牺牲任何硬件与协议能力的前提下，让手机、平板和任意电脑通过浏览器直接获得与桌面端一致的 Velix 调试与控制体验，并支持多终端同时观察和操作同一台现场设备。

## 核心架构

复用已经与界面完全解耦的 `velixcore` 静态库（包含串口、Modbus、CAN、J-Link RTT、SSH、协议解码、通道缓冲、function 计算、文件传输、自动化引擎及 MCP/HTTP 网关）：

- **后端引擎**：
  - 桌面端模式：由运行中的 `Velix` 主进程内置 `Ai::McpBridgeServer` 提供服务（已实现）。
  - 无人值守模式（后续演进）：基于 `velixcore` 编译无界面守护进程 `velix-server`（可部署在现场工控机、树莓派或迷你主机上 24 小时运行）。
- **通信与安全**：
  - 仅本机（`127.0.0.1`）或局域网（`0.0.0.0`），局域网与外网（配合 Tailscale / FRP / Cloudflare Tunnel）强制 Bearer 令牌鉴权。
  - 只读 / 可写入两档权限，统一经由 `Ai::executeTool()` 与 `Ai::toolRequiresApproval()` 校验。
- **前端界面（`assets/web/remote.html` 及后续模块化资源）**：
  - 完整还原桌面端布局与深色圆角卡片风格，同时适配手机窄屏。

## 已完成基础（阶段一～三）

- [x] `McpBridgeServer` 局域网绑定与强制令牌鉴权、`GET /api/snapshot`、`POST /api/tool`、`POST /mcp`
- [x] 初始响应式 Web 控制台（通道卡片、终端与发送、快捷指令、自动化方案/流程/变量）
- [x] 两台电脑 Velix 互联（`RemoteVelixSource` + `RemoteVelixPanel`）
- [x] 跨外网中转结构化 RPC（`ServerBridge` 支持 `velixRpc` JSON 工具调用与结果回传）

## 后续实施路线

### 1. 桌面同款工作台渲染（近期优先）
- `/api/snapshot` 附带当前工作台页面与控件布局（复用 `readWorkspaceLayout()`）以及近期波形采样窗口。
- Web 端顶部工具栏还原 `VELIX` 连接按钮、当前连接信息与协议状态。
- Web 端左侧主区按 240 列网格直接还原桌面端的页面标签与控件：
  - **示波器（`waveform`）**：Canvas 实时多通道曲线、图例、自动纵轴、暂停与缩放。
  - **显示类控件**：数值（`value`）、圆弧仪表（`gauge`）、状态指示灯（`indicator`）、柱状图（`bars`）。
  - **交互类控件**：按钮（`button`）、开关（`switch`）、滑条（`slider`）、旋钮（`knob`）、模式选择（`select`）、数值输入（`number`），操作直接走 `manage_workspace_tile(operate)` 与桌面端保持一致。
  - **终端与串口助手（`console` / `serial`）**：直接嵌在工作台对应格子里显示日志并发送。
- 右侧可折叠侧边栏 + 最右侧活动栏图标（通道 / 指令 / 自动化），手机端自动切换为底部或顶部标签页。

### 2. 高频实时流升级（WebSocket / SSE）
- 将当前的定时轮询升级为 WebSocket 或 SSE 增量推送（二进制通道采样帧 + 增量终端行 + 状态变更事件），降低延迟和带宽占用，支持更高帧率的网页示波器。

### 3. 网页端编辑与配置管理
- 支持在网页端直接拖拽/缩放工作台控件，并与桌面端 Velix 双向实时同步（经由 `manage_workspace_tile(move)` / `arrange_workspace`）；支持新建/切换页面模板。
- 支持在线查看和编辑连接参数（串口 / Modbus 寄存器表）、快捷指令与自动化流程。

### 4. 无界面后台服务版（`velix-server`）
- 新增不依赖 `Qt6::Widgets` 的命令行目标 `velix-server`，复用 `velixcore`、布局文件与自动化方案，适合部署在 Linux 工控机、树莓派或 Windows 服务中长期运行。
