// 自定义协议窗口的「解析测试」：用当前表单里的协议解析粘贴的数据，逐帧列出结果
#include "ui/customprotocoldialog.h"

#include <QLabel>

#include "comm/scriptprotocol.h"
#include "data/functionscript.h"
#include "ui/codeeditor.h"

namespace {

// 把 "AA 55" / "0xAA, 0x55" 这种粘贴文本转成字节；格式不对返回 false
bool parseHexBytes(const QString &text, QByteArray *out, QString *error)
{
    QString cleaned = text.trimmed();
    cleaned.replace(QStringLiteral("0x"), QString(), Qt::CaseInsensitive);
    QString digits;
    digits.reserve(cleaned.size());
    for (const QChar c : cleaned) {
        if (c.isSpace() || c == QLatin1Char(',') || c == QLatin1Char('_') || c == QLatin1Char('-'))
            continue;
        const bool hex = c.isDigit() || (c >= QLatin1Char('a') && c <= QLatin1Char('f'))
                         || (c >= QLatin1Char('A') && c <= QLatin1Char('F'));
        if (!hex) {
            if (error)
                *error = QCoreApplication::translate("CustomProtocolDialog", "十六进制里出现了不认识的字符「%1」").arg(c);
            return false;
        }
        digits.append(c);
    }
    if (digits.isEmpty()) {
        if (error)
            *error = QCoreApplication::translate("CustomProtocolDialog", "先粘一些十六进制字节");
        return false;
    }
    if (digits.size() % 2 != 0) {
        if (error)
            *error = QCoreApplication::translate("CustomProtocolDialog", "十六进制须为完整字节，例如 AA 55");
        return false;
    }
    *out = QByteArray::fromHex(digits.toLatin1());
    if (out->size() * 2 != digits.size()) {
        if (error)
            *error = QCoreApplication::translate("CustomProtocolDialog", "十六进制解析失败");
        return false;
    }
    return true;
}

} // namespace

void CustomProtocolDialog::parseTest()
{
    CustomProtocolDefinition definition;
    QString error;
    if (!formDefinition(&definition, &error)) {
        showError(error);
        m_testOutput->setPlainText(tr("表单里有错，先改好再测试：\n%1").arg(error));
        return;
    }

    if (definition.format == CustomFormat::Text) {
        TextTemplateParser parser(definition);
        const QList<ChannelMeta> channels = definition.channels();
        QStringList lines;
        int frames = 0;
        for (const QString &raw : m_testInput->toPlainText().split(QLatin1Char('\n'))) {
            const QString line = raw.trimmed();
            if (line.isEmpty())
                continue;
            QList<float> values;
            if (!parser.parseLine(line, &values)) {
                // 不是波形：看是不是静态通道(模板或说明行)、别的说明行，都不是才算文字
                const QByteArray bytes = line.toUtf8() + '\n';
                const Message message = parser.take(bytes, bytes.size());
                if (message.kind == Message::Kind::StaticValues) {
                    QStringList parts;
                    for (int i = 0; i < message.channels.size() && i < message.values.size(); ++i)
                        parts << QStringLiteral("%1 = %2%3").arg(message.channels.at(i).name)
                                     .arg(double(message.values.at(i)), 0, 'g', 8)
                                     .arg(message.channels.at(i).unit.isEmpty() ? QString() : QLatin1Char(' ') + message.channels.at(i).unit);
                    lines << tr("静态通道：%1").arg(parts.join(QStringLiteral(", ")));
                } else if (message.kind == Message::Kind::ChannelInfo || message.kind == Message::Kind::FrameInterval
                           || message.kind == Message::Kind::DeviceId) {
                    lines << tr("说明行：%1").arg(line);
                } else {
                    lines << tr("文字：%1").arg(line);
                }
                continue;
            }
            ++frames;
            QStringList parts;
            for (int i = 0; i < values.size() && i < channels.size(); ++i) {
                if (std::isnan(values.at(i)))
                    continue;  // 这一行没有这个通道
                QString value = QString::number(values.at(i), 'g', 8);
                if (!channels.at(i).unit.isEmpty())
                    value += QLatin1Char(' ') + channels.at(i).unit;
                parts << QStringLiteral("%1 = %2").arg(channels.at(i).name, value);
            }
            lines << tr("第 %1 帧：%2").arg(frames).arg(parts.join(QStringLiteral(", ")));
        }
        if (lines.isEmpty())
            lines << tr("先在上面粘几行设备打印的文字");
        m_testOutput->setPlainText(lines.join(QLatin1Char('\n')));
        m_error->hide();
        return;
    }

    QByteArray data;
    if (!parseHexBytes(m_testInput->toPlainText(), &data, &error)) {
        m_testOutput->setPlainText(error);
        showError(error);
        return;
    }
    if (data.size() > CustomProtocolDefinition::kMaxFrameLength) {
        m_testOutput->setPlainText(tr("数据太长了"));
        return;
    }

    if (definition.format == CustomFormat::Script) {
        ScriptProtocolParser script(definition);
        const QList<ChannelMeta> channels = definition.channels();
        QStringList lines;
        qsizetype offset = 0;
        int frameNumber = 0;
        while (offset < data.size()) {
            const ScriptProtocolParser::Result result = script.parse(QByteArrayView(data).mid(offset));
            if (result.kind == ScriptProtocolParser::Result::NeedMore) {
                lines << tr("剩余 %1 字节：parse 未返回(数据尚未接收完整)").arg(data.size() - offset);
                break;
            }
            if (result.kind == ScriptProtocolParser::Result::Error) {
                lines << tr("第 %1 字节起出错：%2").arg(offset).arg(result.error);
                m_script->setErrorLine(FunctionScript::errorLine(result.error));
                break;
            }
            if (result.kind == ScriptProtocolParser::Result::Frame) {
                QStringList values;
                for (int i = 0; i < result.values.size() && i < channels.size(); ++i) {
                    QString value = QString::number(result.values.at(i), 'g', 8);
                    if (!channels.at(i).unit.isEmpty())
                        value += QLatin1Char(' ') + channels.at(i).unit;
                    values << QStringLiteral("%1 = %2").arg(channels.at(i).name, value);
                }
                lines << tr("第 %1 帧（%2 字节）：%3").arg(++frameNumber).arg(result.length).arg(values.join(QStringLiteral(", ")));
            } else if (result.kind == ScriptProtocolParser::Result::Text) {
                lines << tr("文字（%1 字节）：%2").arg(result.length).arg(result.text);
            } else if (result.kind == ScriptProtocolParser::Result::Skip) {
                lines << tr("跳过 %1 个字节").arg(result.length);
            } else if (result.kind == ScriptProtocolParser::Result::Static) {
                QStringList values;
                for (int i = 0; i < result.staticNames.size(); ++i)
                    values << QStringLiteral("%1 = %2%3").arg(result.staticNames.at(i).name)
                                  .arg(double(result.values.at(i)), 0, 'g', 8)
                                  .arg(result.staticNames.at(i).unit.isEmpty() ? QString() : QLatin1Char(' ') + result.staticNames.at(i).unit);
                lines << tr("静态通道（%1 字节）：%2").arg(result.length).arg(values.join(QStringLiteral(", ")));
            } else {
                lines << tr("吃掉 %1 个字节(不出数)").arg(result.length);
            }
            offset += result.length;
        }
        if (lines.isEmpty())
            lines << tr("先在上面粘一段十六进制字节");
        m_testOutput->setPlainText(lines.join(QLatin1Char('\n')));
        m_error->hide();
        return;
    }

    CustomProtocolParser parser(definition);
    const QByteArrayView view(data.constData(), data.size());
    const QList<ChannelMeta> channels = definition.channels();
    QStringList lines;
    qsizetype offset = 0;
    int frameNumber = 0;
    int discarded = 0;
    qsizetype unknown = 0;

    while (offset < data.size()) {
        const QByteArrayView rest(data.constData() + offset, data.size() - offset);
        const Match match = parser.probe(rest);
        if (match.status == Match::NoMatch) {
            ++offset;
            ++unknown;
            continue;
        }
        if (match.status == Match::NeedMore)
            break;

        const Message message = parser.take(rest, match.length);
        if (message.kind == Message::Kind::Frame) {
            ++frameNumber;
            QStringList values;
            for (int i = 0; i < message.values.size() && i < channels.size(); ++i) {
                QString value = QString::number(message.values.at(i), 'g', 8);
                if (!channels.at(i).unit.isEmpty())
                    value += QLatin1Char(' ') + channels.at(i).unit;
                values << QStringLiteral("%1 = %2").arg(channels.at(i).name, value);
            }
            lines << tr("第 %1 帧（%2 字节）：%3").arg(frameNumber).arg(match.length).arg(values.join(QStringLiteral(", ")));
        } else if (message.kind == Message::Kind::StaticValues) {
            QStringList values;
            for (int i = 0; i < message.channels.size() && i < message.values.size(); ++i)
                values << QStringLiteral("%1 = %2%3").arg(message.channels.at(i).name)
                              .arg(double(message.values.at(i)), 0, 'g', 8)
                              .arg(message.channels.at(i).unit.isEmpty() ? QString() : QLatin1Char(' ') + message.channels.at(i).unit);
            lines << tr("静态帧（%1 字节）：%2").arg(match.length).arg(values.join(QStringLiteral(", ")));
        } else {
            ++discarded;
            lines << tr("丢弃第 %1 段（%2 字节）：%3").arg(discarded).arg(match.length)
                         .arg(message.text.isEmpty() ? tr("校验不对") : message.text);
        }
        offset += match.length;
    }

    if (unknown > 0)
        lines << tr("跳过 %1 个无法识别的字节").arg(unknown);
    if (offset < data.size())
        lines << tr("剩余 %1 字节：帧尚未接收完整").arg(data.size() - offset);
    if (lines.isEmpty())
        lines << tr("没有解析出帧");
    m_testOutput->setPlainText(lines.join(QLatin1Char('\n')));
    m_error->hide();
}
