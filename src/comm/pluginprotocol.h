#pragma once

#include <QByteArray>

#include <memory>

#include "comm/protocolparser.h"
#include "velix/velixprotocol.h"

// 协议插件(velixprotocol.h)接进解码器：StreamDecoder 照常 probe / take，实际交给插件的 parse
class PluginProtocolParser : public ProtocolParser
{
public:
    explicit PluginProtocolParser(const VelixProtocolPlugin *plugin);

    Match probe(QByteArrayView data) const override;
    Message take(QByteArrayView data, qsizetype length) override;
    qsizetype maxPendingBytes() const override { return kMaxBytes; }
    QString displayName() const override { return m_name; }
    QList<ChannelMeta> channels() const { return m_channels; }

    static constexpr qsizetype kMaxBytes = 65536;

private:
    VelixParseResult parse(QByteArrayView data) const;

    QString m_name;
    QList<ChannelMeta> m_channels;
    std::unique_ptr<VelixProtocolParser> m_parser;
    // probe 完紧接着 take 同一段：用上一次的结果，不让插件再拆一遍
    mutable QByteArray m_cachedInput;
    mutable VelixParseResult m_cached;
    mutable bool m_hasCache = false;
};
