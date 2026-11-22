#pragma once

// Velix 上位机插件接口：协议插件。不依赖界面(QtCore 就够)，上位机的核心库也用这个头文件。
//
// 格式太复杂、用 JavaScript 太慢的协议(加密、压缩、几十种报文混在一起……)写成协议插件：
// 插件出现在工具栏「协议」下拉框里，选它以后设备发来的字节交给插件拆。
//
//   class MyParser : public VelixProtocolParser {
//   public:
//       VelixParseResult parse(const char *data, int size) override {
//           if (size < 4) return VelixParseResult::needMore();
//           if (data[0] != char(0xAA)) return VelixParseResult::skip(1);
//           return VelixParseResult::frame(4, {double(quint8(data[1])), double(quint8(data[2]))});
//       }
//   };
//   class MyProtocol : public QObject, public VelixProtocolPlugin {
//       Q_OBJECT
//       Q_PLUGIN_METADATA(IID VelixProtocolPlugin_iid)
//       Q_INTERFACES(VelixProtocolPlugin)
//   public:
//       QString type() const override { return "acme-frame"; }
//       QString name() const override { return "ACME 数据帧"; }
//       QList<VelixChannel> channels() const override { return {{"Speed", "rpm"}, {"Iq", "A"}}; }
//       VelixProtocolParser *createParser() const override { return new MyParser; }
//   };
// 完整例子见 examples/plugins/protocol

#include <QList>
#include <QString>
#include <QtPlugin>

#define VELIX_PROTOCOL_API_VERSION 1

struct VelixChannel
{
    QString name;
    QString unit;
};

// parse 的结果：开头这段字节是什么、占多少
struct VelixParseResult
{
    enum Kind { NeedMore, Frame, Text, Consume, Skip };
    Kind kind = NeedMore;
    int length = 0;          // Frame / Text / Consume / Skip 时占多少字节
    QList<double> values;    // Frame：按 channels() 的顺序
    QString text;            // Text：一行文字(显示在命令行，流程能等它)

    static VelixParseResult needMore() { return {}; }
    static VelixParseResult frame(int length, const QList<double> &values) { return {Frame, length, values, {}}; }
    static VelixParseResult line(int length, const QString &text) { return {Text, length, {}, text}; }
    static VelixParseResult consume(int length) { return {Consume, length, {}, {}}; }  // 有用但不出数(心跳、应答)
    static VelixParseResult skip(int length) { return {Skip, length, {}, {}}; }        // 认不出，丢掉
};

// 一个解析器对象跟一个连接走：可以在成员变量里记状态(比如分包、序号)
class VelixProtocolParser
{
public:
    virtual ~VelixProtocolParser() = default;
    // data 是还没解析的字节(最多 64 KB)，从开头看。同一段数据可能连着问两次(先探一下再取)，结果要一样
    virtual VelixParseResult parse(const char *data, int size) = 0;
};

class VelixProtocolPlugin
{
public:
    virtual ~VelixProtocolPlugin() = default;
    virtual int apiVersion() const { return VELIX_PROTOCOL_API_VERSION; }

    virtual QString type() const = 0;  // 全局唯一，比如 "acme-frame"
    virtual QString name() const = 0;  // 「协议」下拉框里显示的名字
    virtual QList<VelixChannel> channels() const = 0;
    // 每次连接(或者换协议)新建一个，上位机用完删掉
    virtual VelixProtocolParser *createParser() const = 0;
};

#define VelixProtocolPlugin_iid "xyz.chiaple.velix.ProtocolPlugin/1"
Q_DECLARE_INTERFACE(VelixProtocolPlugin, VelixProtocolPlugin_iid)
