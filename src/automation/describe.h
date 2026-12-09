#pragma once

#include <functional>

#include <QString>

#include "automation/flow.h"
#include "automation/rule.h"
#include "automation/variables.h"
#include "data/filestore.h"

class CommandStore;

namespace Automation {

// 把配置翻成给人看的一句话。流程编辑界面的步骤卡片、运行日志都用它，说法保持一致

// 步骤类型的中文名：发送、等待、延时、判断、日志、返回、调用、传输、提示音
QString stepTypeTitle(Step::Type type);

// 内置提示音：配置里写的名字(done、error……)按顺序列出，和对应的中文名(完成、出错……)。
// 不是内置的(用户导入的文件名)返回空字符串
QStringList builtinSounds();
QString builtinSoundTitle(const QString &sound);

// 取的是哪部分：「INV Flash CRC」后面、整行、按「,」切开的第 2 段……
QString describeExtract(const Extract &extract);

// 等什么 / 判断什么：「INV Flash CRC 后面 != "0x1234"」「整行 包含 "OK"」
QString describeCheck(const Extract &extract, const Condition &condition);

// 流程(连同它调用的子流程)里「传输文件」要的文件，这台电脑上对不上的：文件区里没有这个文件名 / 标签(或者好几个对得上)，
// 或者有但电脑上找不到这个文件。flows 用变量换成值以后的那份(AutomationStore::runtimeFlows)；
// 传入 variables 时，未被流程内 set/saveAs/codeAs 及参数/局部变量覆盖的 ${…}(例如共享变量)也按当前值代入检查；
// 真正运行中才有值的(${…} 还在)跳过。每条写成「传 Flash 固件：这台电脑上找不到「PINE…」」，没问题返回空
QStringList transferProblems(const QList<Flow> &flows, const QString &flowId, const FileStore &files,
                             const Variables &variables = {});

// 流程(连同它调用的子流程)要不要连着设备：有发送、等待回复、传输文件、通道发送步骤才要；
// 只做计算校验、文件标签、运行程序、HTTP 这类本机操作的不用连接也能运行
bool flowNeedsDevice(const QList<Flow> &flows, const QString &flowId);
// 流程(连同子流程)用不用文件区：传输文件、文件标签、计算校验、遍历文件区文件夹。
// 用的话运行前先把关联本机目录的文件夹按电脑上的目录同步一遍(#14)
bool flowUsesFileArea(const QList<Flow> &flows, const QString &flowId);

// 步骤的全部条件(组合条件用「并且」/「或者」连起来)。valueOf 给出变量现在的值时，判断变量的条件写成「变量 N(3) …」
QString describeChecks(const Step &step, const std::function<QString(const QString &)> &valueOf = {});
// 触发规则(按行 / 通道)的全部条件。plain：卡片上的人话(describeCheckPlain)，否则是精确写法(describeCheck)
QString describeRuleChecks(const Rule &rule, bool plain);
// 等待步骤等什么：按字节等是「字节 AA 55 ?? 00」，按行等跟 describeCheck 一样
QString describeWait(const Step &step);

// 判断变量的(if / repeat 的 until 写了 variable)：「变量 COUNT >= "3"」；取值不是整行时「变量 COUNT：……」。
// value 不是空的(QString())就在变量名后面带上现在的值：「变量 COUNT(2) >= "3"」(运行日志用)
QString describeVariableCheck(const QString &variable, const Extract &extract, const Condition &condition,
                              const QString &value = QString());

// 同上，但更像人话，给规则卡片这类一眼扫过去的地方：简单的正则翻成「已运行 N 秒」，
// 比较符写成 ≥ ≠，数字不加引号。翻不了的正则照原样写。精确的写法放悬停提示里(describeCheck)
QString describeCheckPlain(const Extract &extract, const Condition &condition);

// 一步的内容(不含类型名)，比如等待步骤："整行 包含 "OK" · 1000 ms · 重试 2 次"。
// commands、flows、files 用来把指令、流程、文件的编号换成名字，可以传空
QString describeStep(const Step &step, const CommandStore *commands, const QList<Flow> *flows = nullptr,
                     const FileStore *files = nullptr);

} // namespace Automation
