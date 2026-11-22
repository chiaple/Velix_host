#include "comm/pluginprotocol.h"

PluginProtocolParser::PluginProtocolParser(const VelixProtocolPlugin *plugin)
    : m_name(plugin->name())
    , m_parser(plugin->createParser())
{
    for (const VelixChannel &channel : plugin->channels())
        m_channels.append({channel.name, channel.unit});
}

VelixParseResult PluginProtocolParser::parse(QByteArrayView data) const
{
    const QByteArrayView view = data.first(std::min(data.size(), kMaxBytes));
    if (m_hasCache && m_cachedInput == view)
        return m_cached;
    VelixParseResult result = m_parser ? m_parser->parse(view.data(), int(view.size())) : VelixParseResult::skip(int(view.size()));
    // 插件写错了长度：按「认不出一个字节」处理，不让解码器卡死或者越界
    if (result.kind != VelixParseResult::NeedMore && (result.length <= 0 || result.length > view.size()))
        result = VelixParseResult::skip(1);
    m_cachedInput = view.toByteArray();
    m_cached = result;
    m_hasCache = true;
    return result;
}

Match PluginProtocolParser::probe(QByteArrayView data) const
{
    const VelixParseResult result = parse(data);
    if (result.kind == VelixParseResult::NeedMore)
        return {data.size() >= kMaxBytes ? Match::NoMatch : Match::NeedMore, 0};
    return {Match::Strong, result.length};
}

Message PluginProtocolParser::take(QByteArrayView data, qsizetype length)
{
    Q_UNUSED(length)
    const VelixParseResult result = parse(data);
    m_hasCache = false;
    Message message;
    switch (result.kind) {
    case VelixParseResult::Frame:
        message.kind = Message::Kind::Frame;
        for (const double value : result.values)
            message.values.append(float(value));
        break;
    case VelixParseResult::Text:
        message.kind = Message::Kind::Text;
        message.text = result.text;
        break;
    default:
        message.kind = Message::Kind::Discarded;
        break;
    }
    return message;
}
