# 串口自动化流程引擎 — 设计说明

> 需求见 [automation-requirements.md](automation-requirements.md)，进度见 Issue #3。
> 这份文档回答"代码怎么组织、数据怎么流、配置长什么样"，确认后再动手。

## 1. 先说结论

- **复用现有的数据通路**，不另起 SerialManager / ReceiveBuffer / ProtocolParser：
  串口收发用 `DataSource`，拆行用 `StreamDecoder` + `TextLineParser`，发送用 `MainWindow::sendBytes`，
  指令引用「指令」标签里的 `CommandStore`
- **新代码放 `src/automation/`，编进 `velixcore`，不碰界面**，全部能用单元测试 + 模拟串口数据验证
- **单线程、事件驱动**：等待、超时、重试都是状态机 + 定时器，不阻塞界面，不需要多线程
- **配置是 JSON**，存在 `workspace.json` 的 `"automation"` 里(跟指令一样，导出布局时一起带走)
- **第一版不做可视化编辑器**：先做到"JSON 能写、能校验、能运行、能看日志"，树形编辑器放后面

## 2. 模块和文件

```
src/automation/                      (velixcore，不含界面)
├── extractor.*        字段提取：从一行文字里取出值(关键字后、固定位置、分隔符第 N 段、正则、JSON 字段)
├── condition.*        条件判断：运算符 + 目标值，文本比较 / 数值比较(十进制、十六进制、小数)
├── rule.*             规则 + RuleEngine：每来一行就检查所有规则，满足触发条件时启动指定流程
├── flow.*             流程的数据结构(Flow、Step)，JSON 读写
├── flowvalidator.*    配置校验：字段合法、引用的流程 / 指令存在、子流程不能循环调用、嵌套深度上限
├── flowrunner.*       执行引擎：一个状态机，一步一步执行流程，处理等待、超时、重试、子流程返回
├── variables.*        流程变量：${名字} 换成值(整段 JSON 里的字符串都换)
└── automationstore.*  所有规则和流程，整体校验后读入，存取 JSON，示例；
                       存两份：原样的(编辑、保存)和换过变量的(交给引擎跑)；
                       发 changed(保存用)、rulesChanged、flowsChanged(只启用规则时不打断正在跑的流程)

src/comm/(第六阶段已实现，传输协议不碰串口，放在通信层)
├── filetransfer.*     FileTransfer 基类 + TransferOptions(传输方式) + RawTransfer(原样分块发送)
├── xmodem.*           XmodemTransfer：XMODEM / XMODEM-1K / YMODEM 发送方
└── simulatedbootloader.*  「测试数据」里假装的接收端

src/data/filestore.*   文件区：名字、路径、标签、文件夹(传输方式不归文件管，流程步骤 / 手动发送时选)

src/ui/
├── flowpanel.*        侧边栏第 4 个标签「自动化」：流程列表、运行 / 停止、当前步骤和状态
└── flowlogview.*      运行日志(或者直接写进终端，加一个 ⚙ 标记，见第 7 节)
```

需求文档里的模块和这里的对应关系：

| 需求文档 | 这里 |
|---|---|
| SerialManager | 现有的 `DataSource` / `SerialSource` |
| ReceiveBuffer | 现有的 `StreamDecoder` + `TextLineParser`(补上单独 `\r` 换行) |
| ProtocolParser | 现有接口；JSON / 分隔符解析放进 `extractor`，二进制协议跟 Issue #2 第四阶段"自定义协议"合并 |
| RuleEngine | `rule.*` |
| FlowEngine + ActionExecutor | `flowrunner.*`(动作是状态机里的步骤，不单独成类) |
| TransferManager | `comm/filetransfer.*`、`comm/xmodem.*`；`MainWindow::startTransfer` 管同一时间只传一个 |
| FlowConfigManager | `automationstore.*` + `flowvalidator.*` |
| ExecutionMonitor | `flowpanel.*` + 日志 |

## 3. 数据怎么流

```
串口 ─► DataSource ─► StreamDecoder ─┬─ 波形帧 ─► ChannelStore(不变)
                                     └─ 文字行 ─► ConsolePanel(不变)
                                               ├─► RuleEngine：规则满足 ─► 启动流程
                                               └─► FlowRunner：正在等响应的话，拿来匹配

FlowRunner ─ 要发送 ─► MainWindow::sendBytes ─► DataSource ─► 串口
           ─ 日志、当前步骤、结果 ─► 界面
```

- 连线照旧集中在 `MainWindow::connectDataFlow()`
- **旧数据不误判**(需求 6)：FlowRunner 只在"正在等待"时拿进来的行去匹配，
  延时期间、上一步之前收到的行直接忽略。程序是单线程的，"发送"和紧接着的"等待"之间
  不会插进别的行，所以不需要给每行编号(原计划的行编号 seq 实现时去掉了，效果一样、更简单)。
  回复快到"发送的信号还没返回就来了"时先排队，进入等待后再匹配，不会错过
- 文件传输期间要拿原始字节而不是"行"：传输时 `DataSource` 的字节改送给 `FileTransfer::feed`，
  它返回用掉了几个字节；传输在一批字节中间结束时(最后的 ACK 后面紧跟着设备打印的文字)，
  剩下的交回解码器，不会被吞掉。传输开始前 `StreamDecoder::discardPending()` 扔掉攒着的半截文字
  (设备一直发的 `CCC` 没有换行)，JustFloat 锁定的通道数留着。原样发送不看回复，一个字节都不用

## 4. 字段提取和条件判断

### 4.1 提取方式(extractor)

| `mode` | 参数 | 例子：`INV Flash CRC :0xb76a` |
|---|---|---|
| `after_keyword` | `keyword`；`position`(关键字后第几位起，从 1 数，空格、冒号都算一位，原样数)、`length`(取几位，-1 到行尾)。`position` 为 0 或不写：老写法，跳过空格和一个 `:` / `=`(或 `delimiter`)取到行尾 | `INV Flash CRC    :0xb76a`，position=6、length=6 → `0xb76a` |
| `split` | `delimiter`、`index` | delimiter=`:`、index=1 → `0xb76a` |
| `fixed` | `offset`、`length` | offset=15、length=6 → `0xb76a` |
| `regex` | `pattern`(取第 1 个括号) | `CRC\s*:\s*(0x[0-9a-f]+)` → `0xb76a` |
| `json` | `path`(如 `inv.crc`) | 行本身是 JSON 时用 |
| `whole_line` | — | 整行 |

提取不到 = "字段不存在"，条件里的 `exists` / `not_exists` 就是判断这个。

### 4.2 条件(condition)

- 运算符：`==` `!=` `contains` `not_contains` `>` `<` `>=` `<=` `exists` `not_exists` `regex`
- `compare`：
  - `text`：按字符串比，可选不区分大小写
  - `number`：两边都按数字解析，`0x` 开头当十六进制，`0b` 二进制，其余十进制 / 小数；
    解析失败算"不满足"并在日志里写原因
  - 不写时：`>` `<` 这类默认 `number`，`==` 默认 `text`
- `0xB76A` 和 `0xb76a`：`number` 下相等，`text` 下不相等 —— 这正是需求 4.2 说的"明确区别"

### 4.3 变量(已实现全局变量)

配置最外层的 `"variables": {"FLASH_TARGET": "0x1234"}`，流程和规则里任何字符串都能写 `${FLASH_TARGET}`。
用户的场景：目标 CRC 既要拿来判断、又决定传哪个固件。文件区里的固件按 CRC 打标签(`FileEntry::tags`；
`FileStore::find` 按 编号 → 名字 → 标签 找，同名或同标签不止一个就报错；变量可以设 `fileBy` 只按标签 / 名字找，
读配置时给 `file` 正好是 `${这个变量}` 的传输步骤补上 `fileBy`)，
条件的 `expected` 和传输步骤的 `file` 都写同一个变量，改一处两边一起变(不在代码里写死"CRC → 文件"的对应关系)。

做法：`AutomationStore` 读配置时存两份。原样的(`${...}` 留着)给编辑界面和保存用；
把每个流程、规则转回 JSON、换掉字符串里的变量、再用同一个 `fromJson` 读一遍，得到运行用的那份交给引擎。
这样数值、正则的检查只写一份：`Condition` / `send` 碰到带 `${` 的值先跳过检查，换完再查。
变量没定义、换完不合法都算配置错误，整份不换。界面上改变量也是拼一份新配置走 `load`，跟改流程同一条路。

运行中改变量(第五阶段)：`wait` 的 `saveAs` 把提取到的值存进变量、`set` 步骤赋值。被它们写的变量名
(`runtimeVariableNames` 从所有流程里收集)读配置时不换，留着 `${名字}`；`FlowRunner` 每次 `start` 用全局变量的值做初值
(没有就是空)，执行发送、日志、条件目标值、传输文件名、提示时才换成当时的值。`if` / `repeat.until` 写了 `variable` 就判断变量的值。

## 5. 规则引擎

```json
{
  "id": "auto_upgrade",
  "name": "开机检测到 CRC 就检查是否需要升级",
  "enabled": true,
  "extract": {"mode": "after_keyword", "keyword": "INV Flash CRC"},
  "condition": {"op": "exists"},
  "trigger": {"mode": "once"},
  "startFlow": "DeviceUpgrade"
}
```

- `trigger.mode`：`every`(每次满足都触发)、`once`(触发一次后停用，直到手动复位或重新连接)、
  `count`(累计满足 N 次)、`consecutive`(连续 N 行满足，中间有一行不满足就清零)
- **流程正在运行时，规则不会再启动新的流程**(只记一条日志)，防止设备重复输出导致重复烧录(需求 4.3)
- `trigger.delayMs`：触发后等多久再启动流程(毫秒，默认 0)。设备还在打印菜单时等它打完；等的这段时间流程已算运行中，可以停止

## 6. 流程和步骤

### 6.1 步骤类型(第一版)

| `type` | 作用 | 主要参数 |
|---|---|---|
已实现(第三阶段，`src/automation/flow.*`)：

| `type` | 作用 | 参数 |
|---|---|---|
| `send` | 发送 | `command`(指令台里的指令编号) 或 `data` + `format`(text / hex) + `lineEnding`(默认 `\r\n`) |
| `wait` | 等一行满足条件的数据 | `extract` + `condition`，或简写 `match`(整行包含)；`timeoutMs`(默认 1000)、`retries`、`resend`(重试前把上一次发送再发一遍)、`onTimeout`(`fail` 默认 / `continue`) |
| `if` | 条件分支 | 拿"最近等到的那一行"按 `extract` + `condition` 判断；`then`、`else` 里可以放任何步骤 |
| `delay` | 延时 | `ms` |
| `call` | 调用子流程 | `flow`、`onFail`(`fail` 默认 / `continue`) |
| `transfer` | 传输文件区里的文件(第六阶段) | `file`(文件区的编号或名字)；`transfer`(新流程都写；老配置没写时用老版本在文件上设的)：`{"protocol": "ymodem" / "xmodem1k" / "xmodem" / "raw", "handshakeTimeoutMs", "chunkSize", "intervalMs"}`；`onFail` |
| `log` | 写日志 | `message` |
| `return` | 结束当前流程并返回结果 | `result`：`success` / `fail`，可带 `message` |

每一步都可以写 `id`，日志和当前位置里显示它(「设备升级 › Flash 升级 › 等待握手」)。

第五阶段加的：

| `type` | 作用 | 参数 |
|---|---|---|
| `repeat` | 循环 | `times`(0 = 不限，要配 `until`)、`until`(`extract` + `condition`，可写 `variable`)、`steps` |
| `goto` | 跳到同一层或外层的某一步 | `target`(步骤 id)；`wait` 也可以 `"onTimeout": "goto"` + `"goto": id` |
| `set` | 运行中给变量赋值 | `name`、`value`(可带 `${别的变量}`) |
| `notify` | 弹出提示 | `message`、`wait`(true：等用户点「继续」，点「停止」取消流程) |
| 变量 | `wait` 加 `saveAs` 存下取到的值；`if` 写 `variable` 判断变量 | — |

执行引擎的实现：`repeat` 在当前层压一个带 `repeat` 标记的 Block，走完一遍判断 `until` / 次数，再来一遍就把下标归零；
`goto` 从最里面的 Block 往外找目标 id，找到就弹掉里面的 Block、把下标设到目标。
一次 `advance()` 里执行超过 10000 步(没碰到等待)就当死循环，整个运行按失败结束。

### 6.2 执行引擎(FlowRunner)是个状态机

```
          start(flow)
 Idle ───────────────► Running ──执行到 wait──► WaitingLine ──匹配到──► Running
  ▲                       │  ▲                     │ 超时
  │                       │  └──── 重试 ◄──────────┘ (还有次数)
  │                       │         └─ 次数用完 ─► 按 onTimeout 处理
  │                       ├─ delay ─► WaitingDelay ──时间到──► Running
  │                       ├─ call ──► 压栈，执行子流程；子流程 return ──► 出栈，拿到结果继续
  │                       └─ 最外层流程结束
  └──── finished(结果) ◄──┘                 stop() 任何状态 ─► Cancelled
```

- **调用栈**：每层记"哪个流程、执行到第几步、循环到第几次"。子流程返回
  `success / fail / cancelled / timeout`，调用方按 `onFail` 决定继续还是一起失败
- **不阻塞**：等待和延时用一个单次定时器，事件循环照常跑，界面不卡。跟单片机里非阻塞的状态机一样
- **停止**：`stop()` 立刻取消定时器、清空调用栈，正在进行的传输也会收到取消
- **同一时间只跑一个流程**(需求 10：独占)

### 6.3 校验(运行前和保存时都做)

- 必填字段、类型、取值范围(`timeoutMs > 0` 这类)，出错时报出位置，比如 `DeviceUpgrade → 第 2 步 → then → 第 1 步：timeoutMs 必须大于 0`
- 引用的子流程、指令都存在
- 子流程调用关系里不能有环(A 调 B、B 又调 A)，用深度优先搜索检查；运行时嵌套深度上限 16
- `goto` 只能跳到同一层或外面几层里存在的步骤(`checkGotos`，跟执行时从里往外找的顺序一致)

## 7. 界面(第一版，第四阶段已实现)

- 侧边栏第 4 个标签 **「自动化」**(`src/ui/flowpanel.*`)：
  - 状态卡片：运行中显示当前位置(`DeviceUpgrade › FlashUpgrade › 等待握手`)和「停止」，跑完留一行上次的结果；
    还没跑过不显示
  - 流程、触发规则、变量各一个小标题，新建按钮「＋」在小标题右边；列表最后是「运行设置」卡片
    (连接后自动运行、运行时手动发送)
  - 流程列表：每个流程一张卡片，第二行是步骤摘要，右边「运行」；有流程在跑时所有「运行」变灰(同一时间只跑一个)，
    正在跑的那张边框变成强调色、慢慢呼吸
  - 规则列表：每条一个拨动开关(`SwitchView`)，条件用 `describeCheckPlain` 写成人话，正则原文放悬停提示
  - 变量：每个一张卡片，第一排名字和「保留值」开关，第二排类型和值
  - 「管理」菜单里的「编辑 JSON…」：边改边检查(先读进一个临时的 AutomationStore 试)，有错红字标出来、「保存」变灰；
    JSON 格式错误换算成第几行第几列；指令台里找不到的指令只提醒，不挡着保存
  - 没有配置时显示说明和「加入示例」；配置文件读不进来时不显示「加入示例」，免得把原来那份盖掉
- 运行日志写进「终端」，用黄色 ⚙ 标记，跟收发记录按时间排在一起，看得出"发了什么、等到了什么"
- 没连接设备时不运行流程；设备断开时停止流程；重新连接时规则计数清零
- 设备发来的每一行先给 FlowRunner 再给 RuleEngine(连接顺序决定)，规则刚启动的流程不会把触发它的那一行当成回复
- 存在 `workspace.json` 的 `"automation"` 里：`{"manualSend": "ask", "rules": [...], "flows": [...]}`；
  读不进来(手改坏了、以后的新版本写的)就原样保留，保存时照写回去，原因写进终端
- 可视化编辑(第五阶段先做了这一项)：
  - 「流程 ＋」/ ⚙ 打开 `FlowDialog`：每一步一张卡片(`describeStep` 翻成中文)，↑ ↓ ⚙ ✕；
    判断步骤下面缩进两个分支，各有「＋ 添加步骤」，可以再嵌套
  - `StepDialog` 按步骤类型显示表单；`RuleDialog` 填规则；取值和条件都用 `MatchEditor`，带「试一下」
  - 表单拼成 JSON 交给引擎自己的 `fromJson` / `AutomationStore::load` 检查，界面不重复写校验；
    改的是副本，点「保存」整体换上，有问题窗口不关、红字显示
  - 流程、规则的编号自动取 `flow1`、`rule1`……，不在界面上改(规则和调用子流程按编号找)，名字随便改

### 7.1 方案(一套流程 + 规则)

场景多了(产线烧录、老化测试、调试……)，所有规则同时生效会互相误触发，所以分成方案：

- 「自动化」标签最上面的下拉框切换方案，「管理」菜单新建、改名、删除、导入、导出
- **同一时间只用一个方案，只有它的规则生效**；指令台、文件区不分方案，大家共用。
  文件区记的是电脑上的路径，属于这台电脑：方案导出不带、导入不动，流程按名字 / 标签找文件
- `ProfileStore`(`src/automation/profilestore.*`)存所有方案的快照；当前方案的内容还在
  `AutomationStore` 里，界面、规则引擎、执行引擎都不用改。切换时先把它存回当前方案，再换上目标方案的
- 切换会停掉正在运行的流程(`FlowRunner::setFlows` 换流程前先停)，运行中先问一下
- 方案的流程配置读不进来也会换过去，那份配置原样留着(跟启动时读布局文件一样)
- 存在 `workspace.json` 的 `"profiles"` 里：`{"current": "p1", "list": [{"id", "name", "automation"}]}`，
  文件区是外面的 `"files"`(所有方案共用)。以前每个方案各有一份 `"files"`，读的时候合成一份(`FileStore::mergeJson`)。
  老布局没有 `"profiles"`，只有 `"automation"`、`"files"` 时读成「默认」方案。保存时 `"automation"`
  也照写一份当前方案的，旧版本程序打开也有东西
- 导出文件：`{"velixProfile": 1, "name": "产线烧录", "automation": {...}}`(以前的带 `"files"`，导入时不看)。
  导入也认只有流程和规则的配置(「编辑 JSON」里那份)，这时用文件名当方案名。
  导入前先校验，有错不导入；重名在后面加 (2)；导入后换过去
- 文件区只记路径，拷到别的电脑多半找不到：「文件」标签顶上提示，「在文件夹里找…」按文件名一次对上；
  文件类型的变量卡片上标出找不到的文件

## 8. 手动发送和自动流程(已定)

流程运行时，终端 / 指令台 / 按钮控件也能发送，可能打乱流程。你选了两种都要，在「自动化」标签底部切换：

- **先提示**(默认，`"manualSend": "ask"`)：弹窗"流程「X」正在运行，手动发送「Y」可能打乱它。还要发送吗？"，
  勾「以后不再询问」就改成直接发送
- **直接发送**(`"allow"`)：不问

只管人手动发的(`MainWindow::sendManual`)，流程自己发的命令不受影响

## 9. 文件传输(第六阶段，已实现)

用户的板子按 `f` 后一直发 `C`，所以是 XMODEM 或 YMODEM，三种都做了，用的时候选。

- `FileTransfer` 基类(跟 `ProtocolParser` 一个思路)：`start(data, fileName)`、`feed(bytes)`、`cancel()`，
  要发的字节走 `sendRequested`，结果走 `finished(Success / Failed / Cancelled, message)`。不碰串口，用假接收方就能测
- `XmodemTransfer`：等 `C`(XMODEM 收到 NAK 就用累加和)；块 = 头 + 块号 + 反码 + 数据(补 0x1A) + CRC16；
  NAK 或超时(5 秒)重发，同一块 10 次失败就放弃并发两个 CAN；接收方连发两个 CAN 表示取消；
  1K 和 YMODEM 最后剩不到 128 字节用小块；YMODEM 先发第 0 块(文件名\0大小\0)，结尾 EOT(NAK 后再发)、空的第 0 块
- `RawTransfer`：定时器一块块发，块大小、间隔可设
- 文件区 `FileStore`：只记路径，发送前才读，重新编译覆盖后发的是新的
- 流程的 `transfer` 步骤：`FlowRunner` 发 `transferRequested` 后停下来等(`Waiting::Transfer`)，
  主窗口传完调 `transferFinished(ok, message)`；当场失败也能马上报回；流程停了，它发起的传输一起取消
- 「测试数据」发 `f` 进入假的升级模式(`SimulatedBootloader`)，收完打印文件名、大小、CRC32，不接板子也能跑通整个升级流程

## 10. 测试

- `extractor`、`condition`、`rule`、`flowvalidator` 都是纯计算，直接写单元测试
- `FlowRunner` 用一个"假设备"测：测试里收到它发出的命令，就按剧本回几行文字，
  覆盖正常流程、超时重试、子流程失败、停止、旧数据不误判
- 界面上用「测试数据」模拟设备回复，不接板子也能跑通整个流程

## 11. 开发顺序(对应需求文档第十一节)

| 阶段 | 内容 | 能看到的效果 |
|---|---|---|
| 1 | `\r` 换行；`extractor`、`condition` + 测试(✅ b1c5ab8、c2ac713) | 只有测试，界面不变 |
| 2 | `rule` + RuleEngine + 测试(✅) | 只有测试 |
| 3 | `FlowRunner`：send / wait / delay / if / log / return / call，超时重试，校验 + 测试(✅ f8cfcce) | 只有测试 |
| 4 | 存进 workspace.json；侧边栏「自动化」标签：列表、运行 / 停止、状态、编辑 JSON、日志；手动发送先提示 / 直接发送(✅) | **第一版能用** |
| 5 | 可视化编辑：流程、步骤、规则的表单，条件「试一下」(✅)；全局变量(✅)；`repeat`、`goto`、运行中改变量、notify(✅) | 不用手写 JSON |
| 6 | 文件传输：文件区、XMODEM / XMODEM-1K / YMODEM / 原样发送、终端发文件、流程的传输步骤(✅) | 能自动烧录 |
| 7 | 运行监视完善、异常恢复 | — |

做完 1~4 就满足需求文档第十二节的第一版验收标准(文件传输除外)。

## 12. 待你确认

1. 第一版的使用场景：给哪个设备、做什么(例子里的 "INV Flash CRC" 是哪块板子？)
2. 第 9 节：板子按 `f` 后一直发 `C`，是 XMODEM 还是 YMODEM 要上板试(三种都做了)
3. 排期：放在网页版(WebAssembly)、性能优化前面吗
