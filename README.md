# Velix 上位机

通用的嵌入式调试上位机：接串口，看实时波形，收发命令。目标是做成 [EricTool / Synex](https://www.erictool.online/) 那样可以自由拼装控件的调试台，同时跨平台(macOS / Windows / Linux)。

用 C++17 + Qt 6 Widgets 编写。作者边做边学 C++，代码注释会解释第一次出现的 C++ / Qt 概念。

![主界面](docs/images/main-window.png)

## 现在能做什么

- **测试数据**：不接硬件，点工具栏的「测试数据」就能试。生成 7 路演示波形(正弦、余弦、方波、三角波、
  锯齿波、带噪声，以及 50 Hz 加 5 次、7 次谐波的「谐波」，看频谱用)，中间夹着文字行，
  从命令行发命令会回显；数据走的是跟真串口完全一样的流程。
  发 `f` 或 `e` 它会像 Bootloader 一样进入升级模式：每秒发 'C'，用 XMODEM / YMODEM 收文件，
  收完回一行文件名、大小和 CRC32，不接板子也能试传文件
- **串口连接**：选串口和波特率(默认 2 Mbps，可手动输入)；USB 转串口排在最前面并默认选中，蓝牙等系统串口排最后。
  串口框也能直接输入路径，连列表里没有的虚拟串口(比如 socat 建的 `/tmp/velix-host`)
- **协议自动识别**，同一个串口里不同格式的数据自动分开：
  - JustFloat 二进制波形帧 → 波形和通道列表(自动算通道数)
  - FireWater 数字行(`1.5,2,3` 或 `前缀:1.5,2,3`) → 波形和通道列表
  - 普通文字行(`\n`、`\r\n` 或单独 `\r` 结尾都行) → 命令行。
    不换行的文字(提示符 `> `、Bootloader 一直发的 `C`)停 100 ms 后也先显示出来，
    后面的字接在同一行，一直发的 `C` 显示成 `CCCC…`，跟超级终端一样，收到换行才另起一行
  - `#CH` 通道描述行 → 通道名称和单位(见下面的[约定](#设备自描述通道ch))
- **工作台**：多个页面(标签页)，右上角「＋」新建空白页面，双击标签改名。
  每个页面是 12 列的网格，控件按住标题栏拖动、拖右下角改大小，松手自动吸附到格子；
  右键空白处或点「＋ 添加」放控件
- **控件**：
  - **波形**：标题栏「通道」菜单独立选择显示哪些通道，纵轴各自自适应；所有波形图共用显示点数和暂停，
    横轴同步；最大最小值降采样，20 万点也流畅。鼠标操作：

    | 操作 | 效果 |
    |---|---|
    | 滚轮 | 缩放横轴，所有波形图一起变，「显示 N 点」跟着更新 |
    | 左侧刻度上滚轮，或按住 ⌥ / ⌘ 滚轮 | 缩放纵轴，以鼠标处的值为中心，纵轴变成手动 |
    | 上下拖动 | 平移纵轴 |
    | 暂停时左右拖动 | 往回翻看历史数据，继续时回到最新 |
    | 工作台底部的时间轴滑块 | 整条代表缓冲区里的全部数据(最多 20 万帧)，拖动或点滑轨直接跳到任意位置，会自动暂停；「回到最新」恢复实时 |
    | 双击 | 纵轴恢复自适应 |

    手动调过的纵轴范围会存进布局，重启后保留

    **频域**：点标题栏的「频域」，波形下面多一块频谱图(FFT)，中间的分隔条可以上下拖。
    算的是上面波形图正在显示的那一段、那几个通道(最多最近 65536 点)，暂停、往回翻、缩放都跟着变；
    先减掉平均值(直流)，再加汉宁窗。左上角列出每个通道的最高峰(频率和幅值)。

    | 操作 | 效果 |
    |---|---|
    | 滚轮 | 缩放频率轴，以鼠标处为中心 |
    | 左右拖动 | 平移频率轴 |
    | 双击 | 显示全部频率(0 ~ 采样率的一半) |
    | 鼠标悬停 | 竖线读出那里的频率 |

    频率要知道每秒多少个点才能换算。默认用**实测帧率**(最近 5 秒平均收到多少帧)，
    设备丢帧也不影响频率，误差一般在 0.5% 以内；要更准就在 ⚙ 里手动填采样率(1 / 每帧间隔)。
    ⚙ 里还能把纵轴换成 dB，小的谐波也看得见。这些设置都存进布局
  - **按钮**：点一下发一条命令，⚙ 里设置按钮文字、命令和行尾
  - **数值显示**：大字显示某个通道的实时数值和单位
- **右侧边栏**：「通道」「命令行」「指令」「流程」「文件」五个标签页切换，工作台占满左边整个高度。
  右上角 » 收起成一条窄边，工作台占满整个窗口；窄边上的 « 再展开
  - **通道**：颜色、名称、实时数值、单位
  - **命令行**：显示设备的文字回复，输入命令发送，可选行尾 `\r\n` / `\n` / 不加
  - **指令**：跟 VOFA 的"命令"一样，把常用命令存下来，点「发送」就发。
    格式可选文本(末尾加行尾)或十六进制(`AA 55 01`、`0xAA,0x55` 都行，原样发出去)，
    新建时下面实时显示实际发送的字节。指令跟工作台布局存在同一个文件里
  - **流程**(串口自动化，第一版)：按配置自动发命令、等回复、判断、调用子流程；
    规则在设备的回复满足条件时自动启动流程。
    - 最上面显示正在运行哪个流程的哪一步(`示例主流程 › 等版本号`)、上次的结果，「停止」取消
    - 流程列表点「运行」手动启动(要先连接设备或打开「测试数据」)；规则可以单独启用 / 停用
    - **不用写 JSON**：「＋ 新建流程」打开编辑窗口，每一步一张卡片，可以上下移、修改、删除；
      「＋ 添加步骤」选发送、等待、延时、判断、调用、日志、返回，每种步骤有自己的表单。
      判断步骤下面缩进显示「满足时」「不满足时」两个分支，分支里还能再加步骤。
      「＋ 新建规则」用表单填：哪一行满足什么条件、每次 / 累计 / 连续 N 次、只触发一次、触发后延时多久、启动哪个流程
    - 等待、判断、规则的条件都有「**试一下**」：把设备发的一行粘贴进去，马上显示取到什么、满不满足
      (比如设备在关键字后面有好几个空格，按位置取就会取错，一试就知道)。
      「关键字后面」填从关键字后第几位起、取几位，空格和冒号都算一位，原样数
    - 规则取到的值比较不了(比如按数值比却不是数字)，命令行里用 ⚙ 提示原因
    - 「编辑 JSON」改整份配置，边改边检查(JSON 格式第几行第几列、调用了不存在的流程、循环调用……)，有错不能保存。
      写法见 [设计说明](docs/automation-design.md)
    - 第一次用点「加入示例」：握手测试 + 调用子流程 + 判断，开「测试数据」就能直接跑通
    - 运行日志以黄色 ⚙ 写进命令行。设备正在连续打印(启动信息、菜单)时先攒着，等这一段打完再显示，
      不插在设备输出的中间；上位机要发东西时先显示出来，「发送」总排在设备的回复前面
    - **运行时手动发送**：「先提示」时在命令行、指令、按钮上手动发送会弹窗确认(可勾「以后不再询问」)；
      「直接发送」不问。流程配置和这个设置都存在布局文件里
  - **文件**(文件区)：要发给设备的文件(固件、配置……)。「＋ 添加文件」选文件、起名字、设默认的传输方式：
    - **YMODEM**、**XMODEM-1K**、**XMODEM**：设备进入接收状态后一直发 `C` 的就是这类。
      上位机等到 `C` 才开始，每块带 CRC，设备回 ACK 再发下一块，出错重发，YMODEM 还会告诉设备文件名和大小
    - **原样发送**：按块直接发，可以设每块多大、块与块之间隔多久
    - 只记文件的位置：重新编译覆盖以后，列表里的大小、CRC32 跟着变，发的也是新的；文件不在了红字提示
    - 每个文件右边「发送」；命令行的「文件」按钮也能选。传输时状态栏显示进度，可以取消；
      传输期间设备回的字节交给传输协议，传完设备紧接着打印的文字照常显示
    - 流程里加「传输文件」步骤，就能把升级串起来：发 `f` → 传固件(YMODEM 自己等 `C`) → 等设备打印确认
  - 停在「通道」或者收起来的时候，设备的回复记成未读：标签上显示「命令行 (3)」，窄边上显示蓝色数字，
    状态栏显示最新一条，点它直接打开命令行
- **自动保存**：退出时保存所有页面和控件(位置、大小、设置)，以及串口、波特率、窗口大小、
  侧边栏(停在哪个标签、多宽、收没收起来)，下次打开原样恢复
- **链路统计**(状态栏)：每秒帧数、文字行数、未识别字节、数据量，判断有没有丢数据

后续计划见 [Issue #2](https://github.com/chiaple/Velix_host/issues/2)。
**串口自动化流程引擎**已经能用(侧边栏「流程」标签，可视化编辑、文件传输都有了)，后面还有循环、变量、通知，
见 [需求](docs/automation-requirements.md)、[设计说明](docs/automation-design.md) 和 [Issue #3](https://github.com/chiaple/Velix_host/issues/3)。

## 构建

需要 **Qt 6.10 或更高版本**，并装有这几个模块：Qt Widgets、Qt Serial Port、Qt SVG、Qt Test(Qt 安装器的 Maintenance Tool 里勾选)。

**Qt Creator**：打开 `CMakeLists.txt`，点运行。运行后点工具栏的「测试数据」，不接板子也能看到波形。

**CLion**：Settings → Build → CMake → CMake options 里加上 Qt 的路径，比如

```
-DCMAKE_PREFIX_PATH=/Users/<你>/Qt/6.12.0/macos
```

**命令行**：

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH=<Qt 路径>
cmake --build build
```

### Windows

1. 从 Qt 官网下载在线安装器(Qt Online Installer)，登录 Qt 账号后选 **Qt 6.12.0**，勾这几项：
   - **MinGW 64-bit**(Qt 本体，用 MinGW 编译器编好的那一份)
   - **Additional Libraries → Qt Serial Port**
   - **Developer and Designer Tools → MinGW 64-bit** 编译器和 **Qt Creator**(一般默认勾着)

   MinGW 是安装器自带的编译器，不用另外装 Visual Studio。
2. 拿代码：`git clone -o host https://github.com/chiaple/Velix_host.git`
   (`-o host` 让远程也叫 host，跟 Mac 上一样用 `git pull host main` 更新)
3. Qt Creator 打开 `CMakeLists.txt`，选 `Desktop Qt 6.12.0 MinGW 64-bit` 这个 Kit，点运行
4. 串口在 Windows 上叫 `COM3` 这种名字；USB 转串口没出现的话，先装 CH340 / CP2102 的驱动

**CLion**：Qt 路径写成 `-DCMAKE_PREFIX_PATH=C:/Qt/6.12.0/mingw_64`，
Toolchain 选 Qt 自带的 MinGW(`C:/Qt/Tools/mingw1310_64`，版本号以实际为准)，要跟编 Qt 的那个编译器一致。
从 CLion 直接运行如果提示找不到 `Qt6Core.dll`，在运行配置的环境变量里把 `C:\Qt\6.12.0\mingw_64\bin` 加到 `PATH`
(Qt Creator 会自动处理，不用管)。

## 测试

协议解析、数据中心、频谱计算、自定义指令、自动化流程有单元测试(`tests/`)，不需要界面和硬件：

```sh
cd build && ctest --output-on-failure
```

也可以在 Qt Creator / CLion 里直接运行 `tst_streamdecoder`、`tst_automation`、`tst_filetransfer` 这三个目标。

## 目录结构

```
CMakeLists.txt
src/
├── main.cpp                程序入口
├── comm/                   通信和协议解析(不含界面代码)
│   ├── datasource.h          数据源接口：串口、TCP、CAN……都实现它
│   ├── serialsource.*        串口数据源
│   ├── simulatedsource.*     测试数据源：自己生成演示数据
│   ├── simulatedbootloader.* 测试数据里假装的 Bootloader：用 XMODEM / YMODEM 收文件
│   ├── filetransfer.*        文件传输基类、传输方式设置、原样发送
│   ├── xmodem.*              XMODEM / XMODEM-1K / YMODEM 发送方
│   ├── protocolparser.h      解析器接口：每种协议格式一个子类
│   ├── justfloatparser.*     JustFloat
│   ├── textlineparser.*      文字行、FireWater、#CH
│   └── streamdecoder.*       混合流分离：轮流问各个解析器，把消息切出来
├── data/                   数据中心(不含界面代码)
│   ├── ringbuffer.h          环形缓冲区(模板)
│   ├── channelstore.*        所有通道的名称、颜色、数据
│   ├── timewindow.*          所有波形图共用的时间窗口：显示多少点、暂停
│   ├── frameratemeter.*      实测帧率：最近 5 秒平均每秒多少帧，频谱换算 Hz 用
│   ├── commandstore.*        自定义指令：文本 / 十六进制、编号、存取 JSON
│   ├── filestore.*           文件区：名字、路径、默认传输方式，读文件、CRC32
│   └── gridplacement.*       网格摆放的计算：某块格子空不空、空位在哪
├── analysis/               分析计算(不含界面代码)
│   └── spectrum.*            频谱：FFT、汉宁窗、幅值谱、找峰
├── automation/             串口自动化流程引擎(不含界面代码，见 Issue #3)
│   ├── extractor.*           字段提取：从一行文字里取值(关键字后、分隔符、固定位置、正则、JSON)
│   ├── condition.*           条件判断：文本 / 数值(十进制、十六进制)比较
│   ├── rule.*                规则引擎：每来一行检查规则，满足就启动流程(每次 / 累计 / 连续 N 次、只触发一次)
│   ├── flow.*                流程和步骤：send / wait / delay / if / log / return / call / transfer，JSON 读写
│   ├── flowvalidator.*       流程校验：编号重复、引用不存在、子流程循环调用、嵌套层数
│   ├── flowrunner.*          执行引擎：非阻塞状态机，超时重试、子流程返回结果、停止
│   ├── automationstore.*     所有规则和流程：整体校验后读入、存取 JSON、示例、运行时手动发送的设置
│   └── describe.*            把步骤、条件翻成中文一句话，编辑界面的卡片和运行日志共用
├── ui/                     界面
│   ├── mainwindow.*          主窗口：拼装各部分，连接数据流
│   ├── workspace.*           工作台：页面、添加控件、保存恢复布局
│   ├── timelinebar.*         工作台底部的时间轴滑块
│   ├── sidebar.*             右侧边栏：通道 / 命令行 / 指令 / 流程 / 文件五个标签、收起展开、未读条数
│   ├── tilecanvas.*          一个页面的网格画布：摆放、拖动、缩放
│   ├── tile.*                控件基类：标题栏、缩放把手、存取 JSON，所有控件都继承它
│   ├── waveformtile.*        波形控件：标题栏的「通道」菜单、「频域」开关、⚙ 设置
│   ├── waveformview.*        波形绘制(QPainter)
│   ├── spectrumview.*        频谱绘制(波形控件里「频域」打开后的下半块)
│   ├── plotstyle.h           波形和频谱共用的配色、留白、刻度间隔
│   ├── buttontile.*          按钮控件
│   ├── valuetile.*           数值显示控件
│   ├── lineending.*          行尾选项(命令行和按钮共用)
│   ├── channelpanel.*        通道列表(侧边栏的「通道」标签)
│   ├── channellistmodel.*    通道列表的数据模型
│   ├── consolepanel.*        命令行(侧边栏的「命令行」标签)
│   ├── commandpanel.*        指令列表(侧边栏的「指令」标签)：新建、修改、删除、发送
│   ├── flowpanel.*           流程(侧边栏的「流程」标签)：运行状态、流程和规则列表、新建 / 修改 / 删除
│   ├── flowdialog.*          流程编辑窗口：步骤卡片、上下移、判断的两个分支
│   ├── stepdialog.*          一个步骤的表单(按类型显示要填的项)
│   ├── ruledialog.*          触发规则的表单
│   ├── matcheditor.*         取值方式 + 条件 + 「试一下」，等待、判断、规则共用
│   ├── filepanel.*           文件区(侧边栏的「文件」标签)：添加、修改、移除、发送
│   ├── transferoptionseditor.* 选传输方式的表单，文件区和流程的传输步骤共用
│   └── theme.*               深色主题
└── style/                  样式表(dark.qss)和图标(箭头、关闭)
tests/                      单元测试：tst_streamdecoder(通信和数据)、tst_automation(自动化)、tst_filetransfer(文件传输)
assets/icon/                应用图标(gen_icons.py 从 source.png 生成)
docs/
├── images/                 文档用的截图
├── automation-requirements.md  串口自动化流程引擎：需求(Issue #3)
└── automation-design.md        串口自动化流程引擎：设计说明
```

`comm/`、`data/`、`analysis/`、`automation/` 编成静态库 `velixcore`，界面程序和单元测试都链接它，所以这几层不能依赖任何界面类。

## 架构

```
数据源 DataSource：SerialSource(串口) / SimulatedSource(测试数据)
   │ 字节
   ▼
StreamDecoder：JustFloatParser、TextLineParser
   ├─ 数据帧 ─► ChannelStore ─┬─► Workspace：多个页面，每页的控件(波形、数值……)从这里读数据
   │                         └─► ChannelListModel：通道列表
   └─ 文字 ───► ConsolePanel：命令行(看不见时 SideBar 记未读，状态栏显示最新一条)
                   │ 命令(按钮控件、「指令」标签的命令也走这里)
                   ▼
              当前打开的数据源
```

- **加一种数据源**(TCP、UDP、CAN)：写一个 `DataSource` 的子类
- **加一种协议**：写一个 `ProtocolParser` 的子类，在 `StreamDecoder` 里登记
- **加一种控件**(滑条、仪表盘……)：写一个 `Tile` 的子类，实现类型名、默认大小、`saveSettings` / `loadSettings`，
  再在 `workspace.cpp` 的 `kTileKinds` 加一行、`createTile` 加一个分支
- `ChannelStore` 只放数据；哪个图显示哪些通道由各个控件自己记住
- 各部分之间只用信号与槽连接，连线都在 `MainWindow::connectDataFlow()` 里

### 自动识别怎么选

每收到一批字节，`StreamDecoder` 问每个解析器"开头这段是不是你的"，回答有四种：肯定是(Strong)、可能是(Weak)、数据没收全(NeedMore)、不是(NoMatch)。

1. 有"肯定是"的，选它。JustFloat 连续 3 帧通道数一样就锁定，之后在预期位置看到帧尾就是"肯定是"
2. 都是"可能是"，选最短的：先把短的那条切走，剩下的还能继续判断
3. 都不是，但有人说数据没收全：等下一批
4. 谁都不认识：跳过开头一个字节，计入"未识别"

## 布局文件

退出时工作台布局存成 JSON(格式见 `Workspace::saveLayout` 上面的注释)，「指令」标签里的指令也存在这个文件里：

| 系统 | 位置 |
|---|---|
| macOS | `~/Library/Application Support/Velix/VelixHost/workspace.json` |
| Windows | `%APPDATA%\Velix\VelixHost\workspace.json` |
| Linux | `~/.local/share/Velix/VelixHost/workspace.json` |

把这个文件删掉，下次打开就回到默认布局(一个页面、一个波形图)。

## 设备自描述通道(#CH)

设备可以发一行文字，告诉上位机每个通道叫什么、单位是什么：

```
#CH Ia[A],Ib[A],Iq[A],Speed[rpm]
```

- 以 `#CH ` 开头(注意有一个空格)，以换行结尾
- 通道之间用逗号分开，按顺序对应 CH0、CH1……
- 方括号里是单位，可以省略：`#CH Ia[A],Mode`
- 切换模式、通道含义变了时，再发一行新的即可

不发这一行也能用，通道名默认是 CH0、CH1……

单片机端示例：

```c
// 上电或切换模式时发一次，跟波形走同一个串口就行
const char *names = "#CH Ia[A],Ib[A],Iq[A],Speed[rpm]\r\n";
UART_Send((const uint8_t *)names, strlen(names));
```
