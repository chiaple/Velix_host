#pragma once

#include "automation/bytepattern.h"
#include "comm/modbussource.h"
#include "data/channelstore.h"
#include "data/commandstore.h"

#include <QComboBox>
#include <QLineEdit>
#include <cmath>

namespace ControlFeedback {

// 二进制指令要求整帧匹配，先核对固定字节和校验，再按占位符类型反算数值。
inline QString hexValue(const QByteArray &data, const Command &command)
{
    Automation::BytePattern pattern;
    if (!command.hasPlaceholder(QStringLiteral("value"))
        || !Automation::BytePattern::parse(command.content, &pattern))
        return {};
    const int size = pattern.maxLength();
    if (data.size() != size + Checksum::size(command.checksum))
        return {};
    const QByteArrayView body(data.constData(), size);
    const auto match = pattern.find(body);
    if (match.start != 0 || match.length != size)
        return {};
    if (command.checksum != Checksum::Type::None) {
        const auto from = qBound(0, command.checksumFrom, size);
        const auto sum = Checksum::compute(command.checksum, body.sliced(from));
        if (!data.endsWith(Checksum::encode(sum, Checksum::size(command.checksum), command.checksumBigEndian)))
            return {};
    }
    const auto fields = pattern.captures(match, body);
    if (fields.size() != 1 || fields.first().first != QLatin1String("value"))
        return {};
    bool ok = false;
    const auto value = fields.first().second.toDouble(&ok);
    return ok && std::isfinite(value) ? fields.first().second : QString();
}

// 用同一份连接配置解析实际命令和填值后的模板。比较完整 PDU，避免跨站、跨地址或倍率不同的误同步。
inline QString modbusValue(const QString &line, QString pattern, const ModbusConfig &config)
{
    using namespace Modbus;
    const auto fields = pattern.split(QLatin1Char(' '));
    const int valueIndex = fields.value(1).startsWith(QLatin1Char('@')) ? 3 : 2;
    if (fields.value(valueIndex) != QLatin1String("${value}"))
        return {};
    QString error;
    CommandRequest sent, bound;
    if (!parseCommand(line, config.points, &sent, &error, config.addressBase)
        || sent.kind != CommandRequest::Kind::Write || sent.value.contains(QLatin1Char(',')))
        return {};
    pattern.replace(QStringLiteral("${value}"), sent.value);
    if (!parseCommand(pattern, config.points, &bound, &error, config.addressBase)
        || bound.kind != CommandRequest::Kind::Write || bound.pdu != sent.pdu)
        return {};
    const auto station = [&](int id) { return id < 0 ? int(config.slave) : id; };
    if (station(sent.slave) != station(bound.slave))
        return {};
    const QString value = sent.value.startsWith(QLatin1String("0x"), Qt::CaseInsensitive)
                              ? QString::number(sent.value.mid(2).toLongLong(nullptr, 16)) : sent.value;
    if (sent.point.isBit())
        return value.toDouble() != 0 ? QStringLiteral("1") : QStringLiteral("0");
    return value;
}

// 只接受含一个数值占位符的完整文本指令。允许空格和制表符数量不同，
// 不把另一条命令里的子串、二进制数据或非有限值当成设定值。
inline QString commandValue(const QByteArray &data, const CommandStore *commands,
                            const QString &id, const QString &custom = {}, const ModbusConfig *modbus = nullptr)
{
    QString pattern = custom;
    if (!id.isEmpty()) {
        const int index = commands ? commands->indexOf(id) : -1;
        if (index < 0)
            return {};
        if (commands->at(index).format == Command::Format::Hex)
            return hexValue(data, commands->at(index));
        pattern = commands->at(index).content;
    }
    const QString token = QStringLiteral("${value}");
    if (pattern.count(token) != 1 || !data.isValidUtf8() || data.contains('\0'))
        return {};
    QString line = QString::fromUtf8(data).trimmed();
    pattern = pattern.trimmed();
    if (line.contains('\n') || line.contains('\r') || pattern.contains('\n') || pattern.contains('\r'))
        return {};
    line = line.simplified();
    pattern = pattern.simplified();
    if (modbus)
        return modbusValue(line, pattern, *modbus);
    const auto pos = pattern.indexOf(token);
    const QString prefix = pattern.left(pos);
    const QString suffix = pattern.mid(pos + token.size());
    if (!line.startsWith(prefix) || !line.endsWith(suffix) || line.size() <= prefix.size() + suffix.size())
        return {};
    const QString text = line.mid(prefix.size(), line.size() - prefix.size() - suffix.size()).trimmed();
    bool ok = false;
    const double number = text.toDouble(&ok);
    return ok && std::isfinite(number) ? text : QString();
}

// 逐键终端只观察已发出的字节，不改变发包。遇到光标移动等无法还原的编辑操作就跳过该行。
inline QList<QByteArray> terminalLines(QByteArray &pending, const QByteArray &bytes)
{
    QList<QByteArray> lines;
    for (const char c : bytes) {
        if (c == '\r' || c == '\n') {
            if (!pending.isEmpty() && !pending.startsWith('\0'))
                lines.append(pending);
            pending.clear();
        } else if (c == '\x03' || c == '\x15') { // Ctrl+C / Ctrl+U
            pending.clear();
        } else if (pending.startsWith('\0')) {
            continue;
        } else if (c == '\b' || c == '\x7f') {
            if (!pending.isEmpty()) {
                while (pending.size() > 1 && (pending.back() & 0xc0) == 0x80)
                    pending.chop(1);
                pending.chop(1);
            }
        } else if (static_cast<unsigned char>(c) < 32 || pending.size() >= 1024) {
            pending = QByteArray(1, '\0');
        } else {
            pending.append(c);
        }
    }
    return lines;
}

// 静态通道按设备原名匹配。序号、别名以及设备发送各项的顺序都可能变化。
inline QComboBox *channelEditor(QWidget *parent, const ChannelStore *store, const QString &name)
{
    auto *box = new QComboBox(parent);
    box->setObjectName("feedbackChannel");
    box->setEditable(true);
    box->setInsertPolicy(QComboBox::NoInsert);
    box->addItem(QString());
    if (store) {
        for (int i = 0; i < store->count(); ++i) {
            const auto &channel = store->channel(i);
            if (channel.staticChannel)
                box->addItem(channel.deviceName);
        }
    }
    box->setCurrentText(name);
    box->lineEdit()->setPlaceholderText(QObject::tr("不绑定，可选择或输入静态通道名"));
    box->setToolTip(QObject::tr("填写 #VAL 中的原始名称，不含单位，例如「目标转速」。收到反馈后同步显示和共享变量，不重发指令。清空取消绑定。"));
    return box;
}

inline QString currentValue(const ChannelStore *store, const QString &name)
{
    if (!store || name.isEmpty())
        return {};
    for (int i = 0; i < store->count(); ++i) {
        const auto &channel = store->channel(i);
        if (channel.staticChannel && !channel.stale && channel.deviceName == name && std::isfinite(channel.heldValue))
            return QString::number(channel.heldValue, 'g', 7);
    }
    return {};
}
} // namespace ControlFeedback
