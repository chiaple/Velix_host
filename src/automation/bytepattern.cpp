#include "automation/bytepattern.h"

#include <QObject>
#include <QRegularExpression>

#include "automation/variables.h"

namespace Automation {

namespace {

bool isHexDigit(QChar c)
{
    const char16_t u = c.unicode();
    return (u >= '0' && u <= '9') || (u >= 'a' && u <= 'f') || (u >= 'A' && u <= 'F');
}

const QRegularExpression &typedVariablePattern()
{
    static const QRegularExpression re(QStringLiteral(R"(\$\{\s*([A-Za-z_][A-Za-z0-9_]*)\s*:)"));
    return re;
}

} // namespace

bool BytePattern::parse(const QString &text, BytePattern *pattern, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    BytePattern result;
    for (const QString &part : text.split(QLatin1Char('|'))) {
        Alternative alternative;
        qsizetype i = 0;
        while (i < part.size()) {
            const QChar c = part.at(i);
            if (c.isSpace() || c == QLatin1Char(',')) {
                ++i;
                continue;
            }
            if (part.mid(i, 2) == QLatin1String("${")) {  // ${变量:类型}
                const qsizetype end = part.indexOf(QLatin1Char('}'), i);
                if (end < 0)
                    return fail(QObject::tr("「%1」少了右括号 }").arg(part.mid(i).trimmed()));
                const QString inner = part.mid(i + 2, end - i - 2);
                const qsizetype colon = inner.indexOf(QLatin1Char(':'));
                const QString name = (colon < 0 ? inner : inner.left(colon)).trimmed();
                if (colon < 0)
                    return fail(QObject::tr("${%1} 须指定类型以确定占用的字节数：例如 ${%1:u8}、${%1:i16le}").arg(name));
                if (!isValidVariableName(name))
                    return fail(QObject::tr("变量名「%1」只能用字母、数字、下划线，不能以数字开头").arg(name));
                Capture capture;
                capture.name = name;
                capture.offset = int(alternative.bytes.size());
                if (!HexValue::parseSpec(inner.mid(colon + 1), &capture.spec, error))
                    return false;
                const int size = HexValue::size(capture.spec.type);
                alternative.bytes.append(size, '\0');
                alternative.mask.append(size, '\0');
                alternative.captures.append(capture);
                i = end + 1;
                continue;
            }
            if (part.mid(i, 2) == QLatin1String("??")) {  // 任意一个字节
                alternative.bytes.append('\0');
                alternative.mask.append('\0');
                i += 2;
                continue;
            }
            if (part.mid(i, 2).compare(QLatin1String("0x"), Qt::CaseInsensitive) == 0 && i + 2 < part.size()
                && isHexDigit(part.at(i + 2)))
                i += 2;
            qsizetype end = i;
            while (end < part.size() && isHexDigit(part.at(end)))
                ++end;
            QString digits = part.mid(i, end - i);
            if (digits.isEmpty())
                return fail(QObject::tr("无法识别「%1」：应为十六进制字节(AA 55)、?? 或 ${变量:类型}").arg(part.mid(i).trimmed()));
            if (digits.size() == 1)
                digits.prepend(QLatin1Char('0'));  // "5" 当成 05，跟指令一样
            if (digits.size() % 2 != 0)
                return fail(QObject::tr("「%1」位数为奇数，无法拆分为字节").arg(digits));
            const QByteArray bytes = QByteArray::fromHex(digits.toLatin1());
            alternative.bytes.append(bytes);
            alternative.mask.append(bytes.size(), char(0xFF));
            i = end;
        }
        if (alternative.bytes.isEmpty())
            return fail(text.trimmed().isEmpty() ? QObject::tr("请填写要等待的字节，例如 79 或 AA 55 ?? 00")
                                                 : QObject::tr("| 两侧均须填写字节"));
        result.m_alternatives.append(alternative);
    }
    if (pattern) *pattern = result;
    return true;
}

bool BytePattern::hasUntypedVariable(const QString &text)
{
    static const QRegularExpression re(QStringLiteral(R"(\$\{\s*[A-Za-z_][A-Za-z0-9_]*\s*\})"));
    return text.contains(re);
}

QStringList BytePattern::variableNames(const QString &text)
{
    QStringList names;
    auto it = typedVariablePattern().globalMatch(text);
    while (it.hasNext()) {
        const QString name = it.next().captured(1);
        if (!names.contains(name)) names.append(name);
    }
    return names;
}

BytePattern::Match BytePattern::find(QByteArrayView data) const
{
    for (qsizetype start = 0; start < data.size(); ++start) {
        for (int index = 0; index < m_alternatives.size(); ++index) {
            const Alternative &alternative = m_alternatives.at(index);
            const qsizetype length = alternative.bytes.size();
            if (start + length > data.size())
                continue;
            bool same = true;
            for (qsizetype k = 0; k < length && same; ++k) {
                const char mask = alternative.mask.at(k);
                same = (data.at(start + k) & mask) == (alternative.bytes.at(k) & mask);
            }
            if (same)
                return {start, length, index};
        }
    }
    return {};
}

QList<QPair<QString, QString>> BytePattern::captures(const Match &match, QByteArrayView data) const
{
    QList<QPair<QString, QString>> values;
    if (!match.found() || match.alternative >= m_alternatives.size())
        return values;
    const QByteArrayView matched = data.sliced(match.start, match.length);
    for (const Capture &capture : m_alternatives.at(match.alternative).captures) {
        const double value = HexValue::decode(capture.spec, matched.sliced(capture.offset));
        values.append({capture.name, HexValue::valueText(capture.spec, value)});
    }
    return values;
}

int BytePattern::maxLength() const
{
    int longest = 0;
    for (const Alternative &alternative : m_alternatives)
        longest = qMax(longest, int(alternative.bytes.size()));
    return longest;
}

} // namespace Automation
