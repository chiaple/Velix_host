#pragma once

#include <QString>

#include "automation/flow.h"

namespace Automation {

// 流程代码视图与 Flow 结构的 1:1 双向转换：
//   - format(flow)：把 Flow 排版成类代码文本（参数、局部变量、左值赋值、代码块缩进），所有 18 种步骤无损表示
//   - parse(code, &flow, &error, &errorLine)：把代码文本解析回 Flow，语法或字段校验出错时给出精确行号与中文原因
// 底层仍使用同一套 Flow / Step 数据结构与执行引擎，与图形卡片、JSON 配置完全等价、随时互转。
namespace FlowCode {

QString format(const Flow &flow);

bool parse(const QString &code, Flow *out, QString *error = nullptr, int *errorLine = nullptr);

} // namespace FlowCode

} // namespace Automation
