# 自动化流程 JSON 格式参考

这份文档写给人看。要让 AI 写配置，点「格式说明」窗口里的「复制给 AI」：复制的是另一份英文精简版
([automation-ai-spec.md](automation-ai-spec.md)，加上字段的精确定义 [automation.schema.json](automation.schema.json))，
连同当前配置、文件区清单和填需求的地方。AI 写的配置贴回「编辑 JSON」有错时，点「复制错误给 AI」让它改。
生成好的 JSON 有两种用法：

- 「自动化」标签顶部「管理 → 编辑 JSON…」，整份粘贴进去，有错会红字提示是哪一行、哪个字段
- 存成 `.json` 文件，「自动化」标签顶部「管理 → 导入…」，导入成一个新方案

新建的空方案打开「编辑 JSON」时，最上面带着那份英文精简版(每行前面加了 `//`)，可以把整个编辑框复制给 AI。

**注释**：「编辑 JSON」和导入时，**整行以 `//` 开头**的行当成注释忽略(说明就是这样放进去的)。
别的注释写法(行尾的 `//`、`/* */`)不认。保存后注释不会留下。

**给 AI 的要求**：只用本文列出的字段和取值，不要自己发明字段；需要注释就单独一行用 `//` 开头；
所有 `id` 不能重复；输出完整的一份配置(最外面是 `{ "flows": [...], "rules": [...] }`)。

---

## 1. 上位机怎么执行(写流程前必须看懂)

1. **设备发来的文字按行处理**：`\n`、`\r\n`、单独的 `\r` 都算一行结束。设备发了文字但一直不换行
   (比如 Bootloader 一直发 `C`、提示符 `> `)，停 100 ms 后也当成一行。
2. **规则(rules)** 检查设备发来的每一行，满足条件就启动一个流程。
3. **同一时间只跑一个流程**。流程运行期间，所有规则都被忽略(不排队、不补触发)。
   想"跳过某一次打印"，就让流程在那次打印期间还在运行(比如多等一步)。
4. **流程(flows)** 的步骤从上往下依次执行。
5. **`wait` 只看这一步开始之后新收到的行**，之前收到的行不算。触发规则的那一行也不会被流程的第一个 `wait` 当成回复。
6. **`if` 判断的是最近一次 `wait` 等到的那一行**，不是任意历史行。所以一般先 `wait` 等到某行，
   紧接着 `if` 用同样的 `extract` 判断这一行。流程里还没 `wait` 过就 `if`，取不到值。
7. **`return` 结束当前流程**。在子流程(被 `call` 调用的)里只结束子流程，回到调用它的地方继续。
8. 流程失败(等待超时、子流程失败、`return` 失败)就停止，结果写在「自动化」标签和终端里。
9. **`repeat` 循环、`goto` 跳转**只在同一个流程里：`goto` 能跳到同一串步骤里、或者外面几层的步骤(跳出 `if` 分支、跳出循环)，
   不能跳进别的分支、别的流程。一口气执行 10000 步都没碰到 `wait` / `delay` / 传输 / 等用户点继续，
   当成死循环，流程失败(防止界面卡死)，所以循环里要有等待或延时。
10. **运行中的变量**：`set` 步骤、`wait` 的 `saveAs` 会改变量。规则启动流程时还有两个内置的：
    `${TRIGGER_LINE}` 是触发的那一行(通道数值规则是「温度 = 85」这样)，`${TRIGGER_VALUE}` 是按规则的取值方式取到的值
    (通道数值规则就是那个数)；手动运行、连接后自动运行时它们是空的。
    用到这些变量的 `${名字}` 运行到那一步才换成当时的值；
    每次开始运行时从 `variables` 里的值(没写就是空的)重新开始。

## 2. 最外层

```json
{
  "manualSend": "ask",
  "variables": { ... },
  "flows": [ ... ],
  "rules": [ ... ]
}
```

| 字段 | 说明 |
|---|---|
| `manualSend` | 流程运行时手动在终端 / 按钮发送：`"ask"` 先弹窗确认(默认)，`"allow"` 直接发 |
| `onConnect` | 连接后自动运行：`{"flow": "流程 id", "delayMs": 500}`，连上下位机(串口、网络这些真连接；CSV 文件和录制回放不运行)后等 `delayMs` 毫秒运行这个流程，每次连接运行一次。不写就不自动运行 |
| `variables` | 变量，可以没有。见下面 2.1 |
| `flows` | 流程列表 |
| `rules` | 规则列表，可以没有(只手动点「运行」) |

### 2.1 变量 `variables`

几个地方要用同一个值时，定义成变量。变量有两种：

```json
"variables": {
  "BAUD_CMD": "SET 115200",
  "FLASH_TARGET": {"value": "0x1234", "fileBy": "tag"}
}
```

- **文本变量**(默认)：值就是一段文字，直接写字符串(写数字也行)。
- **绑定文件的变量**：写成对象，`fileBy` 是 `"tag"`(值是文件区的一个标签)或 `"name"`(值是一个文件名)。
  `transfer` 的 `file` 正好写成 `"${FLASH_TARGET}"` 时，就传它绑定的那个文件，而且只按标签 / 只按文件名找；
  在条件、发送这些地方用，代表的是它的值(比如 `0x1234`)。典型用法：目标 CRC 既要拿来判断，又决定传哪个固件
  (固件在文件区里打上 CRC 标签)。
- **区分大小写**：在流程编辑器中点击全局变量旁的齿轮，取消勾选「区分大小写」。代码视图可写 `var CRC = "d4e5" nocase`，JSON 保存为 `{"value":"d4e5","caseSensitive":false}`。
  这时用该变量做文本条件判断、按文件名或标签查找时会忽略大小写。拼接了变量时，整个匹配字符串忽略大小写。
  多个文件匹配时停止并报错。输入、发送和日志保留原文。省略此项时，条件自己的大小写选项和原有通配符规则继续生效。
- 变量名只能用字母、数字、下划线，不能以数字开头
- 流程和规则里**任何字符串**都可以写 `${变量名}`，运行前换成变量的值：条件的 `expected`、`send` 的 `data`、
  `log` / `return` 的 `message`、`transfer` 的 `file`、`extract` 的 `keyword` 等。可以和别的字拼在一起，比如 `"data": "SET ${N}"`
- 只换字符串：`timeoutMs`、`retries` 这类数字字段不能写变量
- 用到了没定义的变量，或者换完以后不合法(比如按数值比较，变量的值却不是数)，整份配置保存不了
- **保留值**：变量写成对象时加 `"static": true`(界面上变量第一排的「保留值」开关)：每次流程开始**不**回到这里的值，
  接着用上次的值；所有流程共用，`set` / `saveAs` 改了它就写回配置，程序重启也在。计数、跨流程的阶段用它；
  在界面上改它的值就是重置(比如计数清零)。工作台的滑条、数值输入、状态灯控件绑定的也是这种变量。
  例：`"COUNT": {"value": "0", "static": true}`
- **运行中会变的变量**：被 `set` 或 `wait` 的 `saveAs` 写的变量，不用在这里定义(定义了就是每次运行的初值)。
  它们在运行到那一步时才换值，所以发送内容、日志、条件的 `expected`、`transfer` 的 `file` 里可以用；
  按数值比较时变量的值不是数，算「不满足」，日志里写原因。规则里用的变量要在这里定义
- 界面上：「自动化」标签的「变量」里每个变量选类型「文本 / 文件 · 按标签 / 文件 · 按文件名」。文本是普通输入框；
  文件类型是下拉框，按文件区的文件夹分组列出标签或文件名，也可以打字搜索。
  编辑步骤、规则时：条件的目标值旁边「变量 ▾」选一个，那一格就变成「变量 X · 现在是 …」(✕ 退回手写)；
  发送内容、日志旁边的「变量 ▾」在光标处插入，可以跟别的字拼在一起。流程编辑窗口的卡片上，变量显示成变量名加现在的值

#### 在流程里设置运行参数

在「编辑流程 → 图形视图 → 全局变量」中新增变量，或点击已有变量旁的按钮编辑。候选值表达式留空时可直接输入。点击「插入接口」可在空白编辑器里生成示例，已有表达式时会在光标处插入调用。输入 `ctx.` 可补全。点「预览候选值」检查结果，保存流程后同一方案的其他流程也可使用。

文件区接口只读取已知元数据。文件对象包含 `id`、`name`、`folder`、`tags`。省略目录参数时查询整个文件区，传目录路径时只查该层，空字符串表示未分类。

- `ctx.files.folders()` 返回目录路径列表。
- `ctx.files.list(folder)` 返回文件对象数组。
- `ctx.files.tags(folder)` 按首次出现的顺序返回去重标签。
- `ctx.files.findByTag(tag, folder)` 返回所有精确匹配标签的文件对象，找不到时返回空数组。

- `ctx.files.currentFolder()` 返回文件区打开的目录，根目录返回空字符串。
- `ctx.files.selected()` 返回选中的文件对象数组。
- `ctx.files.folderInfo(path)` 返回 `name`、`path`、`parent` 和 `type`（普通 normal、关联本机 linked、在线 online），目录不存在时返回 null。
- `ctx.files.extensions(folder)` 返回带点的小写扩展名，去重并保留首次出现的顺序。

「插入接口」按模块分组，悬停可查看用法和示例。候选值表达式还可以读取下列信息，每次求值按需获取快照。

| 接口 | 结果 |
| --- | --- |
| `ctx.var(name, defaultValue)`、`ctx.vars()` | 变量不存在时使用默认值，省略时返回空字符串。后者返回全部变量的键值对象 |
| `ctx.channels.list()`、`ctx.channels.value(name)` | 通道的 index、name、unit、address、value、stale。按名称或数字索引查询时，缺失或过期返回 null |
| `ctx.serial.ports()` | 可用串口的 name、description |
| `ctx.connection.info()` | 当前连接的 kind、status、description |
| `ctx.modbus.registers()` | 已配置点位，包含 name、function、address（从零开始）、type |
| `ctx.commands.list()`、`ctx.flows.list()` | 快捷指令、当前方案已保存流程的 id 和 name |
| `ctx.profile.name()` | 当前方案名称 |
| `ctx.time.now()`、`ctx.system.platform()` | Unix 毫秒时间戳、系统内核名称（如 darwin、winnt、linux） |

例如给 `CRC_FOLDER` 填入 `return ctx.files.folders();`，然后让 `FLASH_TARGET` 只显示该目录下名称含 Flash 的文件标签。

```js
return ctx.files.list(ctx.var("CRC_FOLDER"))
  .filter(f => f.name.includes("Flash"))
  .flatMap(f => f.tags);
```

打开流程的「运行参数」，可添加需要在启动前填写的全局变量。
各流程独立配置启动前的提示、候选值和数字范围。选中的值会写回同名全局变量，成为下次的默认值。
在侧栏的全局变量值框里点击下拉箭头直接选择。多个流程为同一变量提供候选值时，下拉菜单按流程分组，文件区目录逐级展开。图形视图中点变量名可查看来源，点旁边的按钮可编辑表达式。
例如在「可选值」中填写下方 JavaScript，用「预览候选值」查看显示名称和实际保存的值。

```js
const root = ctx.var("CUSTOMER") + "/固件";
return ctx.files.folders()
  .filter(path => path === root || path.startsWith(root + "/"))
  .map(path => ({ label: path.slice(root.length + 1) || "固件根目录", value: path }));
```

表达式返回数组，成员可以是单独的值或 `{label, value}` 对象。通过 `ctx.var(name)` 读取变量，`ctx.checksumModels()` 读取校验模型名称。
运行前的同一张表单里修改其他变量时，候选值会重新计算。勾选「允许手动输入」可把候选值作为建议。
JSON 把配置放在流程的 `runInputs` 中，例如 `"runInputs": {"CRC_FOLDER": {"choicesFrom": "fileFolders"}}`。
`choicesScript` 保存代码，`allowCustom: true` 开启手输。流程代码视图例如：

```text
inputs {
    input CRC_FOLDER label "目标文件夹" choices_js "return ctx.files.folders();"
}
```

`runInputs: {}` 或 `inputs {}` 表示启动此流程时直接使用变量的现有值。旧流程缺少该字段时，继续使用原来的全局询问设置。
当一个流程通过 `call` 调用另一个流程时，沿用本次运行的全局变量值。

## 3. 流程

```json
{"id": "BootCheck", "name": "上电检查", "steps": [ ... ]}
```

| 字段 | 说明 |
|---|---|
| `id` | 编号，必填，不能重复。规则的 `startFlow`、`call` 的 `flow` 都按它找。用英文和数字 |
| `name` | 显示的名字，可以中文 |
| `runInputs` | 启动该流程前询问的全局变量及其填写规则 |
| `steps` | 步骤列表 |

## 4. 步骤

### `channelSend` 通道发送

先在侧边栏「通道」上右键「配置通道发送…」，选择通道、间隔和下位机报文模板并保存。流程使用同一份配置：

```json
{"type": "channelSend", "action": "start"}
{"type": "channelSend", "action": "once"}
{"type": "channelSend", "action": "stop"}
```

可以存好几套发送配置(不同通道、不同模板)，步骤里用 `"profile"` 选哪一套(配置窗口里选，JSON 里是配置的编号)，
不写就是默认那套：

```json
{"type": "channelSend", "action": "start", "profile": "<发送配置的编号>"}
```

`start` 启动定时发送，`once` 发送当前有效值一次，`stop` 停止。未连接、通道不存在或模板无效时步骤失败；由流程启动的发送在流程正常跑完后继续，直到 `stop` 步骤、手动停止、断开连接或发送出错；流程失败、超时或被手动停止时一起停掉(所以不用加延时撑着，一个只有 `start` 的流程就能开始发送)。连续发送只取新帧中的有效值，不反复发送旧值。模板里的 `{value}` 必填，`{name}` 可选，支持 `\\n`、`\\r`、`\\t`。当前只支持文本模板。

每一步都有 `type`，可以加一个 `id` 当这一步的名字(只用来显示和看日志，比如 `"等菜单打完"`)。

### 4.1 `send` 发送

```json
{"type": "send", "data": "f", "lineEnding": ""}
{"type": "send", "data": "AT+VER?"}
{"type": "send", "data": "AA 55 01", "format": "hex"}
{"type": "send", "data": "AA 55 01 ${SPEED:i16le*10}", "format": "hex"}
```

| 字段 | 说明 |
|---|---|
| `data` | 要发的内容 |
| `format` | `"hex"` 表示 `data` 是十六进制字节(`"AA 55 01"`、`"0xAA,0x55"` 都行)，原样发出；不写就是文本。十六进制里写 `${变量:类型}` 按变量现在的值编成字节：类型 `u8 i8 u16 i16 u32 i32 f32 f64`，多字节的加 `le`(低字节在前，不写就是它)或 `be`；后面可以接换算 `*10` `/10` `+40` `-40`；整数四舍五入，超出范围取边界值。变量的值不是数字时这一步失败。不带类型的 `${变量}` 照旧按文字换进去(变量里存 `"08 00"` 这种) |
| `lineEnding` | 文本末尾加什么，默认 `"\r\n"`。单个字母的菜单命令通常不要换行，写 `""`；也可以 `"\n"` |
| `command` | 指令台里指令的**编号**(不是名字)。AI 不知道编号，**请用 `data`，不要用 `command`** |

### 4.2 `wait` 等待设备的某一行(或几个字节)

简单写法：整行包含某段文字就算等到。

```json
{"type": "wait", "match": "EEPROM Upgrade", "timeoutMs": 2000}
```

完整写法：先从行里取值(`extract`，见第 5 节)，再判断(`condition`，见第 6 节)。

```json
{"type": "wait",
 "extract": {"mode": "after_keyword", "keyword": "INV Flash CRC", "position": 6, "length": 6},
 "condition": {"op": "exists"},
 "timeoutMs": 2000}
```

| 字段 | 说明 |
|---|---|
| `match` | 简单写法：整行包含这段文字(区分大小写)。写了它就不用 `extract` / `condition` |
| `extract` + `condition` | 完整写法 |
| `timeoutMs` | 最多等多久，默认 1000，必须大于 0 |
| `retries` | 超时后再等几次，默认 0 |
| `resend` | `true`：重试前把上一条 `send` 再发一遍(设备没收到命令时用) |
| `onTimeout` | `"fail"`(默认)：超时整个流程失败；`"continue"`：超时也接着走下一步；`"goto"`：跳到 `goto` 写的那一步 |
| `goto` | `onTimeout` 是 `"goto"` 时要跳到的步骤的 `id`(规则跟 `goto` 步骤一样，见 4.11) |
| `saveAs` | 等到以后，把按 `extract` 取出来的值(没写 `extract` 就是整行)存进这个变量，后面的步骤用 `${名字}` 取 |
| `bytes` | 按字节等，设备回的是二进制应答时用，写了就不要 `match` / `extract` / `condition`，见下面 |

**按字节等**：设备回的不是一行文字，是几个字节(Bootloader 的 ACK `79`、`AA 55` 开头的应答帧)。

```json
{"type": "wait", "bytes": "79 | 1F", "timeoutMs": 1000}
{"type": "if", "condition": {"op": "==", "expected": "79"}, "then": [...], "else": [...]}
{"type": "wait", "bytes": "AA 55 ${SPEED:i16le*10} ??", "timeoutMs": 1000}
```

- 十六进制字节，可以连着写(`AA55`)、带 `0x`、逗号隔开；`??` 是任意一个字节
- `|` 隔开几种，等到哪种都算
- `${变量:类型}`：按类型占几个字节、什么值都行，等到了把那几个字节解成数存进这个变量(类型写法跟发送的十六进制一样，换算倒着算：`i16le*10` 收到 1503 存 150.3)
- 拿设备发来的原始字节匹配，分几次收到也能拼上；只看这次等待开始以后收到的
- 等到的字节写成 `"AA 55 01 00"` 这样，当成"最近等到的一行"：后面的 `if` 拿它比，`saveAs` 存的也是它

### 4.3 `delay` 延时

```json
{"type": "delay", "ms": 500}
```

延时期间收到的行不算，后面的 `wait` 照样只看它开始之后的。

### 4.4 `if` 判断

判断**最近一次 `wait` 等到的那一行**，满足走 `then`，不满足走 `else`。两个分支里还能再放任何步骤(包括 `if`)。

```json
{"type": "if",
 "extract": {"mode": "after_keyword", "keyword": "INV Flash CRC", "position": 6, "length": 6},
 "condition": {"op": "!=", "expected": "0x1234", "compare": "number"},
 "then": [ {"type": "log", "message": "CRC 不对"} ],
 "else": [ {"type": "log", "message": "CRC 正确"} ]}
```

`if` 没有 `match` 简写，必须写 `extract` + `condition`。`then`、`else` 可以是空数组或者不写。

写了 `variable` 就判断**这个变量现在的值**，不看那一行(`extract` 照样能用，从变量的值里再取一段)：

```json
{"type": "if", "variable": "VERSION", "condition": {"op": "!=", "expected": "2.1"},
 "then": [{"type": "log", "message": "版本 ${VERSION} 不对"}]}
```

### 4.5 `log` 写一行日志

```json
{"type": "log", "message": "开始升级"}
{"type": "log", "message": "Flash CRC 正确(${FLASH_CRC})", "level": "success"}
```

`level` 可以不写(默认的自动化日志颜色)，写了就是这一行在终端里的颜色：`"success"` 绿、`"error"` 红、
`"warning"` 橙、`"blue"`、`"cyan"`、`"purple"`、`"pink"`、`"gray"`，或者 `"#rrggbb"` 自定义颜色。
预设的颜色跟着夜间 / 白天换深浅，自定义的两种模式都用同一个颜色。流程跑完那一行成功自动绿色、失败自动红色。

### 4.6 `return` 结束流程

```json
{"type": "return", "result": "success", "message": "升级完成"}
{"type": "return", "result": "fail", "message": "烧录后 CRC 还是不对"}
```

`result`：`"success"`(默认)或 `"fail"`。

### 4.7 `call` 调用子流程

```json
{"type": "call", "flow": "PingTest"}
{"type": "call", "flow": "PingTest", "onFail": "continue"}
```

| 字段 | 说明 |
|---|---|
| `flow` | 子流程的 `id`，必须存在；不能自己调自己、不能互相循环调用；最多嵌套 16 层 |
| `onFail` | `"fail"`(默认)：子流程失败整个流程失败；`"continue"`：接着走下一步 |

### 4.8 `transfer` 传文件

把「文件」标签里的文件传给设备(固件、配置)。

```json
{"type": "transfer", "file": "固件", "transfer": {"protocol": "ymodem"}}
{"type": "transfer", "file": "固件", "transfer": {"protocol": "xmodem1k", "handshakeTimeoutMs": 30000}, "onFail": "fail"}
```

| 字段 | 说明 |
|---|---|
| `file` | 文件区里文件的**名字或标签**(比如 `"固件"`、`"0x1234"`)，按 名字 → 标签 的顺序找；也可以写变量(比如 `"${FLASH_TARGET}"`，文件区里的固件按 CRC 打标签)。同一个标签只能打在一个文件上；有好几个文件同名时这一步失败。文件夹只用来整理，找文件时不看。文件本身由用户在「文件」标签里添加 |
| `fileBy` | 可以不写。`"tag"` 只按标签找，`"name"` 只按文件名找；不写时 `file` 是变量就照变量的设置，否则名字、标签都找 |
| `transfer` | 怎么传，见下表。**新写的流程都要写**：传输方式跟要烧的设备有关，不归文件管。老版本的配置没写时，用老版本在文件上设的(没有就是 YMODEM) |
| `onFail` | `"fail"`(默认)或 `"continue"` |

`transfer` 里的字段：

| 字段 | 说明 |
|---|---|
| `protocol` | `"ymodem"`(默认)、`"xmodem"`、`"xmodem1k"`、`"raw"`(原样分块发)、`"stm32isp"`(STM32 芯片自带的串口 Bootloader)、`"programmer"`(调用外部烧录工具，不走串口)。设备进入接收后一直发 `C` 的是 XMODEM / YMODEM 这类 |
| `handshakeTimeoutMs` | XMODEM / YMODEM 等接收方第一个 `C` 最多多久，`stm32isp` 等芯片回应同步最多多久，默认 30000 |
| `chunkSize` | `raw` 每块多少字节，默认 256 |
| `intervalMs` | `raw` 块与块之间隔多久，默认 10 |
| `address` | `stm32isp`、`programmer`：写到哪个地址，默认 `"0x08000000"`。`.hex`、`.elf` 文件自带地址，不用这个 |
| `erase` | `stm32isp`、`programmer`：先整片擦除，默认 `true` |
| `verify` | `stm32isp`、`programmer`：写完读回来比对，默认 `true` |
| `go` | `stm32isp`：写完从 `address` 开始运行；`programmer`：写完复位运行。默认 `true` |
| `tool` | `programmer`：`"jlink"`(默认)、`"stlink"`(STM32CubeProgrammer)、`"openocd"`、`"dfu"`(dfu-util)、`"custom"`(自己写命令) |
| `program` | `programmer`：工具的路径，不写就在常见安装位置和 PATH 里找 |
| `device` | `programmer`：J-Link 填芯片名(比如 `"STM32F407VG"`)，OpenOCD 填 target 配置(比如 `"target/stm32f4x.cfg"`)，DFU 填 `"VID:PID"`(可以不写) |
| `interface` | `programmer`：J-Link 填 `"SWD"`(默认)或 `"JTAG"`，OpenOCD 填 interface 配置(比如 `"interface/stlink.cfg"`) |
| `speedKHz` | `programmer`：J-Link、ST-Link 的下载速度，默认 4000 |
| `arguments` | `programmer` 的 `custom`：命令行参数，`${file}` 换成固件文件、`${address}` 换成地址 |

`stm32isp` 要先让芯片进 Bootloader(BOOT0 拉高后复位)，串口设成偶校验 8E1。`programmer` 不需要连接设备：

```json
{"type": "transfer", "file": "固件", "transfer": {"protocol": "stm32isp", "address": "0x08000000"}}
{"type": "transfer", "file": "固件", "transfer": {"protocol": "programmer", "tool": "jlink", "device": "STM32F407VG"}}
```

### 4.9 `sound` 提示音

放一个提示音，比如流程完成、出错时提醒在旁边干别的事的人。**流程不等声音放完**，马上走下一步。

```json
{"type": "sound"}
{"type": "sound", "sound": "error", "durationMs": 5000}
{"type": "sound", "sound": "我的铃声.mp3"}
```

| 字段 | 说明 |
|---|---|
| `sound` | 内置的：`"done"`(完成，默认)、`"error"`(出错)、`"notice"`(提醒)、`"alarm"`(警报)、`"chime"`(铃声)；或者在步骤编辑窗口里导入的声音文件名(比如 `"我的铃声.mp3"`)。导入的文件复制在程序的数据文件夹里，导出配置时不带，换电脑要重新导入；找不到文件时退回系统的"嘀"一声，运行日志里记一笔 |
| `durationMs` | `0`(默认)：放一遍；大于 0：循环放这么久再停(毫秒，最多 600000 = 10 分钟) |

常见用法：流程最后、`return` 前面放一个 `done`；失败的分支里放 `error`。

### 4.10 `repeat` 循环

把 `steps` 里的步骤执行 `times` 遍，或者执行到 `until` 满足为止(两个都写就是哪个先到算哪个)。

```json
{"type": "repeat", "times": 10, "steps": [ ... ]}
{"type": "repeat", "until": {"condition": {"op": "contains", "expected": "READY"}}, "steps": [ ... ]}
```

| 字段 | 说明 |
|---|---|
| `times` | 执行几遍，1 ~ 100000；`0` 或不写表示不限次数，这时必须有 `until` |
| `until` | 每执行完一遍判断一次，满足就结束循环。写法跟 `if` 一样：`extract` + `condition`，判断的是最近一次 `wait` 等到的那一行；写了 `variable` 就判断那个变量 |
| `steps` | 循环里的步骤，可以再放任何步骤(包括 `repeat`、`if`) |

运行日志里记「第 3/10 遍」。循环里一定要有 `wait` 或 `delay`，不然执行太快会被当成死循环停掉(见第 1 节)。
想提前结束循环：在 `if` 里 `goto` 到循环后面的一步。

### 4.11 `goto` 跳转

跳到 `id` 是 `target` 的那一步，从那一步接着执行。

```json
{"type": "goto", "target": "重新询问"}
```

- 只能跳到**同一串步骤**里、或者**外面几层**的步骤(比如从 `if` 分支里跳回流程前面、从循环里跳到循环后面)。
  不能跳进别的 `if` 分支或循环里面，也不能跳到别的流程。保存时会检查
- 跳出循环就是结束循环；在循环里跳到循环里的另一步，循环次数不变
- 往回跳、中间又没有等待，会被当成死循环停掉

`wait` 的 `"onTimeout": "goto"` 也是同样的跳法：等不到就跳过去(比如跳回发送那一步重来，或者跳过这块板子)。

### 4.12 `set` 设变量

运行中给变量赋值，后面的步骤用 `${名字}` 取到新值。

```json
{"type": "set", "name": "RESULT", "value": "通过"}
{"type": "set", "name": "TAG", "value": "fw-${VERSION}"}
```

| 字段 | 说明 |
|---|---|
| `name` | 变量名(字母、数字、下划线，不以数字开头)。可以是 `variables` 里定义过的，那个值就是每次运行的初值 |
| `value` | 新的值，可以带别的变量。不写 `calc` 时不会做加减运算：`"${N}+1"` 得到的是文字 `5+1` |
| `calc` | `true`：`value` 当成算式(JavaScript)算出结果再存。变量名直接写，`ch("温度")` 是通道最新的有效值(读不到是 NaN)；变量的值像数时当数算 |

算式的例子：

```json
{"type": "set", "name": "N", "value": "N + 1", "calc": true}
{"type": "set", "name": "AVG", "value": "(A + B) / 2", "calc": true}
{"type": "set", "name": "HOT", "value": "ch(\"温度\") > 80 && ch(\"电流\") < 10", "calc": true}
{"type": "set", "name": "TAG", "value": "\"fw-\" + VERSION", "calc": true}
```

结果是数就存数(整数不带 `.0`)，比较的结果存 `true` / `false`，后面的 `if` 用 `"op": "==", "expected": "true"` 判断。
算式写错、或者执行超过 100 ms，流程失败并说明原因。function 里用 `ctx.var("名字")` 也能读到这些变量(见 function 的说明)。

### 4.13 `notify` 弹出提示

在屏幕上弹一个提示框，比如提醒操作员换板子。

```json
{"type": "notify", "message": "测完了，请换下一块板子"}
{"type": "notify", "message": "插上板子后点「继续」", "wait": true}
```

| 字段 | 说明 |
|---|---|
| `message` | 提示的内容，必填，可以带变量 |
| `wait` | `false`(默认)：弹出来流程就接着走；`true`：流程停在这里，用户点「继续」才往下走，点「停止流程」或关掉提示框就取消整个流程 |

提示框不挡住主窗口，流程停在这里等用户时，设备发来的数据照常显示。

## 5. 取值 `extract`

从一行文字里取出要判断的那部分。`mode` 不写就是整行。

| `mode` | 字段 | 取到什么 |
|---|---|---|
| `"whole_line"` | 无 | 整行 |
| `"after_keyword"` | `keyword`；`position` + `length` | 关键字后面的内容，见下面 |
| `"split"` | `delimiter`、`index` | 按分隔符切开，取第 `index` 段(从 0 数，负数从后往前，-1 是最后一段)，去掉两边空格 |
| `"fixed"` | `offset`、`length` | 从整行第 `offset` 个字符(从 0 数)起取 `length` 个，`-1` 取到行尾 |
| `"regex"` | `pattern` | 正则匹配；有括号分组取第 1 组，没有取整个匹配。JSON 里反斜杠要写两个：`"(\\d+)"` |
| `"json"` | `path` | 这一行是 JSON 时按路径取值，比如 `"inv.crc"`、`"list.0"` |
| `"channel"` | `channel` | **不看文字行**，取某个通道(设备通道或 function 输出，按通道列表里的名字)的数值，见下面 |

各种模式都可以加 `"caseSensitive": false`(只对 `after_keyword` 的关键字有用)。

**通道数值 `channel`**：温度这类数据只作为波形通道进来(没有 `TEMP: 85` 这样的文字行)时用它判断。
`{"mode": "channel", "channel": "温度"}` 配 `{"op": "gt", "expected": "80"}` 就是「温度 > 80」。

- 规则、`wait`：**每来一帧数据检查一次**(设备帧和 function 输出都算好以后)，不看文字行。
  这一帧这个通道没有有效值(通道还没有、值是空的)跟这条规则无关：不算满足，也不打断「连续」。
  规则的 `consecutive` 数的是连续多少帧满足，比如 `"n": 10` 是连续 10 帧温度都超过
- `if`、`repeat` 的 `until`：看这个通道**最新的有效值**
- `wait` 的 `saveAs` 存的是等到的那个数值
- 通道名改了要跟着改；有多个同名通道时取通道列表里最前面的那个。CSV 文件模式下不触发规则

**`after_keyword` 推荐写法：按位置取**。关键字后面的第 1 个字符是第 1 位，**空格、冒号都算一位，原样数**：

```
INV Flash CRC    :0xb76a
             ^^^^^^^^^^^
             1234567890…    关键字后第 1~4 位是空格，第 5 位是冒号，第 6 位起是 0xb76a
```

所以取 `0xb76a` 写 `{"mode": "after_keyword", "keyword": "INV Flash CRC", "position": 6, "length": 6}`。
`length` 写 `-1` 取到行尾。**请让用户提供设备打印的原样文字(空格数要对)，再数位置。**

不写 `position`(或写 0)是旧写法：自动跳过关键字后面的空格和一个 `:` / `=` / `：`，取剩下的全部(也可以写 `delimiter` 指定跳过什么)。

## 6. 条件 `condition`

| `op` | 意思 | 要 `expected` 吗 |
|---|---|---|
| `"=="` / `"!="` | 等于 / 不等于 | 要 |
| `"contains"` / `"not_contains"` | 包含 / 不包含 | 要 |
| `">"` `"<"` `">="` `"<="` | 大小比较 | 要 |
| `"exists"` / `"not_exists"` | 取到了值 / 没取到(比如关键字不在这一行) | 不要 |
| `"regex"` | 取到的值匹配正则 `expected` | 要 |

| 字段 | 说明 |
|---|---|
| `expected` | 目标值，字符串或数字都行 |
| `compare` | `"number"` 按数值比，`"text"` 按文字比。不写时：大小比较按数值，其余按文字 |
| `caseSensitive` | `false` 不区分大小写(按文字比时) |

**数值**可以是十进制(`1.5`、`-3`、`1e3`)、十六进制(`0x1234`)、二进制(`0b1010`)。
比较 CRC、版本号这类十六进制值时写 `"compare": "number"`，`0x1234` 和 `0X1234` 才算相等。
按数值比时取到的不是数字，会在终端提示「比较不了」。

## 7. 规则

```json
{
  "id": "OnBoot",
  "name": "板子启动时做上电检查",
  "enabled": true,
  "extract": {"mode": "whole_line"},
  "condition": {"op": "contains", "expected": "Inverter Driver"},
  "trigger": {"mode": "every", "delayMs": 0},
  "startFlow": "BootCheck"
}
```

| 字段 | 说明 |
|---|---|
| `id` | 编号，必填，不能重复 |
| `name` | 显示的名字 |
| `enabled` | 默认 `true` |
| `extract` + `condition` | 跟第 5、6 节一样，对设备的每一行检查；取值方式是 `channel` 时改成每来一帧检查一次 |
| `trigger.mode` | `"every"` 每次满足都触发(默认)；`"once"` 只触发一次(重新连接设备后才会再触发)；`"count"` 累计满足 `n` 次触发一次；`"consecutive"` 连续 `n` 行都满足才触发；`"rising"` **从不满足变成满足时触发一次**，一直满足不再触发，不满足了以后再满足才又触发(`n` 是连续几次满足才算满足，防毛刺；有流程在跑时这次先不算，流程结束后还满足就触发)。超温报警用它 |
| `trigger.n` | `count` / `consecutive` 用的次数 |
| `trigger.once` | `true`：触发过一次后就不再触发(跟上面的模式可以一起用) |
| `trigger.delayMs` | 满足后等多久再启动流程，默认 0 |
| `startFlow` | 要启动的流程 `id`，必须存在 |

## 8. 完整例子

下面带 `velix` 标记的代码块都是完整配置，单元测试会逐个读一遍，保证能用。

### 8.1 上电检查 CRC，不对就烧录(实际在用的)

设备每次上电打印：

```
Inverter Driver
INV Bootloader   :v4.1
INV HW           :v08020001(Nof)
INV Flash CRC    :0xb76a
INV EEPROM CRC   :0x9999
1.Normal               (n)
2.INV Flash Upgrade    (f)
3.EEPROM Upgrade       (e)
```

需求：Flash CRC 不是 0x1234 就发 `f`、用 XMODEM-1K 传 Flash 固件；EEPROM CRC 不是 0xc722 就发 `e`、传 EEPROM 数据；
烧完后板子会刷新打印一次，这次不理会，下一次打印再检查；两个都对什么都不发。

目标 CRC 写成变量：文件区里的固件按 CRC 打标签(「0x1234」「0xc722」)，`transfer` 的 `file` 也写同一个变量；
变量设成 `"fileBy": "tag"`，只按标签找，文件名随便起。
换一版固件时，把新文件加进文件区、打上它的 CRC 标签，再把变量改成这个 CRC，判断和要传的文件就一起换了。

```json velix
{
  "manualSend": "ask",
  "variables": {
    "FLASH_TARGET": {"value": "0x1234", "fileBy": "tag"},
    "EEPROM_TARGET": {"value": "0xc722", "fileBy": "tag"}
  },
  "flows": [
    {
      "id": "BootCheck",
      "name": "上电检查",
      "steps": [
        {"type": "wait", "id": "等 Flash CRC",
         "extract": {"mode": "after_keyword", "keyword": "INV Flash CRC", "position": 6, "length": 6},
         "condition": {"op": "exists"}, "timeoutMs": 2000},
        {"type": "if",
         "extract": {"mode": "after_keyword", "keyword": "INV Flash CRC", "position": 6, "length": 6},
         "condition": {"op": "!=", "expected": "${FLASH_TARGET}", "compare": "number"},
         "then": [
           {"type": "log", "message": "Flash CRC 不对，升级 Flash"},
           {"type": "wait", "id": "等菜单打完", "match": "EEPROM Upgrade", "timeoutMs": 2000},
           {"type": "send", "data": "f", "lineEnding": ""},
           {"type": "transfer", "id": "传 Flash 固件", "file": "${FLASH_TARGET}", "transfer": {"protocol": "xmodem1k"}},
           {"type": "wait", "id": "等烧完后刷新的 Flash CRC",
            "extract": {"mode": "after_keyword", "keyword": "INV Flash CRC", "position": 6, "length": 6},
            "condition": {"op": "exists"}, "timeoutMs": 15000},
           {"type": "if",
            "extract": {"mode": "after_keyword", "keyword": "INV Flash CRC", "position": 6, "length": 6},
            "condition": {"op": "!=", "expected": "${FLASH_TARGET}", "compare": "number"},
            "then": [
              {"type": "return", "result": "fail", "message": "烧完后 Flash CRC 还是不对，烧录没成功"}
            ]},
           {"type": "wait", "id": "刷新的菜单打完(不响应)", "match": "EEPROM Upgrade", "timeoutMs": 2000},
           {"type": "return", "result": "success", "message": "Flash 升级完成，CRC 已正确"}
         ],
         "else": [
           {"type": "log", "message": "Flash CRC 正确"}
         ]},
        {"type": "wait", "id": "等 EEPROM CRC",
         "extract": {"mode": "after_keyword", "keyword": "INV EEPROM CRC", "position": 5, "length": 6},
         "condition": {"op": "exists"}, "timeoutMs": 2000},
        {"type": "if",
         "extract": {"mode": "after_keyword", "keyword": "INV EEPROM CRC", "position": 5, "length": 6},
         "condition": {"op": "!=", "expected": "${EEPROM_TARGET}", "compare": "number"},
         "then": [
           {"type": "log", "message": "EEPROM CRC 不对，升级 EEPROM"},
           {"type": "wait", "id": "等菜单打完", "match": "EEPROM Upgrade", "timeoutMs": 2000},
           {"type": "send", "data": "e", "lineEnding": ""},
           {"type": "transfer", "id": "传 EEPROM 数据", "file": "${EEPROM_TARGET}", "transfer": {"protocol": "xmodem1k"}},
           {"type": "wait", "id": "等烧完后刷新的 EEPROM CRC",
            "extract": {"mode": "after_keyword", "keyword": "INV EEPROM CRC", "position": 5, "length": 6},
            "condition": {"op": "exists"}, "timeoutMs": 15000},
           {"type": "if",
            "extract": {"mode": "after_keyword", "keyword": "INV EEPROM CRC", "position": 5, "length": 6},
            "condition": {"op": "!=", "expected": "${EEPROM_TARGET}", "compare": "number"},
            "then": [
              {"type": "return", "result": "fail", "message": "烧完后 EEPROM CRC 还是不对，烧录没成功"}
            ]},
           {"type": "wait", "id": "刷新的菜单打完(不响应)", "match": "EEPROM Upgrade", "timeoutMs": 2000},
           {"type": "return", "result": "success", "message": "EEPROM 升级完成，CRC 已正确"}
         ],
         "else": [
           {"type": "log", "message": "两个 CRC 都正确，不用升级"}
         ]}
      ]
    }
  ],
  "rules": [
    {
      "id": "OnBoot",
      "name": "板子启动时做上电检查",
      "enabled": true,
      "extract": {"mode": "whole_line"},
      "condition": {"op": "contains", "expected": "Inverter Driver"},
      "trigger": {"mode": "every"},
      "startFlow": "BootCheck"
    }
  ]
}
```

要点：
- 目标 CRC 只在 `variables` 里写一次，条件的 `expected` 和要传的 `file` 都用 `${...}`
- 规则在第一行 `Inverter Driver` 就启动流程；流程里先 `wait` 等 CRC 那一行，再 `if` 判断
- 发命令之前先等菜单最后一行 `EEPROM Upgrade`，不在设备打印到一半时发
- 烧完后流程不马上结束，继续等刷新打印的 CRC 和菜单：这段时间流程在运行，规则被忽略，刷新的那次打印就不会再触发
- 烧完后检查刷新出来的 CRC，还不对就 `return` 失败

### 8.2 发命令、等回复，没回复重发，取数值判断

需求：发 `AT+TEMP?`，设备回 `TEMP=36.5`；没回复最多重发 2 次；温度超过 60 就报失败。

```json velix
{
  "flows": [
    {
      "id": "CheckTemp",
      "name": "检查温度",
      "steps": [
        {"type": "send", "data": "AT+TEMP?"},
        {"type": "wait", "id": "等温度",
         "extract": {"mode": "after_keyword", "keyword": "TEMP="},
         "condition": {"op": "exists"},
         "timeoutMs": 1000, "retries": 2, "resend": true},
        {"type": "if",
         "extract": {"mode": "after_keyword", "keyword": "TEMP="},
         "condition": {"op": ">", "expected": 60},
         "then": [{"type": "return", "result": "fail", "message": "温度过高"}],
         "else": [{"type": "log", "message": "温度正常"}]}
      ]
    }
  ]
}
```

这里关键字 `TEMP=` 后面直接是数值，用旧写法(不写 `position`)取到行尾就行。

### 8.3 批量测试：循环、等用户确认、存变量、跳转

需求：一共测 20 块板子。每块插上后操作员点「继续」；读版本号存下来，版本不对就跳过这块；
发自检命令，5 秒内没回 `PASS` 也跳过这块；全部测完弹个提示。

```json velix
{
  "flows": [
    {
      "id": "BatchTest",
      "name": "批量测试",
      "steps": [
        {"type": "repeat", "times": 20, "steps": [
          {"type": "notify", "message": "插上下一块板子，然后点「继续」", "wait": true},
          {"type": "send", "data": "VER?"},
          {"type": "wait", "id": "读版本",
           "extract": {"mode": "after_keyword", "keyword": "VER=", "position": 1},
           "condition": {"op": "exists"}, "timeoutMs": 1000, "retries": 2, "resend": true,
           "saveAs": "VERSION"},
          {"type": "if", "variable": "VERSION", "condition": {"op": "!=", "expected": "2.1"},
           "then": [
             {"type": "log", "message": "版本 ${VERSION} 不对，跳过这块"},
             {"type": "goto", "target": "下一块"}
           ]},
          {"type": "send", "data": "SELFTEST"},
          {"type": "wait", "match": "PASS", "timeoutMs": 5000, "onTimeout": "goto", "goto": "下一块"},
          {"type": "set", "name": "LAST_OK", "value": "版本 ${VERSION}"},
          {"type": "log", "message": "合格(${LAST_OK})"},
          {"type": "log", "id": "下一块", "message": "这块测完了"}
        ]},
        {"type": "notify", "message": "20 块都测完了"},
        {"type": "sound", "sound": "done"}
      ]
    }
  ]
}
```

- `goto` 的目标「下一块」在循环里面、跟 `if` 同一层的外面，所以从 `then` 分支里能跳过去；跳过去后这一遍就走完了，接着下一遍
- 自检超时用 `"onTimeout": "goto"`：不让整个流程失败，只跳过这一块
- `LAST_OK` 没在 `variables` 里定义：被 `set` 写的变量会自动当成运行中的变量，开始时是空的

### 8.4 子流程 + 规则只触发一次 + 十六进制命令

需求：设备打印 `READY` 后等 500 ms，发十六进制握手帧 `AA 55 01 00`，等回复包含 `ACK`；
握手做成子流程，主流程调用它，失败了也继续记一条日志。只在连上设备后第一次 `READY` 时执行。

```json velix
{
  "flows": [
    {
      "id": "Handshake",
      "name": "握手",
      "steps": [
        {"type": "send", "data": "AA 55 01 00", "format": "hex"},
        {"type": "wait", "match": "ACK", "timeoutMs": 500, "retries": 3, "resend": true}
      ]
    },
    {
      "id": "Startup",
      "name": "启动后初始化",
      "steps": [
        {"type": "call", "flow": "Handshake", "onFail": "continue"},
        {"type": "log", "message": "初始化结束"}
      ]
    }
  ],
  "rules": [
    {
      "id": "OnReady",
      "name": "设备就绪后初始化一次",
      "extract": {"mode": "whole_line"},
      "condition": {"op": "contains", "expected": "READY"},
      "trigger": {"mode": "once", "delayMs": 500},
      "startFlow": "Startup"
    }
  ]
}
```

## 9. 方案文件(导入 / 导出用)

「管理 → 导出」得到的文件多包了一层，带方案名字：

```json
{"velixProfile": 1, "name": "产线烧录", "automation": { ...第 2 节的整份配置... }}
```

方案不带文件：文件区记的是电脑上的路径，属于那台电脑，所有方案共用。流程按名字 / 标签找文件，
在每台电脑上各自把文件加进文件区、打好标签。以前的版本导出的方案带着 `"files"`，导入时不看。
AI 生成时只要写第 2 节那种配置就行，导入也认。

## 10. 给 AI 的提问模板

```
下面是 Velix 上位机自动化流程的 JSON 格式说明(整份附在后面)。请按说明写一份完整配置。

设备打印的原样文字(注意空格不要改)：
<粘贴设备的输出>

我要做的事：
<比如：收到 xxx 后检查 yyy，不对就发 zzz 并传文件「固件」……>

文件区里的文件名字：<比如：固件、EEPROM>

要求：只用说明里有的字段；注释只能单独一行用 // 开头；after_keyword 按位置取值时，空格和冒号都算一位，帮我数清楚。
```
