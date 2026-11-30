#pragma once

#include <QJsonValue>
#include <QMap>
#include <QString>
#include <QStringList>

namespace Automation {

// 流程变量：整份配置共用的一张"名字 → 值"表，存在 JSON 的 "variables" 里：
//   "variables": {"FLASH_TARGET": "0x1234"}
// 流程、规则里任何写字的地方都可以写 ${FLASH_TARGET}，运行前换成 0x1234。
// 改一处变量，用到它的条件、要传的文件(文件区里按名字找)全跟着变。
//
// 跟 C 里的 #define 一个意思：编译(运行)前先做文字替换，保存的配置里还是 ${...} 原样
using Variables = QMap<QString, QString>;  // QMap：按键排好序的表，界面上按名字排列

// 名字只能用字母、数字、下划线，不能以数字开头(跟 C 的变量名一样)
bool isValidVariableName(const QString &name);

// 这段文字里有没有 ${...}。有的话，读配置时先不检查"是不是数字"这类，等换完再查
bool hasVariable(const QString &text);

// 整段正好是一个变量("${FLASH_TARGET}")：返回变量名；不是(没有变量、或者跟别的字拼在一起)返回空。
// 界面上用它决定显示成「选了变量 FLASH_TARGET」还是普通文字
QString wholeVariable(const QString &text);

// 把 ${名字} 换成值。表里没有的名字原样留着，并记进 missing(不重复)
QString expandVariables(const QString &text, const Variables &variables, QStringList *missing);

// 同上，但是对一整段 JSON：对象、数组里所有的字符串值都换(键名不换)
QJsonValue expandVariables(const QJsonValue &value, const Variables &variables, QStringList *missing);

// 十六进制发送内容里的 ${变量:i16le} 这种：按变量的值编成字节(见 HexValue)。变量的值写成 0x1F 也认。
// 不带类型的 ${变量} 要先用 expandVariables 按文字换掉。值不是数字、类型写错返回 false，error 写原因；
// variables 里没有的变量原样留着
bool fillHexVariables(QString *content, const Variables &variables, QString *error);

} // namespace Automation
