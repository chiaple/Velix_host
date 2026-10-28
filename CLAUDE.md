# Velix 上位机协作约定

## 回答语言

跟用户的所有对话一律用中文回答，包括中途的进度说明。代码标识符、协议格式这类本来是英文的照常。
汇报 CI 结果、看完日志总结原因这种时候特别容易顺手写成英文(出现过好几次)，发出去之前检查一遍。

## 用户在学 C++

用户第一次用 Qt 和 C++，边做功能边学。所以：

- 代码注释用中文，解释"为什么这么写"；第一次出现的 C++ / Qt 概念(虚函数、模板、信号与槽、模型/视图……)在注释里用一两句话说明
- 能用单片机里的东西打比方就打比方(用户写过 STM32 固件，熟悉 C)
- 每次改完，回复里讲清楚改了什么、用到了哪些新概念、该看哪几处代码

## 方向(已定，别改)

做**通用**、可配置的上位机(像 EricTool / Synex)，不做 Velix 专用。不要在代码里写死某个设备的命令或通道。
Velix 相关的东西以后做成配置文件，不进代码。详见 Issue #2。

## 代码结构规则

- `src/comm/`、`src/data/`、`src/analysis/`、`src/automation/` 编进静态库 `velixcore`，**不能 include 任何 Widgets 相关的头文件**，单元测试要能不开界面跑
- 新数据源 = `DataSource` 子类 + `src/ui/connection/` 里的 `ConnectionPanel` 子类(在 `MainWindow` 构造函数的 `m_panels` 登记)；新协议 = `ProtocolParser` 子类；新控件 = `Tile` 子类，不要在别处加特判
- 新控件要在 `workspace.cpp` 的 `kTileKinds` 和 `createTile` 登记；控件的设置都要实现 `saveSettings` / `loadSettings`，
  不然重启就丢了。布局 JSON 带 `version`，改格式时要能读旧文件(用户的布局不能因为升级就没了)
- `ChannelStore` 只放通道数据，"哪个图显示哪些通道"这类显示状态归控件自己；
  所有波形图的横轴(显示点数、暂停)共用 `TimeWindow`
- 各部分之间只用信号与槽连接，连线集中在 `MainWindow::connectDataFlow()`
- 外观写在 `src/style/theme.qss`，颜色写成 `@名字`，名字和夜间 / 白天的默认值登记在 `src/style/colors.json`。
  C++ 里只设 `objectName` / `role` 属性，不写颜色；波形绘制这类 QPainter 代码用 `Theme::color("名字")` 取色，也不写死颜色
- 新增 `.cpp` / `.h` 要加进 `CMakeLists.txt`，并更新 README 的目录结构

## 改完之后

1. 本地编译无警告(`-Wall -Wextra`)
2. `ctest` 全部通过；改了 `comm/`、`data/`、`analysis/` 或 `automation/` 就补对应的测试
3. 改了界面就截图看一眼，确认没有错位
   - 截图用的 offscreen 平台不支持真正的拖放(`QDrag::exec()` 马上返回)，直接发拖放事件也绕过了 `exec()` 里的事件循环。
     改了拖放就用 `xvfb-run` + xcb 平台，用 QTest 发鼠标按下 / 移动 / 松开真拖一次，最好开 AddressSanitizer。
     (2026-10 文件夹拖动崩溃就是这样漏掉的：放下时列表重建删掉了被拖的控件，`exec()` 返回后还在用它)
4. README 里受影响的部分(功能列表、目录结构、协议约定)同步更新
5. 改了自动化配置格式(字段、取值、默认值、执行规则)，两份说明都要改：
   `docs/automation-json-reference.md`(中文，给人看)、`docs/automation.schema.json`(字段、类型、取值的精确定义)
   和 `docs/automation-ai-spec.md`(英文，只写 Schema 表达不了的执行规则，不写给人看的解释)。
   tst_automation 的 schemaMatchesEngine 会核对 Schema 跟引擎一致、文档例子都符合 Schema

## Windows 上容易踩的坑

本地(Mac / Linux 容器)编不了也跑不了 Windows 版，Windows 只能靠 GitHub Actions 的「打包发布」验证。
2026-10 第一次在 Windows 上跑单元测试，折腾了好几轮才通过，记下来：

- **验证 Windows**：Actions 页面选「打包发布」→ Run workflow(分支 main)。不要在旧的运行里点 Re-run，
  那会用当时的旧代码重跑。只编译不发布，但很耗额度(macOS 按 10 倍、Windows 按 2 倍算)，跑之前先问用户
- **Windows 上 ctest 看不到测试的输出**(加 -V 也是空的，原因没查清)。工作流里测试失败时会直接运行没过的测试程序，
  用 QTest 的 `-o 文件,txt` 把结果写进文件再打印，还打印退出码：到「单元测试 (Windows)」那一步的日志里看
- **换行**：Windows 上 git 取代码会把文本文件的换行改成 `\r\n`。测试或程序里按 `\n` 解析读进来的文本文件时，
  先把 `\r\n` 换成 `\n`(tst_automation 读格式说明里的例子就栽在这)
- **网络**：Windows 上连一个没人监听的端口，被拒绝后系统会重试，2 秒多才报错(Mac / Linux 马上报)。
  测试里等「连接失败」这类信号至少给 10 秒
- **测试程序要是控制台程序**：qt_add_executable 在 Windows 上默认是窗口程序。新增测试要加进 CMakeLists.txt 里
  `WIN32_EXECUTABLE FALSE` 那一行的列表
- **libssh**：Windows 上用 vcpkg 装，第一次要从源码编 OpenSSL(约 20 分钟)，之后走缓存。
  缓存键是 `vcpkg-libssh-x64-windows-v1`，要强制重编就把 v1 改成 v2

## 提交和推送

- 提交信息用中文。作者用仓库主人的身份，每次会话开始先设：

  ```sh
  git config user.name  "chiaple"
  git config user.email "chiaple.lei@icloud.com"
  ```

- `Co-Authored-By: Claude` 那行照常保留
- 一个提交只做一件事，每个提交都要能编译通过
- 用户同意直接推 `main`；同时推一份到会话指定的开发分支。推之前先 `git pull --rebase`
- 用户本地的远程名叫 `host`，跟用户说命令时写 `git pull host main`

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
- **现在的界面风格用户很满意**：深灰底、圆角卡片、蓝色强调、红色只留给危险操作(断开、关闭)。
  新加的界面(控件、对话框、菜单)都沿用这套配色和 `theme.qss` 里的写法，不要另起一套风格
