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
├── transfer.*         (第六阶段)文件传输接口 + 各协议实现
└── automationstore.*  所有规则和流程，存取 JSON，发 changed 信号

src/ui/
├── flowpanel.*        侧边栏第 4 个标签「流程」：流程列表、运行 / 停止、当前步骤和状态
└── flowlogview.*      运行日志(或者直接写进命令行，加一个 ⚙ 标记，见第 7 节)
```

需求文档里的模块和这里的对应关系：

| 需求文档 | 这里 |
|---|---|
| SerialManager | 现有的 `DataSource` / `SerialSource` |
| ReceiveBuffer | 现有的 `StreamDecoder` + `TextLineParser`(补上单独 `\r` 换行) |
| ProtocolParser | 现有接口；JSON / 分隔符解析放进 `extractor`，二进制协议跟 Issue #2 第四阶段"自定义协议"合并 |
| RuleEngine | `rule.*` |
| FlowEngine + ActionExecutor | `flowrunner.*`(动作是状态机里的步骤，不单独成类) |
| TransferManager | `transfer.*` |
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
- 文件传输期间要拿原始字节而不是"行"：传输步骤运行时，`DataSource` 的字节改送给传输模块，
  传输结束再交回解码器(第六阶段再细化)

## 4. 字段提取和条件判断

### 4.1 提取方式(extractor)

| `mode` | 参数 | 例子：`INV Flash CRC :0xb76a` |
|---|---|---|
| `after_keyword` | `keyword`，可选 `delimiter`(默认 `:` 和 `=`) | keyword=`INV Flash CRC` → `0xb76a` |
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

### 4.3 变量

提取出来的值可以存成变量(`saveAs: "flashCrc"`)，后面的步骤用 `${flashCrc}` 引用，
比如写日志、拼进发送内容。文件路径也是变量(`${firmwarePath}`)，运行前在界面上选。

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
| `log` | 写日志 | `message` |
| `return` | 结束当前流程并返回结果 | `result`：`success` / `fail`，可带 `message` |

每一步都可以写 `id`，日志和当前位置里显示它(「设备升级 › Flash 升级 › 等待握手」)。

后面再做(第五、六阶段)：

| `type` | 作用 | 参数 |
|---|---|---|
| `notify` | 弹出提示 | `message` |
| `repeat` | 循环 | `times` 或 `until`(条件)，`steps` |
| `transfer` | 文件传输 | `protocol`、`file` |
| 变量 | `wait` 加 `saveAs`，后面用 `${名字}`；`if` 可以判断变量 | — |
| `goto` | `onTimeout: "goto:<步骤id>"` 跳到同一层的某一步 | — |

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
- `goto` 只能跳到同一层里存在的步骤

## 7. 界面(第一版的最小做法)

- 侧边栏加第 4 个标签 **「流程」**：
  - 流程列表：每个流程一行，右边「运行」；运行中变成「停止」
  - 规则列表：启用开关
  - 状态区：当前流程、当前步骤(`DeviceUpgrade › FlashUpgrade › 等待握手`)、重试第几次、剩余超时
  - 「编辑 JSON」：打开一个文本框，保存时校验，有错就标出来不让保存
- 运行日志写进「命令行」，用 ⚙ 标记，跟收发记录按时间排在一起，看得出"发了什么、等到了什么"
- 树形的可视化编辑器放到第四阶段以后

## 8. 手动发送和自动流程(需要你决定)

流程运行时，命令行 / 指令台 / 按钮控件也能发送，可能打乱流程。可选的策略：

1. **提示后允许**(建议)：弹出"自动流程正在运行，手动发送可能打乱它，仍要发送吗？"
2. 直接禁止，按钮变灰
3. 不管

## 9. 文件传输(第六阶段)

- 接口 `TransferProtocol`(跟 `ProtocolParser` 一个思路)，每种协议一个子类：
  分块原样发送、XMODEM(128 / 1K、CRC)、YMODEM……按你的设备需要的先做
- 传输期间直接拿原始字节，进度、ACK/NAK、超时重传都在协议类里，结果返回给流程
- **需要你提供**：设备 Bootloader 的协议文档，或者抓一段实际通信的数据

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
| 4 | 存进 workspace.json；侧边栏「流程」标签：列表、运行 / 停止、状态、编辑 JSON、日志 | **第一版能用** |
| 5 | `repeat`、`goto`、变量、notify；树形编辑器 | 不用手写 JSON |
| 6 | 文件传输 | 能自动烧录 |
| 7 | 运行监视完善、异常恢复 | — |

做完 1~4 就满足需求文档第十二节的第一版验收标准(文件传输除外)。

## 12. 待你确认

1. 第一版的使用场景：给哪个设备、做什么(例子里的 "INV Flash CRC" 是哪块板子？)
2. 第 8 节：手动发送冲突用哪种策略
3. 第 9 节：Bootloader 用什么传输协议
4. 排期：放在网页版(WebAssembly)、性能优化前面吗
