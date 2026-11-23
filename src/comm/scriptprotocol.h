#pragma once

#include <QByteArray>
#include <QJSValue>
#include <QList>
#include <QString>

#include <memory>

#include "comm/protocolparser.h"

class QJSEngine;
class ScriptWatchdog;
struct CustomProtocolDefinition;

// 自定义协议的第三种写法(format = script)：表单、文本模板描述不了的格式(变长、几种帧混在一起、要先解密……)，
// 用户写一个 JavaScript 函数 parse(bytes)：bytes 是还没解析的字节(Uint8Array，从这一帧可能的开头算起)，
// 返回：
//   {length: n, values: [1.5, 2] 或 {Speed: 1500}}  开头 n 个字节是一帧数据(按 channels 的顺序 / 名字)
//   {length: n, text: "..."}                        开头 n 个字节是一行文字(显示在命令行)
//   {length: n}                                     开头 n 个字节有用但不出数(心跳、应答)，吃掉
//   {length: n, static: {模式: 2, "转速[rpm]": 1500}} 开头 n 个字节是静态通道(变了才发的值，见 ChannelStore::setStaticValues)
//   {skip: n}                                       开头 n 个字节认不出，丢掉(计入「未识别」)
//   不返回(undefined / null)                        还没收全，等更多数据
// 脚本里还能用一组小函数：u8 / i8、u16le / u16be / i16le / i16be、u32* / i32*、f32* / f64*(取数)，
// sum8 / xor8 / crc8 / crc16modbus / crc16ccitt(校验)，find(找帧头)，ascii(转文字)。
// 跟 function 一样放在看门狗下面跑(超过 100 ms 打断)，出错时这段数据当认不出，原因在 lastError()
class ScriptProtocolParser : public ProtocolParser
{
public:
    explicit ScriptProtocolParser(const CustomProtocolDefinition &definition);
    ~ScriptProtocolParser() override;

    // 一次 parse 的结果(解析测试也用)
    struct Result
    {
        enum Kind { NeedMore, Skip, Frame, Text, Consume, Error, Static };
        Kind kind = NeedMore;
        qsizetype length = 0;
        QList<float> values;            // Frame：各通道；Static：跟 staticNames 一一对应
        QList<ChannelMeta> staticNames;  // Static(返回了 static)：静态通道的名字、单位
        QString text;
        QString error;
    };
    Result parse(QByteArrayView data) const;

    Match probe(QByteArrayView data) const override;
    Message take(QByteArrayView data, qsizetype length) override;
    qsizetype maxPendingBytes() const override { return kMaxBytes; }
    QString displayName() const override { return m_name; }
    QString lastError() const { return m_lastError; }
    bool isReady() const { return m_ready; }

    // 只编译看看：语法错误、没写 parse 都报出来
    static bool check(const QString &code, QString *error);

    static constexpr qsizetype kMaxBytes = 65536;  // 一次最多交给脚本这么多字节

private:
    QString m_name;
    QList<ChannelMeta> m_channels;
    std::unique_ptr<QJSEngine> m_engine;
    std::unique_ptr<ScriptWatchdog> m_watchdog;
    QJSValue m_parse;
    bool m_ready = false;
    mutable QString m_lastError;
    // probe 完紧接着 take 同一段数据：记住上一次的输入和结果，不用再跑一遍脚本
    mutable QByteArray m_cachedInput;
    mutable Result m_cachedResult;
    mutable bool m_hasCache = false;
};
