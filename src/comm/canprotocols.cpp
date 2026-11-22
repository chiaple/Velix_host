#include "comm/canprotocols.h"

#include <QCoreApplication>

namespace CanProtocols {
namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("CanProtocols", text);
}

QString hex(quint32 value, int width)
{
    return QStringLiteral("0x%1").arg(value, width, 16, QLatin1Char('0')).toUpper().replace(QLatin1String("0X"), QLatin1String("0x"));
}

quint32 le(const QByteArray &data, int offset, int bytes)
{
    quint32 value = 0;
    for (int i = 0; i < bytes && offset + i < data.size(); ++i)
        value |= quint32(quint8(data.at(offset + i))) << (8 * i);
    return value;
}

QString nmtState(int state)
{
    switch (state) {
    case 0x00: return tr("启动(boot-up)");
    case 0x04: return tr("停止");
    case 0x05: return tr("运行");
    case 0x7F: return tr("预运行");
    default: return tr("未知状态 %1").arg(hex(quint32(state), 2));
    }
}

QString nmtCommand(int command)
{
    switch (command) {
    case 0x01: return tr("启动");
    case 0x02: return tr("停止");
    case 0x80: return tr("进入预运行");
    case 0x81: return tr("复位节点");
    case 0x82: return tr("复位通信");
    default: return tr("未知命令 %1").arg(hex(quint32(command), 2));
    }
}

// 常见的 SDO 中止代码(CiA 301)
QString sdoAbort(quint32 code)
{
    switch (code) {
    case 0x05030000: return tr("切换位不对");
    case 0x05040000: return tr("SDO 超时");
    case 0x05040001: return tr("命令字不对");
    case 0x06010000: return tr("不支持这种访问");
    case 0x06010001: return tr("只能写，不能读");
    case 0x06010002: return tr("只读，不能写");
    case 0x06020000: return tr("对象字典里没有这个对象");
    case 0x06040041: return tr("这个对象不能映射到 PDO");
    case 0x06060000: return tr("硬件错误");
    case 0x06070010: return tr("数据长度不对");
    case 0x06090011: return tr("没有这个子索引");
    case 0x06090030: return tr("值超出范围");
    case 0x08000000: return tr("一般错误");
    case 0x08000020: return tr("现在不能存取(设备状态不对)");
    case 0x08000022: return tr("设备当前状态下不能存取");
    default: return tr("中止代码 %1").arg(hex(code, 8));
    }
}

QString object(const QByteArray &data)
{
    return QStringLiteral("%1:%2").arg(hex(le(data, 1, 2), 4), hex(le(data, 3, 1), 2));
}

// 加速传输(4 字节以内)带的值：n 表示后面有几个字节没用
QString expeditedValue(const QByteArray &data)
{
    const int command = quint8(data.at(0));
    if (!(command & 0x02))
        return {};
    const int unused = (command & 0x01) ? (command >> 2) & 0x03 : 0;
    const int bytes = 4 - unused;
    const quint32 value = le(data, 4, bytes);
    return QStringLiteral(" = %1 (%2)").arg(hex(value, bytes * 2)).arg(value);
}

QString describeSdo(const Can::Frame &frame, bool request, int node)
{
    const QByteArray &d = frame.data;
    if (d.size() < 1)
        return {};
    const int specifier = quint8(d.at(0)) >> 5;
    const QString who = request ? tr("SDO 请求 → 节点 %1").arg(node) : tr("SDO 应答 ← 节点 %1").arg(node);
    if (specifier == 4 && d.size() >= 8)
        return QStringLiteral("%1 · %2 %3 · %4").arg(who, tr("中止"), object(d), sdoAbort(le(d, 4, 4)));
    if (d.size() < 4)
        return who;
    if (request) {
        switch (specifier) {
        case 1: return QStringLiteral("%1 · %2 %3%4").arg(who, tr("写"), object(d), expeditedValue(d));
        case 2: return QStringLiteral("%1 · %2 %3").arg(who, tr("读"), object(d));
        case 0: return QStringLiteral("%1 · %2").arg(who, tr("分段写"));
        case 3: return QStringLiteral("%1 · %2").arg(who, tr("分段读"));
        default: break;
        }
    } else {
        switch (specifier) {
        case 3: return QStringLiteral("%1 · %2 %3").arg(who, tr("写成功"), object(d));
        case 2: return QStringLiteral("%1 · %2 %3%4").arg(who, tr("读到"), object(d), expeditedValue(d));
        case 1: return QStringLiteral("%1 · %2").arg(who, tr("分段写确认"));
        case 0: return QStringLiteral("%1 · %2").arg(who, tr("分段读数据"));
        default: break;
        }
    }
    return who;
}

QString pgnName(quint32 pgn)
{
    switch (pgn) {
    case 59392: return QStringLiteral("ACKM");
    case 59904: return tr("请求(Request)");
    case 60160: return tr("TP.DT(多包数据)");
    case 60416: return tr("TP.CM(多包连接)");
    case 60928: return tr("地址声明(Address Claimed)");
    case 61443: return QStringLiteral("EEC2");
    case 61444: return QStringLiteral("EEC1");
    case 65226: return tr("DM1(当前故障码)");
    case 65262: return tr("ET1(发动机温度)");
    case 65263: return tr("EFL/P1(液位 / 压力)");
    case 65265: return tr("CCVS(车速)");
    case 65266: return tr("LFE(燃油经济性)");
    case 65269: return tr("AMB(环境条件)");
    case 65270: return tr("IC1(进气)");
    default: return {};
    }
}

// 几个最常看的 PGN 直接算出物理值(SAE J1939-71)；0xFF / 0xFFFF 表示「没有」
QString pgnValues(quint32 pgn, const QByteArray &d)
{
    auto byte = [&](int i) { return i < d.size() ? int(quint8(d.at(i))) : 0xFF; };
    auto word = [&](int i) { return i + 1 < d.size() ? int(le(d, i, 2)) : 0xFFFF; };
    QStringList parts;
    switch (pgn) {
    case 61444:  // EEC1：第 4、5 字节转速 0.125 rpm/bit
        if (word(3) < 0xFB00)
            parts << tr("转速 %1 rpm").arg(word(3) * 0.125, 0, 'f', 1);
        if (byte(2) < 0xFB)
            parts << tr("实际扭矩 %1 %").arg(byte(2) - 125);
        break;
    case 61443:  // EEC2：第 2 字节油门踏板 0.4 %/bit
        if (byte(1) < 0xFB)
            parts << tr("油门 %1 %").arg(byte(1) * 0.4, 0, 'f', 1);
        break;
    case 65262:  // ET1：第 1 字节冷却液温度，偏移 −40 °C
        if (byte(0) < 0xFB)
            parts << tr("水温 %1 °C").arg(byte(0) - 40);
        break;
    case 65265:  // CCVS：第 2、3 字节车速 1/256 km/h
        if (word(1) < 0xFB00)
            parts << tr("车速 %1 km/h").arg(word(1) / 256.0, 0, 'f', 1);
        break;
    case 65263:  // EFL/P1：第 4 字节机油压力 4 kPa/bit
        if (byte(3) < 0xFB)
            parts << tr("机油压力 %1 kPa").arg(byte(3) * 4);
        break;
    case 65269:  // AMB：第 4、5 字节环境温度 0.03125 °C/bit，偏移 −273
        if (word(3) < 0xFB00)
            parts << tr("环境温度 %1 °C").arg(word(3) * 0.03125 - 273.0, 0, 'f', 1);
        break;
    case 59904:  // 请求：前 3 字节是要的 PGN
        if (d.size() >= 3)
            parts << tr("要 PGN %1").arg(le(d, 0, 3));
        break;
    default:
        break;
    }
    return parts.join(QStringLiteral("，"));
}

} // namespace

QString layerKey(Layer layer)
{
    switch (layer) {
    case Layer::CanOpen: return QStringLiteral("canopen");
    case Layer::J1939: return QStringLiteral("j1939");
    case Layer::None: break;
    }
    return QStringLiteral("none");
}

Layer layerFromKey(const QString &key)
{
    if (key == QLatin1String("canopen"))
        return Layer::CanOpen;
    if (key == QLatin1String("j1939"))
        return Layer::J1939;
    return Layer::None;
}

QString describe(Layer layer, const Can::Frame &frame)
{
    switch (layer) {
    case Layer::CanOpen: return describeCanOpen(frame);
    case Layer::J1939: return describeJ1939(frame);
    case Layer::None: break;
    }
    return {};
}

QString describeCanOpen(const Can::Frame &frame)
{
    if (frame.extended || frame.id > 0x7FF)
        return {};
    const quint32 function = frame.id & 0x780;
    const int node = int(frame.id & 0x7F);
    const QByteArray &d = frame.data;
    if (frame.remote)
        return frame.id >= 0x700 ? tr("节点守护请求 → 节点 %1").arg(node) : tr("远程帧(请求 PDO)");
    switch (function) {
    case 0x000:
        if (frame.id == 0 && d.size() >= 2) {
            const int target = quint8(d.at(1));
            return tr("NMT · %1 · %2").arg(nmtCommand(quint8(d.at(0))),
                                           target == 0 ? tr("所有节点") : tr("节点 %1").arg(target));
        }
        return {};
    case 0x080:
        if (node == 0)
            return QStringLiteral("SYNC");
        if (d.size() >= 3) {
            const quint32 code = le(d, 0, 2);
            return code == 0 ? tr("EMCY · 节点 %1 · 故障清除").arg(node)
                             : tr("EMCY · 节点 %1 · 故障码 %2，错误寄存器 %3").arg(node).arg(hex(code, 4), hex(quint8(d.at(2)), 2));
        }
        return tr("EMCY · 节点 %1").arg(node);
    case 0x100:
        return node == 0 ? tr("TIME(时间戳)") : QString();
    case 0x180: case 0x280: case 0x380: case 0x480:
        return tr("TPDO%1 · 节点 %2").arg((function - 0x180) / 0x100 + 1).arg(node);
    case 0x200: case 0x300: case 0x400: case 0x500:
        return tr("RPDO%1 · 节点 %2").arg((function - 0x200) / 0x100 + 1).arg(node);
    case 0x580:
        return describeSdo(frame, false, node);
    case 0x600:
        return describeSdo(frame, true, node);
    case 0x700:
        if (d.size() >= 1)
            return tr("心跳 · 节点 %1 · %2").arg(node).arg(nmtState(quint8(d.at(0)) & 0x7F));
        return tr("心跳 · 节点 %1").arg(node);
    default:
        break;
    }
    if (frame.id == 0x7E4 || frame.id == 0x7E5)
        return frame.id == 0x7E5 ? tr("LSS 请求") : tr("LSS 应答");
    return {};
}

J1939Id splitJ1939(quint32 id)
{
    J1939Id result;
    result.priority = int((id >> 26) & 0x07);
    const quint32 dataPage = (id >> 24) & 0x03;  // EDP + DP
    const quint32 format = (id >> 16) & 0xFF;     // PF
    const quint32 specific = (id >> 8) & 0xFF;    // PS
    result.source = int(id & 0xFF);
    if (format < 240) {  // PDU1：PS 是目标地址，不算进 PGN
        result.pgn = (dataPage << 16) | (format << 8);
        result.destination = int(specific);
    } else {             // PDU2：广播，PS 是 PGN 的一部分
        result.pgn = (dataPage << 16) | (format << 8) | specific;
        result.destination = 0xFF;
    }
    return result;
}

QString describeJ1939(const Can::Frame &frame)
{
    if (!frame.extended)
        return {};
    const J1939Id id = splitJ1939(frame.id);
    QString text = tr("PGN %1").arg(id.pgn);
    const QString name = pgnName(id.pgn);
    if (!name.isEmpty())
        text += QStringLiteral(" %1").arg(name);
    text += tr(" · 源 %1").arg(hex(quint32(id.source), 2));
    if (id.destination != 0xFF)
        text += tr(" → %1").arg(hex(quint32(id.destination), 2));
    text += tr(" · 优先级 %1").arg(id.priority);
    const QString values = pgnValues(id.pgn, frame.data);
    if (!values.isEmpty())
        text += QStringLiteral(" · ") + values;
    return text;
}

} // namespace CanProtocols
