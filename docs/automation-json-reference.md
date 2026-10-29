# 自动化流程 JSON 格式参考

这份文档写给人看。要让 AI 写配置，点「格式说明」窗口里的「复制给 AI」：复制的是另一份英文精简版
([automation-ai-spec.md](automation-ai-spec.md)，加上字段的精确定义 [automation.schema.json](automation.schema.json))，
连同当前配置、文件区清单和填需求的地方。AI 写的配置贴回「编辑 JSON」有错时，点「复制错误给 AI」让它改。
生成好的 JSON 有两种用法：

- 「自动化」标签底部「编辑 JSON」，整份粘贴进去，有错会红字提示是哪一行、哪个字段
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
8. 流程失败(等待超时、子流程失败、`return` 失败)就停止，结果写在「自动化」标签和命令行里。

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
| `manualSend` | 流程运行时手动在命令行 / 按钮发送：`"ask"` 先弹窗确认(默认)，`"allow"` 直接发 |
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
- 变量名只能用字母、数字、下划线，不能以数字开头
- 流程和规则里**任何字符串**都可以写 `${变量名}`，运行前换成变量的值：条件的 `expected`、`send` 的 `data`、
  `log` / `return` 的 `message`、`transfer` 的 `file`、`extract` 的 `keyword` 等。可以和别的字拼在一起，比如 `"data": "SET ${N}"`
- 只换字符串：`timeoutMs`、`retries` 这类数字字段不能写变量
- 用到了没定义的变量，或者换完以后不合法(比如按数值比较，变量的值却不是数)，整份配置保存不了
- 界面上：「自动化」标签的「变量」里每个变量选类型「文本 / 文件 · 按标签 / 文件 · 按文件名」。文本是普通输入框；
  文件类型是下拉框，按文件区的文件夹分组列出标签或文件名，也可以打字搜索。
  编辑步骤、规则时：条件的目标值旁边「变量 ▾」选一个，那一格就变成「变量 X · 现在是 …」(✕ 退回手写)；
  发送内容、日志旁边的「变量 ▾」在光标处插入，可以跟别的字拼在一起。流程编辑窗口的卡片上，变量显示成变量名加现在的值

## 3. 流程

```json
{"id": "BootCheck", "name": "上电检查", "steps": [ ... ]}
```

| 字段 | 说明 |
|---|---|
| `id` | 编号，必填，不能重复。规则的 `startFlow`、`call` 的 `flow` 都按它找。用英文和数字 |
| `name` | 显示的名字，可以中文 |
| `steps` | 步骤列表 |

## 4. 步骤

每一步都有 `type`，可以加一个 `id` 当这一步的名字(只用来显示和看日志，比如 `"等菜单打完"`)。

### 4.1 `send` 发送

```json
{"type": "send", "data": "f", "lineEnding": ""}
{"type": "send", "data": "AT+VER?"}
{"type": "send", "data": "AA 55 01", "format": "hex"}
```

| 字段 | 说明 |
|---|---|
| `data` | 要发的内容 |
| `format` | `"hex"` 表示 `data` 是十六进制字节(`"AA 55 01"`、`"0xAA,0x55"` 都行)，原样发出；不写就是文本 |
| `lineEnding` | 文本末尾加什么，默认 `"\r\n"`。单个字母的菜单命令通常不要换行，写 `""`；也可以 `"\n"` |
| `command` | 指令台里指令的**编号**(不是名字)。AI 不知道编号，**请用 `data`，不要用 `command`** |

### 4.2 `wait` 等待设备的某一行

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
| `onTimeout` | `"fail"`(默认)：超时整个流程失败；`"continue"`：超时也接着走下一步 |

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

### 4.5 `log` 写一行日志

```json
{"type": "log", "message": "开始升级"}
```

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
{"type": "transfer", "file": "固件"}
{"type": "transfer", "file": "固件", "transfer": {"protocol": "xmodem1k"}, "onFail": "fail"}
```

| 字段 | 说明 |
|---|---|
| `file` | 文件区里文件的**名字或标签**(比如 `"固件"`、`"0x1234"`)，按 名字 → 标签 的顺序找；也可以写变量(比如 `"${FLASH_TARGET}"`，文件区里的固件按 CRC 打标签)。同一个标签只能打在一个文件上；有好几个文件同名时这一步失败。文件夹只用来整理，找文件时不看。文件本身由用户在「文件」标签里添加 |
| `fileBy` | 可以不写。`"tag"` 只按标签找，`"name"` 只按文件名找；不写时 `file` 是变量就照变量的设置，否则名字、标签都找 |
| `transfer` | 不写就用文件区里给这个文件设好的传输方式。写了就用这里的，见下表 |
| `onFail` | `"fail"`(默认)或 `"continue"` |

`transfer` 里的字段：

| 字段 | 说明 |
|---|---|
| `protocol` | `"ymodem"`(默认)、`"xmodem"`、`"xmodem1k"`、`"raw"`(原样分块发)。设备进入接收后一直发 `C` 的是 XMODEM / YMODEM 这类 |
| `handshakeTimeoutMs` | XMODEM / YMODEM 等接收方第一个 `C` 最多多久，默认 30000 |
| `chunkSize` | `raw` 每块多少字节，默认 256 |
| `intervalMs` | `raw` 块与块之间隔多久，默认 10 |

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

各种模式都可以加 `"caseSensitive": false`(只对 `after_keyword` 的关键字有用)。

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
按数值比时取到的不是数字，会在命令行提示「比较不了」。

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
| `extract` + `condition` | 跟第 5、6 节一样，对设备的每一行检查 |
| `trigger.mode` | `"every"` 每次满足都触发(默认)；`"once"` 只触发一次(重新连接设备后才会再触发)；`"count"` 累计满足 `n` 次触发一次；`"consecutive"` 连续 `n` 行都满足才触发 |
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

### 8.3 子流程 + 规则只触发一次 + 十六进制命令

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

「管理 → 导出」得到的文件多包了一层，带方案名字和文件区：

```json
{"velixProfile": 1, "name": "产线烧录", "automation": { ...第 2 节的整份配置... }, "files": [ ... ]}
```

`files` 里是文件区：文件(名字、电脑上的路径、标签、所在文件夹、传输方式)，前面还有文件夹条目
`{"type": "folder", "name": "主控/Flash"}`(子文件夹用 `/` 分隔，空文件夹也靠它保存下来)。
路径换了电脑多半不对，导入后到「文件」标签重新选。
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
