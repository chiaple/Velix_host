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

- 界面上只有「function」一个入口(2026-11)：一路输出存成虚拟通道，多路输出走 `FunctionManager`。
- 旧虚拟通道**暂不迁移**，继续由 `VirtualChannelManager` 运行(2026-11 试过自动迁移，撤回了)。
  function 已经补齐了两样(2026-11)：
  - 没有设备数据时按 `tick.sampleRate` 生成：`VirtualChannelManager` 管唯一的空闲时钟，
    `FunctionManager` 实现 `IdleFrameSource`，用 `attachIdleClock` 挂上去，往同一个空闲帧里填自己的输出；ctx.time 也用同一个时间
  - 保存时每个输出记 `storeIndex`、function 记 `actualChannelCount`，恢复时放回原位。两边一起恢复走
    `FunctionManager::restoreTogether`(先清两边，function 先放，虚拟通道后放)；中间插入通道时
    `ChannelStore::virtualChannelInserted` 让两边记着的编号往后挪
  下一步迁移：`FunctionDefinition::migrateLegacyVirtualChannels` 留着，迁移后删掉 `VirtualChannelManager`，空闲时钟搬进 `FunctionManager`；
  那段时间已经迁移过去的(id 是 `legacy-…`、只有一个输出 `value`)，读布局 / 回放时用 `takeLegacyFunctions` 还原回虚拟通道；
- 脚本返回数字时仍按单输出处理；
- 录制文件、布局里的旧 `virtualChannels` 能读；
- 现有控件仍然按 ChannelStore 通道下标/槽位绑定，输出通道只是普通通道。

## 引擎

- 一个函数一个 QJSEngine、一个 `ctx.state`；
- 每帧执行一次，返回对象后统一写多个输出；
- 超时看门狗(`ScriptWatchdog`，跟虚拟通道共用)：编译和每次 tick 都在它下面跑，超过 100 ms 打断；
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
3. 旧虚拟通道迁移和回归测试(无数据时生成信号、槽位保留已补齐，下一步做)；
4. UI 输出表和侧边栏入口；
5. 录制 / 回放 / 布局持久化；
6. 图形编辑器多输出映射；
7. 嵌套条件和内置示例。
