# 自定义协议（表单）格式说明

设备发过来的字节流，除了 JustFloat、FireWater、普通文字行这些内置格式，还可以用一份 **JSON 定义**
描述它长什么样：帧头是什么、多长、每个通道在哪个位置、怎么缩放、怎么校验。

这份说明对应代码里的 `CustomProtocolDefinition` 和 `CustomProtocolParser`
（`src/comm/customprotocol.*`），解析器已经能用，单元测试在 `tests/tst_protocol.cpp`。

> 现在可以直接用了：**设置 → 自定义协议…**，左边选协议，右边用表单填；保存后协议会出现在工具栏的「协议」
> 下拉框里，选它再连接设备就行。「解析测试」里可以粘设备实际发的字节，直接看解析结果。
> 表单描述不了的格式，新建协议时格式选「JavaScript 函数」，见下面「JavaScript 函数格式」。自动识别还没有。

## 一帧是怎么拆的

```
帧头 header
  ↓
长度（固定，或者从帧里某个字段读）
  ↓
字段 1、字段 2……（偏移 + 类型 + 字节序 + 缩放）
  ↓
校验（可选）
  ↓
帧尾 tail（可选）
```

`CustomProtocolParser::probe()` 先判断"开头这段像不像我的帧、整帧多长"，`take()` 再真正解析；
半截帧、坏校验、帧尾不对的情况都在 `probe()` / `take()` 里处理，交给 `StreamDecoder` 重试或跳过。

## 顶层字段

| 键 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `version` | 整数 | 否 | 定义格式版本，现在固定写 `1` |
| `name` | 字符串 | 是 | 协议名，不能为空 |
| `header` | 字符串 | 否 | 帧头，十六进制，比如 `"AA 55"`；不写表示没有帧头 |
| `tail` | 字符串 | 否 | 帧尾，十六进制；不写表示没有帧尾 |
| `length` | 对象 | 是 | 帧长怎么算，见下面 |
| `fields` | 数组 | 是 | 至少一个字段 |
| `checksum` | 对象 | 否 | 校验；不写或 `{"type":"none"}` 表示不校验 |
| `match` | 对象 | 否 | 波形帧怎么认：`{"offset": 2, "bytes": "01"}`(第几个字节起等于什么)。写了的话，哪种帧都对不上的不要；见「静态帧」 |
| `staticFrames` | 数组 | 否 | 静态帧(变了才发的值单独一种帧)，见下面 |
| `descriptors` | 对象 | 否 | 说明行(`#CH` / `#DT` / `#ID` / `#VAL`)的写法，三种格式都管，见「说明行」 |
| `notes` | 字符串 | 否 | 备注，导出 / 界面上显示 |

十六进制可以写 `AA 55`、`AA55`、`0xAA, 0x55`，大小写都行。

### length：帧长怎么算

**固定长度：**

```json
"length": { "mode": "fixed", "frame": 8 }
```

`frame` 是整帧字节数（包含帧头、校验、帧尾）。

**长度写在帧里：**

```json
"length": {
  "mode": "field",
  "offset": 2,
  "size": 1,
  "endian": "little",
  "includesHeader": true
}
```

| 键 | 必填 | 说明 |
|---|---|---|
| `offset` | 是 | 长度字段在帧里的偏移（从帧头算，不能为负） |
| `size` | 是 | 1、2 或 4 字节 |
| `endian` | 否 | `little`（默认）或 `big` |
| `includesHeader` | 否 | `true`（默认）：这个值就是整帧长度；`false`：它是 payload 的长度 |
| `payloadStart` | `includesHeader=false` 时 | payload 从第几字节开始，默认等于帧头长度 |
| `trailerLength` | `includesHeader=false` 时 | payload 后面还有几字节（校验 + 帧尾） |

`includesHeader=false` 时：

```
整帧长度 = payloadStart + 长度字段的值 + trailerLength
```

所以 `trailerLength` 要写够：至少包含帧尾，校验值在帧尾倒数时也要算进去。

### fields：通道字段

```json
{ "name": "电压", "unit": "V", "type": "u16", "offset": 2,
  "endian": "little", "scale": 0.001, "bias": 0 }
```

| 键 | 必填 | 说明 |
|---|---|---|
| `name` | 否 | 通道名，不写就是 `CH0`、`CH1`…… |
| `unit` | 否 | 单位，显示在通道列表、仪表、数值控件里 |
| `type` | 是 | 见下面的类型表 |
| `offset` | 是 | 从帧头算的偏移；**负数从帧尾倒数**（`-1` 是最后一字节） |
| `endian` | 否 | `little`（默认）或 `big` |
| `scale` | 否 | 实际值 = 原始值 × `scale` + `bias`，默认 1 |
| `bias` | 否 | 默认 0 |

类型：

| 名字 | 字节 | 说明 |
|---|---|---|
| `u8` / `uint8` | 1 | 无符号 8 位 |
| `i8` / `int8` | 1 | 有符号 8 位 |
| `u16` / `uint16` | 2 | 无符号 16 位 |
| `i16` / `int16` | 2 | 有符号 16 位 |
| `u32` / `uint32` | 4 | 无符号 32 位 |
| `i32` / `int32` | 4 | 有符号 32 位 |
| `f32` / `float` | 4 | IEEE 754 单精度 |
| `f64` / `double` | 8 | IEEE 754 双精度 |

浮点也会乘 `scale` / 加 `bias`，一般留默认就行。

### checksum：校验

```json
"checksum": {
  "type": "crc16-modbus",
  "offset": -4,
  "from": 0,
  "to": -4,
  "endian": "little"
}
```

| 键 | 必填 | 说明 |
|---|---|---|
| `type` | 是 | 见下表；`none` 表示不校验 |
| `offset` | 是 | 校验值在帧里的位置；负数从帧尾倒数（CRC16 一般写 `-4` 到 `-2` 之间） |
| `size` | 否 | 校验值占几字节；不写就按类型推断 |
| `endian` | 否 | 校验值本身的字节序，默认 `little` |
| `from` | 是 | 参与计算的第一个字节（从帧头算） |
| `to` | 是 | 参与计算的结束位置（**不含**这一字节；负数从帧尾倒数） |
| `complement` | 否 | 算完按位取反，默认 `false` |

`from` / `to` 是 `[from, to)` 半开区间。比如校验值在最后 2 字节、前面全参与：

```json
"from": 0, "to": -2
```

校验类型：

| `type` | 字节 | 算法 |
|---|---|---|
| `sum8` | 1 | 所有字节相加，取低 8 位 |
| `xor8` | 1 | 所有字节异或 |
| `crc8` | 1 | 多项式 `0x07`，初值 0 |
| `crc16-modbus` | 2 | 反射多项式 `0xA001`，初值 `0xFFFF` |
| `crc16-ccitt` | 2 | 多项式 `0x1021`，初值 `0xFFFF`（CCITT-FALSE） |
| `crc32` | 4 | 反射多项式 `0xEDB88320`，初值 / 结果异或都是 `0xFFFFFFFF` |

### staticFrames：静态帧

模式、故障码这类很少变的值，设备单独发一种帧(变了才发)，靠帧里的命令字 / 帧类型字节认出来，
按字段名字更新**静态通道**(跟设备发 `#VAL` 一样，见 [device-protocol.md](device-protocol.md))。
帧头、帧尾、长度算法、校验跟波形帧共用。

```json
"match": {"offset": 2, "bytes": "01"},
"staticFrames": [
  {"match": {"offset": 2, "bytes": "02"}, "frame": 7,
   "fields": [{"name": "模式", "type": "u8", "offset": 3},
              {"name": "故障码", "type": "u16", "endian": "big", "offset": 4}]}
]
```

- `match`：从帧头算第几个字节起等于这几个字节(十六进制)，就是这种静态帧；几种静态帧、波形帧的 `match` 不能一样
- `frame`：固定长度时这种帧多长，不写跟波形帧一样长；长度写在帧里时不用
- `fields`：跟波形帧的字段一样，但**名字必须写**(静态通道按名字更新)，不能跟波形通道重名
- 波形帧的 `match` 可以不写：那样不是静态帧的都当波形帧

### descriptors：说明行

设备在数据中间插的文字说明行(通道名、帧间隔、代号、静态通道)，默认写法是 `#CH` / `#DT` / `#ID` / `#VAL`、
名字和值之间 `=`、各项之间 `,`。设备已经在发别的格式(固件改不了)时改成一样的：

```json
"descriptors": {"static": "STAT:", "channels": "", "deviceId": "#ID", "interval": "#DT", "assign": ":", "separator": ";"}
```

- 四种前缀：`channels`(通道名)、`interval`(帧间隔)、`deviceId`(代号)、`static`(静态通道)；空字符串表示不认这种行
- 前缀以字母、数字结尾时(`#VAL`)，后面要跟空格才算；以符号结尾时(`STAT:`)直接接内容
- 没写的项用默认值；全是默认值时不写进 JSON

### 文本模板：templates / staticTemplates

`"format": "text"` 时 `templates` 是一行行模板(哪行对上用哪行拆成一帧)；`staticTemplates` 也是模板，
但对上的行按名字更新静态通道(不算波形通道，名字不能跟波形通道重名)：

```json
"format": "text",
"templates": ["I={I:A},V={V:V}"],
"staticTemplates": ["$CFG,{模式},{目标转速:rpm}"]
```

## 三个完整的例子

### 1. 固定 8 字节

```json
{
  "version": 1,
  "name": "固定 8 字节",
  "header": "AA 55",
  "length": { "mode": "fixed", "frame": 8 },
  "fields": [
    { "name": "电压", "unit": "V", "type": "u16", "offset": 2, "endian": "little", "scale": 0.001 },
    { "name": "电流", "unit": "A", "type": "i16", "offset": 4, "endian": "big", "scale": 0.01 }
  ],
  "checksum": { "type": "none" }
}
```

数据 `AA 55 39 30 FE 0C 00 00`：

- 电压：`39 30` 小端 = 12345，×0.001 = **12.345 V**
- 电流：`FE 0C` 大端 = -500，×0.01 = **-5.00 A**

### 2. 长度字段 + 校验和

```json
{
  "version": 1,
  "name": "长度 + 校验和",
  "header": "AA 55",
  "length": { "mode": "field", "offset": 2, "size": 1, "includesHeader": true },
  "fields": [
    { "name": "温度", "unit": "°C", "type": "i8", "offset": 3, "scale": 0.5 },
    { "name": "湿度", "unit": "%", "type": "u8", "offset": 4 }
  ],
  "checksum": { "type": "sum8", "offset": -1, "from": 0, "to": -1 }
}
```

数据 `AA 55 06 14 32 4B`：

- 第 2 字节 `06`：整帧 6 字节
- 温度：`14` = 20，×0.5 = **10.0 °C**
- 湿度：`32` = **50 %**
- 校验：前 5 字节相加，低 8 位 = `4B`

### 3. payload 长度 + CRC16 + 帧尾

```json
{
  "version": 1,
  "name": "payload 长度 + CRC16 + 帧尾",
  "header": "AA 55",
  "tail": "0D 0A",
  "length": {
    "mode": "field", "offset": 2, "size": 1, "includesHeader": false,
    "payloadStart": 3, "trailerLength": 4
  },
  "fields": [
    { "name": "转速", "unit": "rpm", "type": "u16", "offset": 3, "endian": "little" }
  ],
  "checksum": { "type": "crc16-modbus", "offset": -4, "from": 0, "to": -4 }
}
```

数据 `AA 55 02 F4 01 0B 14 0D 0A`：

- 第 2 字节 `02`：payload 2 字节
- 整帧：`payloadStart 3 + 2 + trailerLength 4 = 9`
- 转速：`F4 01` 小端 = 500 rpm
- CRC16-Modbus 算前 5 字节 = `0x140B`，小端存成 `0B 14`
- 帧尾 `0D 0A`

## 半截帧、坏数据怎么处理

- 帧头 / 长度还没收全：`probe()` 返回 `NeedMore`，`StreamDecoder` 等下一批数据；
- 帧头不对：返回 `NoMatch`，解码器跳过开头一个字节重新找帧头；
- 帧尾不对：返回 `NoMatch`（可能是假帧，宁可跳一个字节重新同步）；
- 收齐了但校验不对：`probe()` 仍然按长度交出去，`take()` 返回 `Discarded`，
  这一帧的字节算"未识别"，不会污染通道数据；
- 长度字段的值太小 / 太大（超过 1 MiB）：当作不合法，返回 `NoMatch`。
- 合法长帧可以分多批接收，解码器按协议最大帧长等待，不再受通用的 4096 字节等待上限限制。

## 校验规则（写定义时会检查）

- 协议名不能为空，至少一个字段；
- 固定长度要大于 0，且不能比帧头 / 帧尾短；
- 固定帧里，字段和校验值不能超出帧范围；
- `checksum.type != none` 时必须写 `offset`、`from`、`to`，范围不能是空的；
- 字段的 `offset` 可以是负数（从帧尾倒数），固定帧里会换算后检查；
- `includesHeader=false` 时，`payloadStart` 不能小于帧头长度，`trailerLength` 不能比帧尾短，
  校验值在帧尾倒数时也不能超出 `trailerLength`。

## 怎么用

1. 打开 **设置 → 自定义协议…**（第一次打开带一个示例协议）。
2. 左边「新建 / 复制 / 删除」管理协议；右边「帧格式」填名字、帧头/帧尾、帧长方式、字段和校验。
3. 点「解析测试」：把设备实际发的十六进制字节粘进去，点「解析」，下面会列出每一帧的通道值、
   跳过的字节、校验不对被丢弃的段，以及还没收全的剩余字节。
4. 点**保存**；名字不能重复，字段/校验越界会提示。协议会出现在工具栏「协议」下拉框里，选一个再连接设备。
5. 连上后通道名和单位按定义创建；设备发来的每一帧按定义拆成通道值。
6. 「单片机代码」页按现在的定义生成单片机发送用的 C 头文件(C99，不用 malloc)：二进制帧是 `xxx_pack`，
   文本模板是 `xxx_format`，每种静态帧多一个 `xxx_static_pack`，每行静态模板多一个 `xxx_static_format`。
7. 想换电脑 / 分享给同事：导出配置时勾上「自定义协议(帧格式定义)」，定义会一起进 `.velix` 文件；
   导入时勾上它就会替换本机的协议列表。

## JavaScript 函数格式

变长、几种帧混在一起、要先算一下才知道多长的格式，表单写不出来。新建协议时「格式」选 **JavaScript 函数**，
写一个 `parse(bytes)`：

- `bytes` 是还没解析的字节(`Uint8Array`)，从下标 0 开始
- 返回值：
  - `{length: n, values: [...]}`：前 n 个字节是一帧数据。`values` 按通道顺序的数组，或者按名字写 `{Speed: 1500}`
  - `{length: n, text: "..."}`：前 n 个字节是一行文字，显示在命令行里
  - `{length: n}`：前 n 个字节有用但不出数，吃掉
  - `{length: n, static: {模式: 2, "温度[°C]": 42}}`：前 n 个字节是静态通道的值(名字可以带 `[单位]`)
  - `{skip: n}`：前 n 个字节认不出来，丢掉
  - 不返回(`undefined`)：还没收全，等更多数据再调
- 通道在「通道」一行写好，比如 `Speed[rpm], Iq[A]`

内置的小函数(`b` 是字节数组，`i` 是下标，`from` / `to` 是左闭右开的范围)：

| 函数 | 说明 |
|---|---|
| `u8` `i8` | 1 字节无符号 / 有符号 |
| `u16le` `u16be` `i16le` `i16be` | 2 字节，小端 / 大端 |
| `u32le` `u32be` `i32le` `i32be` | 4 字节 |
| `f32le` `f32be` `f64le` `f64be` | 浮点 |
| `sum8(b, from, to)` `xor8` `crc8` `crc16modbus` `crc16ccitt` | 校验 |
| `find(b, [0xAA, 0x55], from)` | 找帧头，找不到返回 -1 |
| `ascii(b, from, to)` | 一段字节转成字符串 |

例子(帧头 AA 55、1 字节长度、若干 int16、CRC16 Modbus)：

```js
function parse(bytes) {
    var start = find(bytes, [0xAA, 0x55], 0);
    if (start < 0) return bytes.length > 1 ? {skip: bytes.length - 1} : undefined;
    if (start > 0) return {skip: start};
    if (bytes.length < 3) return;                 // 长度还没到
    var n = bytes[2], total = 3 + n + 2;
    if (bytes.length < total) return;             // 帧还没收全
    if (crc16modbus(bytes, 0, 3 + n) !== u16le(bytes, 3 + n)) return {skip: 1};
    var values = [];
    for (var i = 0; i < n; i += 2) values.push(i16le(bytes, 3 + i));
    return {length: total, values: values};
}
```

一次调用超过 100 ms 会被打断。「解析测试」粘十六进制，逐段列出帧、文字、跳过的字节和出错原因。
JSON 里是 `"format": "script"`、`"script": "…代码…"`、`"channels": [{"name": "Speed", "unit": "rpm"}]`。

## 现在还不支持

- 位域（一个字节拆成几个开关）、数组、重复字段；
- 条件字段、变长 payload、字符串；
- 异或 / 加密 / 特殊 CRC（不在列表里的）；
- 在「自动识别」里和内置协议一起抢着判断（第一版是显式选择，避免误判）。

这些用上面的 JavaScript 函数格式写(Issue #6)，**不用改数据流主干**：
`ProtocolParser` 还是 `probe()` / `take()` 两个函数，`StreamDecoder` 照常轮询。
