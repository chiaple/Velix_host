# Velix 公网中转

现场 Velix 和查看端都主动连接中转。现场电脑无需开放入站端口，也无需勾选局域网访问。中转只开放网页版、健康检查和 WebSocket 配对，不转发现场的 HTTP、MCP 或任意 TCP 端口。每台设备最多同时接入 8 个查看端，含配对中的连接。

## 一键部署

使用带有 `dist/` 的 `velix-relay.tar.gz`。准备 Linux 服务器、Docker 和支持 `up --wait` 的 Compose v2。将独立域名解析到服务器，确保 TCP 80、443 可用。解压到独立目录，将示例域名换为自己的域名。

```sh
mkdir -p velix-relay
tar -xzf velix-relay.tar.gz -C velix-relay
cd velix-relay
./deploy.sh relay.example.com
```

首次启动会在当前目录创建权限为 600 的 `.env`，保存域名和随机注册密钥。不要公开或提交这个文件。Caddy 负责 HTTPS 和 WSS，后端端口只在 Compose 内部使用。用 `curl -fsS https://relay.example.com/health` 检查，正常返回 `ok`。证书签发可能需要等待，可通过 `docker compose logs --tail=100` 查看。

升级时在同一目录解压新包，保留 `.env` 和证书卷，执行 `./deploy.sh`。停止服务用 `docker compose down`。单实例在内存里维护配对，重启后客户端会重连。无人查看时现场端只维持注册和心跳。

## 连接

1. 现场端打开「设置 → 远程控制 → 公网访问」，启用公网中转，选择「自建中转」。服务地址填 `https://relay.example.com`，注册密钥填服务器 `.env` 中的 `VELIX_HOST_KEY`，应用设置并查看服务状态。
2. 浏览器打开中转网站，或在另一台 Velix 选择「远程 Velix」。只需填写「远端地址」和「访问密钥」。网页默认使用当前站点，桌面端可直接填写中转域名。两端自动识别服务类型，并在本机用访问密钥计算设备 ID。
3. 也可以扫码、直接打开分享链接，或将完整链接粘贴到远端地址栏。链接中的设备 ID 会与密钥核对。浏览器切换站点时，先核对目标地址，点击「打开远端」后再输入密钥。
4. 直连和公网共用一个自动生成的访问密钥。在现场端「设置 → 远程控制 → 访问安全」点击「复制密钥」，通过单独的可信渠道发送。链接和二维码都不包含密钥，查看者无需服务器注册密钥。
5. 公网默认只读。确需远程控制时，在现场端同时开启写入权限和公网控制权限并应用。所有持有同一访问密钥的人共享权限。重置访问密钥并应用会更换设备 ID、撤销旧链接并断开局域网和中转会话。MCP 客户端也需重新复制配置。更改中转地址时建议一并重置密钥。

升级前如果设置过局域网令牌，首次启动会生成新的统一密钥，请重新复制密钥、分享链接和 MCP 配置。此前只配置过公网密钥的用户可继续使用原密钥。自建服务器注册密钥不受影响。

局域网直连和 MCP 使用从访问密钥派生的凭据，浏览器可以缓存该直连凭据。局域网 HTTP 及 WebSocket 仍是明文传输，请只在可信网络中使用。共用密钥的持有人在可访问局域网时可以使用局域网权限，公网只读设置仅限制中转会话。

现场端通过本机 QSettings 保存注册密钥和访问密钥，请保护本机用户配置。浏览器不将访问密钥存入 localStorage。公网数据通道采用双方随机挑战、分方向派生密钥和 Monocypher 4.0.2 的有序认证加密。服务器仍能看到设备 ID、连接地址、时序与流量。网页版由中转服务器提供脚本和 WASM，因此只在可信站点输入密钥。公网模式没有 HTTP 轮询回退，重连时按绝对帧号补发现场缓存中的数据，不自动重放控制指令。

## 官方入口

默认留空。发行方可在 CMake 配置阶段设置 `-DVELIX_OFFICIAL_RELAY_URL=https://relay.example.com`，或在桌面端启动前设置同名环境变量。网页版根据访问地址识别服务，无需配置官方域名。使用上述受限部署时，现场端还需通过运行环境提供 `VELIX_OFFICIAL_RELAY_HOST_KEY`，不要将注册密钥编入发行包。官方与自建使用相同协议。此版本面向自建或受控试用，尚未实现官方账号、按用户发放注册凭据或多实例调度。

## 从源码生成部署包

在项目根目录完成 Qt WebAssembly 构建，确保桌面和 WASM 都包含 Qt WebSockets。执行以下命令生成 `relay/velix-relay.tar.gz`，服务器无需安装 Qt 或 Emscripten。

```sh
cmake --build build-wasm --target appVelixHost
./relay/package.sh build-wasm
```

本地用 Node.js 22 或更新版本测试。默认只监听回环地址，只有本机测试允许 HTTP。若需中文字体可设置 `VELIX_FONT` 为本地字体文件路径。Docker 镜像已安装文泉驿微米黑中文字体。

```sh
cd relay
npm ci --ignore-scripts
npm test
PORT=8080 VELIX_HOST_KEY=localTest npm start
```

在另一个终端从项目根目录执行 `VELIX_TEST_RELAY=http://127.0.0.1:8080 VELIX_HOST_KEY=localTest ./cmake-build-debug/tst_mcp`，可验证桌面端只读权限和中断补帧。
