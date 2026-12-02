# Velix 上位机协作约定

## 回答语言

跟用户的所有对话一律用中文回答，包括中途的进度说明。代码标识符、协议格式这类本来是英文的照常。
汇报 CI 结果、看完日志总结原因这种时候特别容易顺手写成英文(出现过好几次)，发出去之前检查一遍。

## 方向(已定，别改)

做**通用**、可配置的上位机(像 EricTool / Synex)，不做 Velix 专用。不要在代码里写死某个设备的命令或通道。
Velix 相关的东西以后做成配置文件，不进代码。详见 Issue #2。

## 代码结构规则

- `src/comm/`、`src/data/`、`src/analysis/`、`src/automation/` 编进静态库 `velixcore`，**不能 include 任何 Widgets 相关的头文件**，单元测试要能不开界面跑
- 新数据源 = `DataSource` 子类 + `src/ui/connection/` 里的 `ConnectionPanel` 子类(在 `MainWindow` 构造函数的 `m_panels` 登记)；新协议 = `ProtocolParser` 子类；新控件 = `Tile` 子类，不要在别处加特判
- 新控件要在 `workspace.cpp` 的 `kTileKinds` 和 `createTile` 登记；控件的设置都要实现 `saveSettings` / `loadSettings`，
  不然重启就丢了。布局 JSON 带 `version`，改格式时要能读旧文件(用户的布局不能因为升级就没了)
- `ChannelStore` 只放通道数据，"哪个图显示哪些通道"这类显示状态归控件自己；
  所有示波器的横轴(显示点数、暂停)共用 `TimeWindow`
- 各部分之间只用信号与槽连接，连线集中在 `MainWindow::connectDataFlow()`
- 外观写在 `src/style/theme.qss`，颜色写成 `@名字`，名字和夜间 / 白天的默认值登记在 `src/style/colors.json`。
  C++ 里只设 `objectName` / `role` 属性，不写颜色；波形绘制这类 QPainter 代码用 `Theme::color("名字")` 取色，也不写死颜色
- 新增 `.cpp` / `.h` 要加进 `CMakeLists.txt`(README 的目录结构发版时再补)

## 云端容器里编译

- Qt 6.12.0(跟用户电脑上同一版)装在 `/opt/velix-qt`。**会话开始时没有这个目录，先跑 `bash tools/cloud-setup.sh`**
  (从 conda-forge 装，约 20 秒；Qt 官方下载站被网络策略挡了)
- 编译和测试用 `tools/build.sh`，只输出警告、错误和测试结果，别自己敲 cmake 看整屏日志：
  `tools/build.sh`(只编译)、`tools/build.sh test`(全部测试)、`tools/build.sh test protocol`(只跑名字匹配的)。
  完整日志在 `build/` 里的 `cmake.log`、`build.log`、`ctest.log`，出错时再去翻
- 看界面用 `xvfb-run` + xcb 平台启动，`import -window root` 截图(Xvfb、ImageMagick、文泉驿中文字体容器里都有)。
  启动前把 `HOME` 指到 scratchpad 里的空目录，不读旧设置

## 改完之后

1. 编译无警告(`tools/build.sh` 已带 `-Wall -Wextra`)
2. 测试通过。开发中只跑相关的(`tools/build.sh test 名字`)，提交前跑一次全部；改了核心库就补对应的测试
3. 改了布局、新加了界面才截图，一般只截一张(截图很费额度)。小的文字、颜色改动不用截
4. **平时不改 README，也不改 `docs/` 里的说明文档**(用户的要求)，发版时一起更新，见 `docs/dev-notes.md`「发布新版本」。
   设备协议约定(`#CH`、`#DT` 这类)、新功能的用法也是发版时再写，平时写在提交信息和 Issue 里。
   例外：`docs/automation.schema.json` 有单元测试核对它跟引擎一致，引擎改了它要跟着改
5. 改了拖放、`third_party/libvterm`、自动化配置格式，或者测试里用原始字符串：先读 `docs/dev-notes.md` 第一节

## 特定任务先读 docs/dev-notes.md

- 写 Windows 专用代码、跑「打包发布」验证 Windows、Windows 上测试不过 → 「Windows 上容易踩的坑」
- 发布新版本(写更新说明、更新 README、打标签) → 「发布新版本」
- 用户那边复现不了的问题、SSH / 终端问题、容器里缺东西 → 「排查方法」

## 提交和推送

- 提交信息用中文。作者用仓库主人的身份，每次会话开始先设：

  ```sh
  git config user.name  "chiaple"
  git config user.email "chiaple.lei@icloud.com"
  ```

- `Co-Authored-By: Claude` 那行照常保留
- 一个提交只做一件事，每个提交都要能编译通过
- 用户同意直接推 `main`；同时推一份到会话指定的开发分支。推之前先 `git pull --rebase`
- 用户本地的远程名：Mac 上叫 `host`(`git pull host main`)，Windows 上叫 `origin`(`git pull origin main`)。
  **平时不要在回复里附 `git pull` 命令**(用户自己会拉)，只有用户问怎么拉、或者要用户在本地跑别的命令时才写，
  写时问清楚在哪台电脑上，或者两种都写
- 云端推不了标签，发版的命令给用户在自己电脑上推(详见 `docs/dev-notes.md`)

## 待办和记录

- 路线图和待办放 GitHub Issues：#1 转子 / 姿态 3D 视图，#2 通用上位机总计划，#3 串口自动化流程引擎(需求和设计在 `docs/automation-*.md`)，#4 串口之外的连接方式和协议，#5 插件 SDK(已定用 C++ 插件、QPluginLoader 加载；控件、协议、信号处理三种)，#6 用户自定义协议(表单 + JavaScript)，#7 function 模块：用户写 JavaScript 处理信号(QJSEngine)。普通用户自定义用 JavaScript(#6、#7)，开发者做固定功能用 C++ 插件(#5)
- 做完 Issue 里的一项就勾一项；关 Issue 要等用户确认，不要在提交信息里写 `fixes` / `closes`
- 提交跟某个 Issue 有关，提交信息第一行末尾写 `#编号`
- 发到 Issue 的留言结尾带 Claude Code 署名

## 用户明确说过的事

- 应用图标用 `assets/icon/source.png`，**保持原图的透明效果，不要加底色、圆角或阴影**
- 工具栏左上角也用这个图标
- macOS 窗口毛玻璃固定用「全屏界面」材质(`NSVisualEffectMaterialFullScreenUI`)。用户比较过几种材质后只要这一种，
  「材质」下拉框和「毛玻璃底色」滑块都不要(2026-10 加过又撤掉了)
- 控件的叫法(2026-12 改)：原「命令行」叫「**终端**」，原「波形图」叫「**示波器**」；终端里每按一个键就发给设备的开关叫「**逐键模式**」
  (原「终端模式」)。指数据的「波形」(波形帧、波形通道、参考波形)不改
- **界面用语要正式、规范**，不要口语化(「按什么找」「找哪个」「存进」「都没等到」这类)。表单标签、选项、按钮、出错标题都用规范说法
- 终端跟正常终端一样：屏幕上只显示设备 / 服务器发回来的，**不要「本地回显」选项**(加过又撤掉了)。
  SSH 下的逐键模式开 shell 时明确发终端设置(回显开)、终端大小变了同步给服务器
- 侧边栏是「通道」「指令」「**自动化**」「文件」「**AI**」五个标签。「自动化」原来叫「流程」，里面的「流程」「触发规则」小标题不变。
  **终端不在侧边栏**(2026-11 拿掉了)，只用工作台上的终端控件：主窗口里有个不显示的 ConsolePanel 当本体，
  控件都是它的镜子。默认布局和升级上来的老布局都会放一个终端控件
- **文件区属于这台电脑**(记的是本机路径)，所有方案共用。方案导出 / 导入、「导出配置」都不带文件区；
  导入方案时**不要弹缺文件的窗口**，找不到的文件在流程卡片上标出、运行前检查时提醒，文件区里用「在文件夹中查找…」找回
- **传输方式不归文件管**：流程「传输文件」步骤里设(查找方式 / 匹配值 / 传输协议 / 握手超时)，手动发送每次弹窗选、先填上次的
- **变量就是变量**：没有「文件类型」(按标签还是文件名找归传输步骤)，也没有「保留值」开关(控件绑定了就自动共享)。
  ⚙ 里只有运行前询问、可选值、数字范围
- 「流程运行期间手动发送」保持「发送前确认 / 直接发送」两项，不加「禁止发送」
- 默认外观(`assets/defaults/default.velix`)：毛玻璃开、控件和面板不透明度都是 0%(原来叫「卡片不透明度」，2026-10 拆成两个，用户要控件不透明、侧边栏透明)；Windows 11 的毛玻璃用亚克力(Acrylic)
- 工作台控件是像素级拖动(240 列、一行 5 像素)，不重叠、靠近邻居自动吸附对齐
- 更新由用户点击开始，**软件内下载、校验、安装并重启**；无可用校验包时保留网页下载。先查 `https://velixhost.chiaple.xyz/download/latest.json`，再查 GitHub
- **现在的界面风格用户很满意**：深灰底、圆角卡片、蓝色强调、红色只留给危险操作(断开、关闭)。
  新加的界面(控件、对话框、菜单)都沿用这套配色和 `theme.qss` 里的写法，不要另起一套风格
- **AI 助手**(侧边栏「AI」，2026-12 加)：用户接入自己购买的 API(OpenAI 兼容格式、Anthropic、本地 Ollama)。
  只读的工具自动执行；写入流程 / 变量、向设备发指令、运行流程都要用户在确认卡片上点「批准执行」。
  发指令跟手动发送一样遵守「流程运行期间手动发送」的设置。API Key 在 Windows 上存凭据管理器，其他系统存本机设置文件；
  **macOS 不用钥匙串**(本地签名每次升级都会弹窗要登录密码，2026-12 用过又撤掉了)。不随方案或配置导出。改了代码视图语法，系统提示词(`src/ai/agenttools.cpp`)要跟着改，tst_ai 会核对示例流程
