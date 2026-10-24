#pragma once

#include <QString>

#include "automation/flow.h"

class CommandStore;
class FileStore;

namespace Automation {

// 把配置翻成给人看的一句话。流程编辑界面的步骤卡片、运行日志都用它，说法保持一致

// 步骤类型的中文名：发送、等待、延时、判断、日志、返回、调用、传输
QString stepTypeTitle(Step::Type type);

// 取的是哪部分：「INV Flash CRC」后面、整行、按「,」切开的第 2 段……
QString describeExtract(const Extract &extract);

// 等什么 / 判断什么：「INV Flash CRC 后面 != "0x1234"」「整行 包含 "OK"」
QString describeCheck(const Extract &extract, const Condition &condition);

// 一步的内容(不含类型名)，比如等待步骤："整行 包含 "OK" · 1000 ms · 重试 2 次"。
// commands、flows、files 用来把指令、流程、文件的编号换成名字，可以传空
QString describeStep(const Step &step, const CommandStore *commands, const QList<Flow> *flows = nullptr,
                     const FileStore *files = nullptr);

} // namespace Automation
