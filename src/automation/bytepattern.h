#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>

#include "data/hexvalue.h"

namespace Automation {

// 「等待」步骤按字节等：设备回的是二进制(Bootloader 的 ACK 79、AA 55 开头的应答帧)，不是一行文字。
//   "79"                          等到字节 79
//   "AA 55 ?? 00"                 ?? 是任意一个字节
//   "79 | 1F"                     | 隔开的几种，等到哪种都算(后面用「判断」看是哪种)
//   "AA 55 ${speed:i16le/10} ??"  ${变量:类型}：按类型占几个字节，什么值都行；等到了把值解出来存进这个变量。
//                                 类型的写法跟十六进制指令填值一样(见 HexValue)，换算倒着算
// 十六进制可以连着写(AA55)、可以带 0x、可以用逗号隔开
class BytePattern
{
public:
    // 写错了返回 false，error 写原因
    static bool parse(const QString &text, BytePattern *pattern, QString *error = nullptr);
    // 有没有不带类型的 ${变量}：要先按文字换掉(变量里存着 "AA 55" 这种)才能 parse
    static bool hasUntypedVariable(const QString &text);
    // 写的 ${变量:类型} 里的变量名(等到了会存进去)，parse 之前也能用
    static QStringList variableNames(const QString &text);

    struct Match
    {
        qsizetype start = -1;
        qsizetype length = 0;
        int alternative = -1;
        bool found() const { return start >= 0; }
    };
    // 在 data 里找最早出现的；同一个位置几种都对得上，取先写的那种
    Match find(QByteArrayView data) const;
    // 匹配上的那一段里，${变量:类型} 解出来的值：变量名 → 写成文字的值
    QList<QPair<QString, QString>> captures(const Match &match, QByteArrayView data) const;
    // 最长的那种有几个字节。没匹配上时缓冲区只用留最后 maxLength() - 1 个
    int maxLength() const;

private:
    struct Capture
    {
        QString name;
        HexValue::Spec spec;
        int offset = 0;
    };
    struct Alternative
    {
        QByteArray bytes;
        QByteArray mask;  // 每个字节：0xFF 要相等，0 什么都行(?? 和 ${变量:类型} 占的位置)
        QList<Capture> captures;
    };
    QList<Alternative> m_alternatives;
};

} // namespace Automation
