#include "comm/candecoder.h"

#include <QCoreApplication>
#include <QStringList>

#include <cstring>
#include <limits>

namespace {

// #CH 里名字不能带逗号、方括号
QString clean(QString text)
{
    text.replace(QLatin1Char(','), QLatin1Char(' '));
    text.replace(QLatin1Char('['), QLatin1Char('('));
    text.replace(QLatin1Char(']'), QLatin1Char(')'));
    return text.trimmed();
}

} // namespace

void CanDecoder::setDatabase(std::shared_ptr<const Dbc> dbc)
{
    m_dbc = std::move(dbc);
    m_values = QList<float>(m_dbc ? m_dbc->channels().size() : 0, std::numeric_limits<float>::quiet_NaN());
}

QByteArray CanDecoder::start()
{
    m_pending.clear();
    m_frames = 0;
    if (!m_dbc || m_dbc->channels().isEmpty())
        return {};
    m_values.fill(std::numeric_limits<float>::quiet_NaN());
    QStringList names;
    for (const Dbc::Channel &channel : m_dbc->channels())
        names << (channel.unit.isEmpty() ? clean(channel.name)
                                         : QStringLiteral("%1[%2]").arg(clean(channel.name), clean(channel.unit)));
    return QStringLiteral("#CH %1\r\n").arg(names.join(QLatin1Char(','))).toUtf8();
}

QByteArray CanDecoder::feed(const QByteArray &bytes)
{
    QByteArray out;
    for (char c : bytes) {
        if (c == '\r' || c == '\n') {
            if (!m_pending.isEmpty())
                out += handleLine(m_pending);
            m_pending.clear();
        } else if (c == '\a') {  // 适配器说上一条命令不行
            m_pending.clear();
            out += QCoreApplication::translate("CanDecoder", "CAN 适配器返回错误(命令不受支持，或通道尚未打开)").toUtf8() + "\r\n";
        } else if (m_pending.size() < 256) {
            m_pending.append(c);
        }
    }
    return out;
}

QByteArray CanDecoder::handleLine(const QByteArray &line)
{
    const std::optional<Can::Frame> frame = Can::parseSlcan(line);
    if (!frame)
        return {};  // 版本号、序列号这些应答：不显示
    return feedFrame(*frame);
}

QByteArray CanDecoder::feedFrame(const Can::Frame &incoming)
{
    const Can::Frame *frame = &incoming;
    ++m_frames;
    QByteArray out;
    if (!m_dbc || m_showFrames) {
        out += Can::toText(*frame).toLatin1();
        const QString meaning = CanProtocols::describe(m_layer, *frame);
        if (!meaning.isEmpty())
            out += "  \xc2\xb7 " + meaning.toUtf8();  // 「·」
        out += "\r\n";
    }
    if (m_dbc) {
        bool any = false;
        m_dbc->decode(*frame, [&](int channel, double value) {
            if (channel >= 0 && channel < m_values.size()) {
                m_values[channel] = float(value);
                any = true;
            }
        });
        if (any) {
            QByteArray packet;
            packet.reserve(m_values.size() * 4 + 4);
            for (float value : std::as_const(m_values)) {
                char raw[4];
                std::memcpy(raw, &value, 4);
                packet.append(raw, 4);
            }
            packet.append("\x00\x00\x80\x7f", 4);
            out += packet;
        }
    }
    return out;
}
