# 开发备忘(Windows、发版、排查)

CLAUDE.md 只放每次都要用的约定；这里是**特定任务才用得到**的细节，做到相关的事再读对应的一节。

## 改完之后：特殊情况的检查

- **改了拖放**：截图用的 offscreen 平台不支持真正的拖放(`QDrag::exec()` 马上返回)，直接发拖放事件也绕过了 `exec()` 里的事件循环。
  要用 `xvfb-run` + xcb 平台，用 QTest 发鼠标按下 / 移动 / 松开真拖一次，最好开 AddressSanitizer
  (`BUILD_DIR=build-asan CXXFLAGS_EXTRA="-fsanitize=address" tools/build.sh test`)。
  2026-10 文件夹拖动崩溃就是这样漏掉的：放下时列表重建删掉了被拖的控件，`exec()` 返回后还在用它
- **改了 `third_party/libvterm`**：用 AddressSanitizer 编一份跑 tst_terminal(Linux 上不崩不代表 Windows 上不崩，
  2026-10 改大小越界就是 Linux 过了、Windows 崩)，本地修改记进 `third_party/libvterm/README.velix.md`
- **moc 看不懂写在宏参数里的原始字符串**：`QVERIFY(f(R"(...)"))` 会编译失败，先放进变量
- **改了自动化配置格式**(字段、取值、默认值、执行规则)，三份说明都要改：
  `docs/automation-json-reference.md`(中文，给人看)、`docs/automation.schema.json`(字段、类型、取值的精确定义)
  和 `docs/automation-ai-spec.md`(英文，只写 Schema 表达不了的执行规则，不写给人看的解释)。
  tst_automation 的 schemaMatchesEngine 会核对 Schema 跟引擎一致、文档例子都符合 Schema

## Windows 上容易踩的坑

云端容器(Linux)编不了也跑不了 Windows 版。用户在 Windows 上用 CLion(Qt 自带的 MinGW)本地编译、试效果；
要验证 MSVC 编译和打包就靠 GitHub Actions 的「打包发布」。写了 Windows 专用代码(`#ifdef Q_OS_WIN`)，
至少用假的头文件做一次语法检查，再请用户在 Windows 上编译。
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
- **可选的库**：libssh(SSH)、Qt WebSockets(WebSocket)、Qt Multimedia(提示音放声音)找不到就自动跳过，
  不报错。用户本地编出来「少了某个功能」先看 CMake 输出里「Velix：没找到……」那几行；发布版都带着

## 发布新版本

- **发版前更新 README**：平时改功能不动 README(用户要求)，发版时对照上一个标签以来的提交
  (`git log 上一个标签..HEAD`)，把功能列表、目录结构(新增的文件)、协议约定(`#CH`、`#DT` 这类)、测试列表一次补齐
- 发版前写好 `docs/releases/<标签>.md`(更新说明，发布页面和 `latest.json` 用它，程序「检查更新」时显示)，
  只写这个版本真的包含的东西(看标签打在哪个提交上)；`CMakeLists.txt` 的 `project(... VERSION x.y.z)` 跟着改
- **云端会话推不了标签**(代理拒绝，403)，不要绕过。把命令给用户，让用户在自己电脑上推：
  `git pull <远程> main` → `git tag vX.Y.Z` → `git push <远程> vX.Y.Z`。
  标签打错了(比如 pull 失败后打在旧提交上)：`git tag -d vX.Y.Z`、`git push <远程> :refs/tags/vX.Y.Z` 删掉再重打
- 推标签就会跑「打包发布」，耗 Actions 额度。跑完看结果，失败了看日志修好再重打

## 排查方法

- **用户那边复现不了的显示问题**：请用户点「录制」录一段 `.vxrec`(收到的原始字节和时间)，在容器里原样回放进
  解码器 / 终端屏幕，对比哪一步不对。SSH 终端上下移动内容重复，就是回放后发现是本地回显把方向键喂给了自己的屏幕
- **SSH、终端**：容器里可以起一个临时 sshd(端口 2223，公钥文件放 scratchpad，**不要改 /root/.ssh**)真连测试；
  在终端里跑 Claude Code 能测重画类界面
- **容器的限制**：没有声卡(Qt Multimedia 的 GStreamer 后端一建播放器就崩，播放器要在第一次放声音时才建)；
  访问不了用户的网站 velixhost.chiaple.xyz；推不了标签
