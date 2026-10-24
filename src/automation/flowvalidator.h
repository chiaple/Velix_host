#pragma once

#include <QList>
#include <QStringList>

#include "automation/flow.h"

class CommandStore;

namespace Automation {

// 子流程最多嵌套几层。A 调 B、B 调 C……超过这么多层基本是配置写错了
constexpr int kMaxCallDepth = 16;

// 运行前、保存前检查一组流程。每个问题一条，空列表表示没问题：
//   - 流程编号重复
//   - call 调用的流程不存在
//   - send 引用的指令在指令台里不存在(commands 传 nullptr 就不查)
//   - 子流程互相调用成环(A 调 B、B 又调 A)，运行起来会没完没了
//   - 调用链超过 kMaxCallDepth 层
QStringList validateFlows(const QList<Flow> &flows, const CommandStore *commands);

} // namespace Automation
