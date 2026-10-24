#include "comm/streamdecoder.h"

namespace {

// 有解析器在等数据时，最多攒这么多字节；再多还认不出来，说明开头是垃圾数据
constexpr qsizetype kMaxPending = 4096;

} // namespace

StreamDecoder::StreamDecoder(QObject *parent)
    : QObject(parent)
{
}

void StreamDecoder::setMode(Mode mode)
{
    m_mode = mode;
    reset();
}

void StreamDecoder::reset()
{
    m_buffer.clear();
    m_justFloat.reset();
    m_textLine.reset();
}

void StreamDecoder::discardPending()
{
    m_buffer.clear();
}

QList<ProtocolParser *> StreamDecoder::activeParsers()
{
    switch (m_mode) {
    case Mode::JustFloatOnly:
        return {&m_justFloat};
    case Mode::TextOnly:
        return {&m_textLine};
    case Mode::Auto:
        break;
    }
    return {&m_justFloat, &m_textLine};
}

void StreamDecoder::feed(QByteArrayView bytes)
{
    m_stats.bytes += bytes.size();
    m_buffer.append(bytes);

    const QList<ProtocolParser *> parsers = activeParsers();
    QList<QList<float>> frames;
    qsizetype pos = 0;  // 已经处理到缓冲区的哪里

    while (pos < m_buffer.size()) {
        const QByteArrayView rest(m_buffer.constData() + pos, m_buffer.size() - pos);

        ProtocolParser *chosen = nullptr;
        Match best;
        bool needMore = false;
        for (ProtocolParser *parser : parsers) {
            const Match match = parser->probe(rest);
            if (match.status == Match::Strong) {
                chosen = parser;
                best = match;
                break;
            }
            if (match.status == Match::Weak && (!chosen || match.length < best.length)) {
                chosen = parser;
                best = match;
            }
            if (match.status == Match::NeedMore)
                needMore = true;
        }

        if (chosen) {
            Message message = chosen->take(rest, best.length);
            pos += best.length;

            switch (message.kind) {
            case Message::Kind::Frame:
                frames.append(std::move(message.values));  // move：直接把数组交出去，不拷贝
                ++m_stats.frames;
                break;
            case Message::Kind::Text:
                // 空行(比如 \r 和 \n 分成两批到时多出来的那个 \n)不显示，也不算一行
                if (!message.text.isEmpty()) {
                    ++m_stats.lines;
                    emit textReceived(message.text);
                }
                break;
            case Message::Kind::ChannelInfo:
                emit channelInfoReceived(message.channels);
                break;
            case Message::Kind::Discarded:
                m_stats.unknownBytes += best.length;
                break;
            }
            continue;
        }

        // 有解析器在等数据，而且攒的还不算多：先停下，等下一批字节
        if (needMore && rest.size() < kMaxPending)
            break;

        // 谁都不认识开头这个字节：跳过它，从下一个字节重新判断
        ++pos;
        ++m_stats.unknownBytes;
    }

    m_buffer.remove(0, pos);  // 处理完的字节一次性删掉，剩下的留到下一批

    if (!frames.isEmpty())
        emit framesDecoded(frames);
}
