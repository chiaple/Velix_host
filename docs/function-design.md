# Function 模块设计（多输出）

## 现状

现在一个虚拟通道 = 一段 `function tick(ctx)` = 一个输出通道。实现简单，但 Clarke / Park、滤波、多路报警这类场景需要一次算多个结果。如果继续给每个虚拟通道复制一份代码，状态和输入会重复，性能也差。

## 目标模型

一个 function 定义：

```json
{
  "id": "fn-1",
  "name": "Clarke",
  "code": "function tick(ctx) { ... }",
  "outputs": [
    {"key": "Ialpha", "name": "Iα", "unit": "A", "color": "#3b82f6"},
    {"key": "Ibeta",  "name": "Iβ", "unit": "A", "color": "#22c55e"}
  ],
  "enabled": true,
  "sampleRate": 1000
}
```

脚本只执行一次，返回一个对象：

```js
function tick(ctx) {
    const ia = ctx.value("Ia");
    const ib = ctx.value("Ib");
    return {
        Ialpha: ia,
        Ibeta: (ia + 2 * ib) / Math.sqrt(3)
    };
}
```

管理器把返回对象的每个 key 写进对应的 ChannelStore 通道。函数和输出通道的关系由 function 管理，不再由每个输出通道各自保存脚本。

## 兼容

- 界面上只有「function」一个入口，背后只有 `FunctionManager` 一套引擎(2026-11 合并完，`VirtualChannelManager` 已删除)。
- 读布局(版本 4 及以前)、录制文件里的 `virtualChannels` 时，用 `FunctionDefinition::migrateLegacyVirtualChannels`
  转成一路输出(key 是 `value`)的 function，通道位置(`storeIndex`、`actualChannelCount`)原样带过去；
  `FunctionManager::setDefinitions(functions, legacyVirtualChannels)` 把两边合起来按位置从小到大插回去。保存只写 `functions`(布局版本 5)。
- 很老的布局没存位置、恢复时又没连设备：输出先临时放着，第一次收到设备数据时挪到设备通道后面(旧版「设备通道在前」的规则)。
- **读自动化的变量**：`ctx.var("阈值")`。值像数就是数，不然是文字，没有这个变量是 `undefined`。
  是最近一次运行流程时的值(流程用「设变量」改阈值、切测试阶段，function 跟着变)，没运行过的用「变量」里设的值。
  引擎不认识自动化：主窗口用 `FunctionManager::setVariableReader` 接上
- **运行方式**(`FunctionDefinition::runMode`，JSON 里 `"runMode": "input" | "generate"`)：
  - 跟随输入(默认)：只在设备帧到达时算。设备停发，这个 function 不出数，也不推动时间轴
  - 持续生成：没有设备数据时 `FunctionManager` 每 20 ms 按经过的时间补帧，采样率取所有持续生成的 function 的
    `tick.sampleRate` 里最高的(默认 1000 Hz)。工作台上只要有一个持续生成的，共用的时间轴就一直往前走，
    跟随输入的 function 在这些空闲帧里留空(NaN)——这正是持续生成的预期效果
  - 图形模式按信号源自动定：实际通道 → 跟随输入；正弦 / 方波 / 三角 / 噪声 / 常数 → 持续生成(对话框里下拉框灰掉)。
    手写代码可能既读通道又生成信号，软件判断不了意图，所以代码模式 / 多路输出由用户在「运行方式」里选
  - v0.7.0 及以前保存的定义没有这一项：图形选的是实际通道 → 跟随输入，其他(图形生成的信号、手写代码) → 持续生成，
    跟以前一直会自己出数的行为一样(`FunctionDefinition::inferRunMode`)
- 一路输出时，脚本返回的不是带这个 key 的对象，就跟以前的虚拟通道一样用 `+r` 转成数。
- 脚本返回数字时仍按单输出处理；
- 录制文件、布局里的旧 `virtualChannels` 能读；
- 现有控件仍然按 ChannelStore 通道下标/槽位绑定，输出通道只是普通通道。

## 引擎

- 一个函数一个 QJSEngine、一个 `ctx.state`；
- 每帧执行一次，返回对象后统一写多个输出；
- 超时看门狗(`ScriptWatchdog`)：编译和每次 tick 都在它下面跑，超过 100 ms 打断；
  出错(抛异常、超时)的 function 暂停并发 `functionStateChanged`，改好代码保存(`updateFunction`)就恢复；
- 编辑先编译新代码，成功了才替换(位置、输出通道编号尽量不变)；失败时原来的照常运行；
- 输出通道编号跟着 `ChannelStore::virtualChannelRemoved` 调整(删别的 function / 虚拟通道不会写错地方)，
  `ChannelStore::setSampleAtFrame` 只写虚拟通道，编号万一错了也不会盖掉设备数据；
- `ctx.time`、`ctx.rate` 跟虚拟通道一样按实际接收时间算(一批帧均匀分布，rate 按收到的帧数估算)；
- 某个输出返回 NaN 时只该通道为 NaN，不影响其他输出；
- 函数可单独启用/停用；
- 输入支持实际通道、其他 function 输出（按需要限制依赖顺序）。

## 界面

- 侧边栏「＋ function」；
- 输出表：key、名称、单位、颜色；
- 图形编辑器映射到输出 key；
- 代码页仍可手写，哈希/元数据同步沿用；
- 停止/重新运行、错误提示、示例；
- 图形页后续再支持嵌套条件，不和多输出数据模型绑死。

## 实现顺序

1. FunctionDefinition / FunctionManager 数据层和 JSON 迁移；
2. 引擎执行一次、多输出写入 ChannelStore；
3. 旧虚拟通道迁移和回归测试(2026-11 完成)；
4. UI 输出表和侧边栏入口；
5. 录制 / 回放 / 布局持久化；
6. 图形编辑器多输出映射；
7. 嵌套条件和内置示例。
