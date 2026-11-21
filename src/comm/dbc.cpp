#include "comm/dbc.h"

#include <QCoreApplication>
#include <QFile>
#include <QRegularExpression>
#include <QSet>

#include <cmath>

namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("Dbc", text);
}

quint64 key(quint32 id, bool extended)
{
    return (quint64(extended) << 32) | id;
}

} // namespace

bool Dbc::load(const QString &path, QString *error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = tr("打不开 %1：%2").arg(path, file.errorString());
        return false;
    }
    const QByteArray bytes = file.readAll();
    // .dbc 多半是 UTF-8 或 GBK / Latin-1(老工具导出的)：UTF-8 解不了就按 Latin-1，至少 ID、位置不会错
    QString text = QString::fromUtf8(bytes);
    if (text.contains(QChar::ReplacementCharacter))
        text = QString::fromLatin1(bytes);
    return parse(text, error);
}

bool Dbc::parse(const QString &text, QString *error)
{
    m_messages.clear();
    m_channels.clear();
    m_byId.clear();
    // BO_ 2364540158 EEC1: 8 Vector__XXX
    static const QRegularExpression messagePattern(QStringLiteral(R"RE(^\s*BO_\s+(\d+)\s+(\w+)\s*:\s*(\d+))RE"));
    //  SG_ EngineSpeed m1 : 24|16@1+ (0.125,0) [0|8031.875] "rpm" Vector__XXX
    static const QRegularExpression signalPattern(QStringLiteral(
        R"RE(^\s*SG_\s+(\w+)\s*(M|m\d+)?\s*:\s*(\d+)\|(\d+)@([01])([+-])\s*\(\s*([^,\s]+)\s*,\s*([^)\s]+)\s*\)\s*\[[^\]]*\]\s*"([^"]*)")RE"));
    Message *current = nullptr;
    int lineNumber = 0;
    for (const QString &line : text.split(QLatin1Char('\n'))) {
        ++lineNumber;
        const auto message = messagePattern.match(line);
        if (message.hasMatch()) {
            Message m;
            const quint64 raw = message.captured(1).toULongLong();
            m.extended = (raw & 0x80000000ull) != 0;
            m.id = quint32(raw & 0x1FFFFFFFull);
            m.name = message.captured(2);
            m_messages.append(m);
            current = &m_messages.last();
            continue;
        }
        const auto sig = signalPattern.match(line);
        if (sig.hasMatch()) {
            if (!current)
                continue;  // 没有所属报文的信号：跳过
            Signal s;
            s.name = sig.captured(1);
            const QString mux = sig.captured(2);
            s.multiplexor = mux == QLatin1String("M");
            if (mux.startsWith(QLatin1Char('m')))
                s.multiplexValue = mux.mid(1).toInt();
            s.startBit = sig.captured(3).toInt();
            s.length = sig.captured(4).toInt();
            s.intel = sig.captured(5) == QLatin1String("1");
            s.isSigned = sig.captured(6) == QLatin1String("-");
            bool ok1 = false, ok2 = false;
            s.factor = sig.captured(7).toDouble(&ok1);
            s.offset = sig.captured(8).toDouble(&ok2);
            s.unit = sig.captured(9);
            if (!ok1 || !ok2 || s.length < 1 || s.length > 64 || s.startBit < 0 || s.startBit > 63) {
                if (error)
                    *error = tr("第 %1 行的信号写得不对：%2").arg(lineNumber).arg(line.trimmed());
                continue;
            }
            current->signalList.append(s);
            continue;
        }
        if (!line.startsWith(QLatin1Char(' ')) && !line.startsWith(QLatin1Char('\t')))
            current = nullptr;  // 下一段(不是缩进的 SG_)：报文结束
    }
    // 没有信号的报文(比如 VECTOR__INDEPENDENT_SIG_MSG)不要
    QList<Message> kept;
    for (const Message &m : std::as_const(m_messages)) {
        if (!m.signalList.isEmpty())
            kept.append(m);
    }
    m_messages = kept;
    if (m_messages.isEmpty()) {
        if (error && error->isEmpty())
            *error = tr("没找到带信号的报文(BO_ / SG_)，不是 .dbc 文件？");
        return false;
    }
    // 排通道：同名信号写成「报文.信号」
    QHash<QString, int> counts;
    for (const Message &m : std::as_const(m_messages)) {
        for (const Signal &s : m.signalList)
            ++counts[s.name];
    }
    for (int mi = 0; mi < m_messages.size(); ++mi) {
        Message &m = m_messages[mi];
        m_byId.insert(key(m.id, m.extended), mi);
        for (Signal &s : m.signalList) {
            s.channel = int(m_channels.size());
            m_channels.append({counts.value(s.name) > 1 ? m.name + QLatin1Char('.') + s.name : s.name, s.unit});
        }
    }
    return true;
}

double Dbc::rawValue(const Signal &signal, const QByteArray &data, bool *ok)
{
    const int bits = int(data.size()) * 8;
    auto bitAt = [&](int bit) { return (quint8(data.at(bit / 8)) >> (bit % 8)) & 1; };
    quint64 raw = 0;
    if (signal.intel) {
        // 小端：起始位是最低位，往高位数
        if (signal.startBit + signal.length > bits) {
            if (ok)
                *ok = false;
            return 0.0;
        }
        for (int i = signal.length - 1; i >= 0; --i)
            raw = (raw << 1) | quint64(bitAt(signal.startBit + i));
    } else {
        // 大端(Motorola)：起始位是最高位，DBC 的位编号是「锯齿」：一个字节里往低位走，走到 bit 0 跳到下一个字节的 bit 7
        int bit = signal.startBit;
        for (int i = 0; i < signal.length; ++i) {
            if (bit < 0 || bit >= bits) {
                if (ok)
                    *ok = false;
                return 0.0;
            }
            raw = (raw << 1) | quint64(bitAt(bit));
            bit = bit % 8 == 0 ? bit + 15 : bit - 1;
        }
    }
    if (ok)
        *ok = true;
    if (signal.isSigned && signal.length < 64 && (raw >> (signal.length - 1)) & 1)
        return double(qint64(raw) - (qint64(1) << signal.length));
    if (signal.isSigned && signal.length == 64)
        return double(qint64(raw));
    return double(raw);
}

bool Dbc::decode(const Can::Frame &frame, const std::function<void(int, double)> &write) const
{
    const auto found = m_byId.constFind(key(frame.id, frame.extended));
    if (found == m_byId.cend() || frame.remote)
        return false;
    const Message &message = m_messages.at(*found);
    // 先找复用信号的值
    int mux = -1;
    for (const Signal &s : message.signalList) {
        if (s.multiplexor) {
            bool ok = false;
            const double raw = rawValue(s, frame.data, &ok);
            if (ok)
                mux = int(raw);
        }
    }
    for (const Signal &s : message.signalList) {
        if (s.multiplexValue >= 0 && s.multiplexValue != mux)
            continue;
        bool ok = false;
        const double raw = rawValue(s, frame.data, &ok);
        if (ok)
            write(s.channel, raw * s.factor + s.offset);
    }
    return true;
}
