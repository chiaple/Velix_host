// 协议插件例子：设备发 A5 + 个数 N + N 个 int16(小端) + 前面所有字节的异或，
// 中间夹着 # 开头、换行结尾的文字。编译成动态库放进插件文件夹，工具栏「协议」里选「例子数据帧(插件)」。
// 写自己的协议照着改 parse 就行：返回 needMore / frame / line / consume / skip 之一
#include <QObject>

#include "velix/velixprotocol.h"

namespace {

class ExampleParser : public VelixProtocolParser
{
public:
    VelixParseResult parse(const char *data, int size) override
    {
        if (size < 1)
            return VelixParseResult::needMore();
        if (data[0] == '#') {  // 文字：到换行为止
            for (int i = 1; i < size; ++i) {
                if (data[i] == '\n')
                    return VelixParseResult::line(i + 1, QString::fromUtf8(data + 1, i - 1).trimmed());
            }
            return size > 256 ? VelixParseResult::skip(1) : VelixParseResult::needMore();
        }
        if (quint8(data[0]) != 0xA5)
            return VelixParseResult::skip(1);
        if (size < 2)
            return VelixParseResult::needMore();
        const int count = quint8(data[1]);
        const int total = 2 + count * 2 + 1;
        if (size < total)
            return VelixParseResult::needMore();
        quint8 check = 0;
        for (int i = 0; i < total - 1; ++i)
            check ^= quint8(data[i]);
        if (check != quint8(data[total - 1]))
            return VelixParseResult::skip(1);  // 校验不对：从下一个字节重新找
        QList<double> values;
        for (int i = 0; i < count && i < 2; ++i)  // 只出前两路(channels 写了两个)
            values.append(double(qint16(quint16(quint8(data[2 + i * 2])) | quint16(quint8(data[3 + i * 2])) << 8)));
        return VelixParseResult::frame(total, values);
    }
};

class ExampleProtocolPlugin : public QObject, public VelixProtocolPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID VelixProtocolPlugin_iid)
    Q_INTERFACES(VelixProtocolPlugin)

public:
    QString type() const override { return QStringLiteral("example-frame"); }
    QString name() const override { return QStringLiteral("例子数据帧"); }
    QList<VelixChannel> channels() const override { return {{QStringLiteral("A"), QStringLiteral("mV")}, {QStringLiteral("B"), QString()}}; }
    VelixProtocolParser *createParser() const override { return new ExampleParser; }
};

} // namespace

#include "protocolplugin.moc"
