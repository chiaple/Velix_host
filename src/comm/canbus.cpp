#include "comm/canbus.h"

#include <QCoreApplication>

namespace Can {

namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("Can", text);
}

bool hexValue(const QByteArray &text, quint32 *value)
{
    bool ok = false;
    const quint32 v = text.toUInt(&ok, 16);
    if (ok)
        *value = v;
    return ok && !text.isEmpty();
}

} // namespace

std::optional<Frame> parseSlcan(const QByteArray &line)
{
    if (line.isEmpty())
        return std::nullopt;
    const char kind = line.at(0);
    if (kind != 't' && kind != 'T' && kind != 'r' && kind != 'R')
        return std::nullopt;
    Frame frame;
    frame.extended = kind == 'T' || kind == 'R';
    frame.remote = kind == 'r' || kind == 'R';
    const int idLength = frame.extended ? 8 : 3;
    if (line.size() < 1 + idLength + 1)
        return std::nullopt;
    if (!hexValue(line.mid(1, idLength), &frame.id))
        return std::nullopt;
    if (frame.id > (frame.extended ? 0x1FFFFFFFu : 0x7FFu))
        return std::nullopt;
    const char lengthChar = line.at(1 + idLength);
    if (lengthChar < '0' || lengthChar > '8')
        return std::nullopt;
    const int length = lengthChar - '0';
    if (frame.remote) {
        frame.remoteLength = length;
        return frame;
    }
    // 数据后面可能跟 4 位时间戳(有的适配器开了 Z1)，多出来的不管
    const QByteArray hex = line.mid(2 + idLength, length * 2);
    if (hex.size() != length * 2)
        return std::nullopt;
    frame.data = QByteArray::fromHex(hex);
    if (frame.data.size() != length)
        return std::nullopt;
    return frame;
}

QByteArray toSlcan(const Frame &frame)
{
    QByteArray line;
    line.append(frame.remote ? (frame.extended ? 'R' : 'r') : (frame.extended ? 'T' : 't'));
    line.append(QByteArray::number(frame.id, 16).toUpper().rightJustified(frame.extended ? 8 : 3, '0'));
    const int length = frame.remote ? frame.remoteLength : int(frame.data.size());
    line.append(char('0' + qBound(0, length, 8)));
    if (!frame.remote)
        line.append(frame.data.left(8).toHex().toUpper());
    line.append('\r');
    return line;
}

QByteArray bitrateCommand(int kbps)
{
    static const int rates[] = {10, 20, 50, 100, 125, 250, 500, 800, 1000};
    for (int i = 0; i < 9; ++i) {
        if (rates[i] == kbps)
            return QByteArray("S") + char('0' + i) + '\r';
    }
    return {};
}

std::optional<Frame> parseText(const QString &text, QString *error)
{
    auto fail = [error](const QString &message) -> std::optional<Frame> {
        if (error)
            *error = message;
        return std::nullopt;
    };
    const QString trimmed = text.trimmed();
    const qsizetype hash = trimmed.indexOf(QLatin1Char('#'));
    if (hash <= 0)
        return fail(tr("CAN 报文写成「ID#数据」，比如 123#DEADBEEF"));
    Frame frame;
    const QByteArray id = trimmed.left(hash).toLatin1();
    if (!hexValue(id, &frame.id))
        return fail(tr("ID「%1」不是十六进制").arg(QString::fromLatin1(id)));
    frame.extended = id.size() > 3 || frame.id > 0x7FF;
    if (frame.id > 0x1FFFFFFF)
        return fail(tr("ID 0x%1 太大(扩展帧最大 1FFFFFFF)").arg(frame.id, 0, 16));
    QString data = trimmed.mid(hash + 1);
    data.remove(QLatin1Char(' '));
    data.remove(QLatin1Char('.'));
    if (data.startsWith(QLatin1Char('R'), Qt::CaseInsensitive)) {
        frame.remote = true;
        bool ok = true;
        frame.remoteLength = data.size() > 1 ? data.mid(1).toInt(&ok) : 0;
        if (!ok || frame.remoteLength < 0 || frame.remoteLength > 8)
            return fail(tr("远程帧写成 ID#R 或 ID#R8"));
        return frame;
    }
    if (data.size() % 2 != 0)
        return fail(tr("数据要是整字节(两位十六进制一个字节)"));
    const QByteArray bytes = QByteArray::fromHex(data.toLatin1());
    if (bytes.size() * 2 != data.size())
        return fail(tr("数据「%1」不是十六进制").arg(data));
    if (bytes.size() > 8)
        return fail(tr("经典 CAN 一帧最多 8 个字节"));
    frame.data = bytes;
    return frame;
}

QString toText(const Frame &frame)
{
    const QString id = QString::number(frame.id, 16).toUpper().rightJustified(frame.extended ? 8 : 3, QLatin1Char('0'));
    if (frame.remote)
        return frame.remoteLength > 0 ? QStringLiteral("%1#R%2").arg(id).arg(frame.remoteLength) : id + QStringLiteral("#R");
    return id + QLatin1Char('#') + QString::fromLatin1(frame.data.toHex().toUpper());
}

} // namespace Can
