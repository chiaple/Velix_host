#pragma once

#include <QString>

#include "automation/flow.h"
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

// 流程里「传输文件」步骤要的文件，这台电脑的文件区里找不到(或者好几个都对得上)、或者找到了但路径不存在的。
// flows 用变量换成值以后的(AutomationStore::runtimeFlows)；文件写的是运行中才有值的 ${变量} 的跳过
struct MissingFile
{
    QString flow;    // 流程的名字
    QString key;     // 步骤里写的文件(名字或标签)
    FileStore::Match match = FileStore::Match::Any;
    QString reason;  // FileStore::find 说的原因
    // true：文件区里有这个文件，只是路径在这台电脑上不存在(从别的电脑来的)，reason 是那个路径
    bool pathMissing = false;
};
QList<MissingFile> missingTransferFiles(const QList<Flow> &flows, const FileStore &files);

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
