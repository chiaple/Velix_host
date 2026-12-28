#include "comm/streamdecoder.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QTimer>

#include <algorithm>
#include <cstring>
#include <utility>

#include "data/framelog.h"

namespace {

// 终端里常见的字节：文字(含 UTF-8)、Tab、回车换行、退格、响铃、ESC(颜色、光标控制序列的开头)。
// 波形帧里几乎总有 0x00 这类不在其中的字节
bool isTerminalByte(char c)
{
    const uchar u = uchar(c);
    return u >= 0x20 || u == '\t' || u == '\r' || u == '\n' || u == 0x08 || u == 0x07 || u == 0x1b;
}

} // namespace

StreamDecoder::StreamDecoder(QObject *parent)
    : QObject(parent)
    , m_idleTimer(new QTimer(this))
{
    m_idleTimer->setSingleShot(true);
    m_idleTimer->setInterval(m_idleFlushMs);
    connect(m_idleTimer, &QTimer::timeout, this, &StreamDecoder::onIdle);
}

void StreamDecoder::setIdleFlushMs(int ms)
{
    m_idleFlushMs = qMax(0, ms);
    // 0：没换行的文字不提前交出去。但"停了一会儿就跳过开头的垃圾字节"照样要做，按默认的时间算
    m_idleTimer->setInterval(m_idleFlushMs > 0 ? m_idleFlushMs : kIdleFlushMs);
}

void StreamDecoder::onIdle()
{
    // 定时器迟到了很多：不是设备停了，是界面线程卡住了一阵(画图、拖动)，后面的字节可能还排着队没交过来。
    // 这时候当成「停了」会把手里半截的波形帧当乱码跳过、半截的说明行当一整行交出去，
    // 跟后面来的接不上。再等一轮：真停了的话下一次准时到
    const qint64 late = m_lastFeed.isValid() ? m_lastFeed.elapsed() - m_idleTimer->interval() : 0;
    if (late > kLateToleranceMs) {
        m_lastFeed.restart();
        m_idleTimer->start();
        return;
    }
    process(true);
    if (m_idleFlushMs > 0)
        flushIdleText();
}

void StreamDecoder::setMode(Mode mode)
{
    m_mode = mode;
    reset();
}

void StreamDecoder::setCustomParser(std::unique_ptr<ProtocolParser> parser)
{
    m_custom = std::move(parser);
    reset();  // 换了解析器，旧格式留下的半截数据不能再用
}

void StreamDecoder::setDescriptorSyntax(const DescriptorSyntax &syntax)
{
    m_syntax = syntax;
    m_descriptor.setSyntax(syntax);
    m_textLine.setSyntax(syntax);
}

void StreamDecoder::setTerminalPassthrough(bool on)
{
    m_passthrough = on;
    m_passed = m_buffer.size();  // 切换前攒着的不补交，免得半截东西突然冒出来
}

// 把 m_buffer 里 [from, to) 还没交过的部分加到 out
void StreamDecoder::passThrough(qsizetype from, qsizetype to, QByteArray &out)
{
    from = qMax(from, m_passed);
    if (!m_passthrough || from >= to)
        return;
    out.append(m_buffer.constData() + from, to - from);
    m_passed = to;
}

void StreamDecoder::reset()
{
    discardPending();
    m_justFloat.reset();
    m_textLine.reset();
    if (m_custom)
        m_custom->reset();
}

void StreamDecoder::discardPending()
{
    ++m_bufferGeneration;
    m_idleTimer->stop();
    m_passed = 0;
    m_buffer.clear();
    m_lineOpen = false;
}

// 这一行是不是乱码：有认不出的字符(凑不成合法 UTF-8 的字节，解码后是 U+FFFD「◆」)，而且
//   - 占四分之一及以上，或者
//   - 这一行很短(12 个字以内)：二进制里碰巧像文字的片段大多是 "◆?}?u?=" 这种几个字的短行
// 协议选错(比如二进制波形帧却选了「仅文字」)时会冒出一堆这样的行，显示出来既没用又会把命令行刷得很卡。
// 正常文字(英文、中文)不会有这种字符；长的正常行里偶尔夹一两个也照常显示
static bool looksLikeGarbage(const QString &line)
{
    constexpr qsizetype kShortLine = 12;
    const qsizetype bad = line.count(QChar(QChar::ReplacementCharacter));
    return bad > 0 && (bad * 4 >= line.size() || line.size() <= kShortLine);
}

void StreamDecoder::flushIdleText()
{
    // 自定义协议可能是二进制帧，半截数据不能当文字交出去（JustFloat 同理）
    if (m_buffer.isEmpty() || m_mode == Mode::JustFloatOnly
        || (m_mode == Mode::Custom && !(m_custom && m_custom->producesText())))
        return;
    // 只交出确实是文字的：半截的波形帧里几乎总有 0x00 这类控制字节，不能当成文字显示
    const bool text = std::all_of(m_buffer.cbegin(), m_buffer.cend(), [](char c) {
        const uchar u = uchar(c);
        return u == '\t' || u == '\r' || (u >= 0x20 && u != 0x7f);
    });
    if (!text)
        return;
    const QString line = QString::fromUtf8(m_buffer).remove(QLatin1Char('\r'));
    const qsizetype bytes = m_buffer.size();
    m_buffer.clear();
    m_passed = 0;  // 全是文字的话收到时早就交给终端了
    if (line.isEmpty())
        return;
    if (looksLikeGarbage(line)) {
        m_stats.unknownBytes += bytes;  // 乱码：不显示，算进「未识别」
        return;
    }
    ++m_stats.lines;
    m_lineOpen = true;
    emit textDisplayed(line, false);  // 还没换行：命令行接着这一行显示
    emit textReceived(line);
}

QList<ProtocolParser *> StreamDecoder::activeParsers()
{
    switch (m_mode) {
    case Mode::JustFloatOnly:
        return {&m_descriptor, &m_justFloat};
    case Mode::TextOnly:
        return {&m_textLine};
    case Mode::Custom:
        if (m_custom)
            return {&m_descriptor, m_custom.get()};
        break;  // 没设解析器：退回自动识别
    case Mode::Auto:
        break;
    }
    return {&m_image, &m_justFloat, &m_textLine};
}

void StreamDecoder::feed(QByteArrayView bytes)
{
    m_stats.bytes += bytes.size();
    m_buffer.append(bytes);
    m_lastFeed.restart();
    process(false);

    // 还剩半截：重新开始计时，这么久没有新数据就按收完了再过一遍(见 onIdle)
    if (m_buffer.isEmpty())
        m_idleTimer->stop();
    else
        m_idleTimer->start();
}

void StreamDecoder::process(bool settled)
{
    // 流程收到文字后可能立即开始传输并调用 discardPending()，旧位置和指针随即失效。
    const auto generation = m_bufferGeneration;
    ProtocolParser *parsers[4]{};
    int parserCount = 0;
    bool hasImage = false;
    switch (m_mode) {
    case Mode::JustFloatOnly:
        parsers[0] = &m_descriptor;
        parsers[1] = &m_justFloat;
        parserCount = 2;
        break;
    case Mode::TextOnly:
        parsers[0] = &m_textLine;
        parserCount = 1;
        break;
    case Mode::Custom:
        if (m_custom) {
            parsers[0] = &m_descriptor;
            parsers[1] = m_custom.get();
            parserCount = 2;
        } else {
            parsers[0] = &m_image;
            parsers[1] = &m_justFloat;
            parsers[2] = &m_textLine;
            parserCount = 3;
            hasImage = true;
        }
        break;
    case Mode::Auto:
        parsers[0] = &m_image;
        parsers[1] = &m_justFloat;
        parsers[2] = &m_textLine;
        parserCount = 3;
        hasImage = true;
        break;
    }

    QList<QList<float>> frames;
    QByteArray terminal;  // 这一批要交给终端的
    qsizetype pos = 0;  // 已经处理到缓冲区的哪里

    // 「协议帧」控件在看：每条消息记一笔。连着的认不出的字节合成一条，等到下一条认出来的消息时再记
    const bool logging = m_log && m_log->isActive();
    const qint64 now = logging ? QDateTime::currentMSecsSinceEpoch() : 0;
    qsizetype unknownFrom = -1;
    auto flushUnknown = [&](qsizetype to) {
        if (unknownFrom < 0)
            return;
        FrameLog::Record record;
        record.msecs = now;
        record.kind = FrameLog::Kind::Unknown;
        record.source = QCoreApplication::translate("StreamDecoder", "未识别");
        record.length = to - unknownFrom;
        record.raw = m_buffer.mid(unknownFrom, qMin<qsizetype>(record.length, FrameLog::kMaxRawBytes));
        m_log->add(std::move(record));
        unknownFrom = -1;
    };

    while (generation == m_bufferGeneration && pos < m_buffer.size()) {
        // 高频 JustFloat 锁定通道数且不记日志时：整批直接拷进连续 float 缓冲区发出，免去每帧 QList 分配和逐个解析器探测
        if (m_preferFlat && !logging && (m_mode == Mode::Auto || m_mode == Mode::JustFloatOnly)) {
            const int locked = m_justFloat.lockedChannels();
            const qsizetype payloadBytes = qsizetype(locked) * 4;
            const qsizetype frameBytes = payloadBytes + 4;
            if (locked > 0 && m_buffer.size() - pos >= frameBytes) {
                static constexpr char kTail[4] = {'\x00', '\x00', '\x80', '\x7f'};
                const char *const base = m_buffer.constData();
                const qsizetype batchStart = pos;
                const auto &descPrefixes = m_textLine.bytePrefixes();
                const bool checkDesc = (m_mode == Mode::JustFloatOnly);
                int batchCount = 0;
                constexpr int kMaxFlatBatch = 65536;
                while (batchCount < kMaxFlatBatch && pos + frameBytes <= m_buffer.size()) {
                    const char *p = base + pos;
                    if (hasImage && p[0] == 'V' && p[1] == 'X' && p[2] == 'I' && p[3] == 'M')
                        break;
                    if (checkDesc) {
                        bool maybeDesc = false;
                        for (const auto &bp : descPrefixes) {
                            if (!bp.bytes.isEmpty() && p[0] == bp.bytes.at(0)) {
                                maybeDesc = true;
                                break;
                            }
                        }
                        if (maybeDesc)
                            break;
                    }
                    if (std::memcmp(p + payloadBytes, kTail, 4) != 0)
                        break;
                    pos += frameBytes;
                    ++batchCount;
                }
                if (batchCount > 0) {
                    if (!frames.isEmpty()) {
                        emit framesDecoded(frames);
                        frames.clear();
                        if (generation != m_bufferGeneration)
                            break;
                    }
                    m_flatValues.resize(size_t(batchCount) * size_t(locked));
                    float *dst = m_flatValues.data();
                    const char *src = base + batchStart;
                    for (int f = 0; f < batchCount; ++f) {
                        std::memcpy(dst, src, size_t(payloadBytes));
                        dst += locked;
                        src += frameBytes;
                    }
                    m_stats.frames += batchCount;
                    m_justFloat.noteLockedFrames(batchCount);
                    emit flatFramesDecoded(m_flatValues.data(), batchCount, locked);
                    continue;
                }
            }
        }

        const QByteArrayView rest(m_buffer.constData() + pos, m_buffer.size() - pos);

        // 图像帧头核对过了、还没收全：等它收完，不让别的格式插进来(图像数据里可能碰巧有 JustFloat 的帧尾)。
        // 数据已经停了还没收全，就是传断了：往下走，当成认不出的字节跳过
        if (hasImage && !settled && rest[0] == 'V') {
            const qsizetype imageLength = ImageFrameParser::frameLength(rest);
            if (imageLength < 0 || (imageLength > 0 && rest.size() < imageLength))
                break;
        }

        ProtocolParser *chosen = nullptr;
        Match best;
        bool needMore = false;
        bool textNeedsMore = false;  // 文字行在等换行(这种停了也要接着等，由 flushIdleText 决定什么时候交)
        qsizetype pendingLimit = 0;
        for (int i = 0; i < parserCount; ++i) {
            ProtocolParser *parser = parsers[i];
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
            if (match.status == Match::NeedMore) {
                pendingLimit = qMax(pendingLimit, parser->maxPendingBytes());
                needMore = true;
                textNeedsMore = textNeedsMore || parser == &m_textLine || parser->producesText();
            }
        }

        if (chosen) {
            const int locked = m_justFloat.lockedChannels();
            Message message = chosen->take(rest, best.length);
            // 终端只不要波形帧（JustFloat / 自定义二进制帧）；文字、FireWater 数字行、#CH 都是设备打出来的字，照样显示
            if (chosen != &m_justFloat && chosen != &m_image && (chosen != m_custom.get() || chosen->producesText())) {
                passThrough(pos, pos + best.length, terminal);
            } else if (chosen == &m_justFloat && message.kind == Message::Kind::Discarded && locked > 0) {
                // 通道数对不上被丢掉的"帧"：多半是一段文字(比如带颜色的提示符，文字行不认 ESC)后面紧跟一帧真的波形。
                // 最后那一帧的长度是锁定的通道数，去掉它，前面的交给终端
                const qsizetype frameSize = qsizetype(locked) * 4 + 4;
                passThrough(pos, pos + best.length - frameSize, terminal);
            }
            if (logging) {
                flushUnknown(pos);
                FrameLog::Record record;
                record.msecs = now;
                record.length = best.length;
                record.raw = m_buffer.mid(pos, qMin<qsizetype>(best.length, FrameLog::kMaxRawBytes));
                record.source = chosen->displayName();
                switch (message.kind) {
                case Message::Kind::Frame:
                    record.kind = FrameLog::Kind::Frame;
                    record.values = message.values;
                    if (chosen == &m_textLine)
                        record.source = QStringLiteral("FireWater");
                    break;
                case Message::Kind::Text:
                    record.kind = FrameLog::Kind::Text;
                    record.source = QCoreApplication::translate("StreamDecoder", "文字");
                    record.note = message.text;
                    break;
                case Message::Kind::ChannelInfo:
                case Message::Kind::FrameInterval:
                case Message::Kind::DeviceId:
                case Message::Kind::StaticValues:
                    record.kind = FrameLog::Kind::Info;
                    record.source = m_syntax.label(message.kind == Message::Kind::ChannelInfo     ? DescriptorSyntax::Kind::Channels
                                                   : message.kind == Message::Kind::FrameInterval ? DescriptorSyntax::Kind::Interval
                                                   : message.kind == Message::Kind::DeviceId      ? DescriptorSyntax::Kind::DeviceId
                                                                                                  : DescriptorSyntax::Kind::Statics);
                    record.note = message.text;
                    break;
                case Message::Kind::Discarded:
                    record.kind = FrameLog::Kind::Discarded;
                    record.note = message.text;
                    break;
                case Message::Kind::Image:
                    record.kind = FrameLog::Kind::Info;
                    record.note = message.text;  // 「#0 96×64 RGB565」
                    break;
                case Message::Kind::Consumed:  // 心跳、应答这类：帧记录里照样看得到原始字节
                    record.kind = FrameLog::Kind::Info;
                    break;
                }
                // 空行(\r\n 分两批到时多出来的那个 \n)不记
                if (!(record.kind == FrameLog::Kind::Text && record.note.isEmpty()))
                    m_log->add(std::move(record));
            }
            pos += best.length;

            switch (message.kind) {
            case Message::Kind::Frame:
                frames.append(std::move(message.values));  // move：直接把数组交出去，不拷贝
                ++m_stats.frames;
                // 文字形式的数字行(FireWater)：命令行也显示原文，流程也能拿它判断。二进制帧(JustFloat)没有原文
                if (!message.text.isEmpty()) {
                    emit textDisplayed(message.text, true);
                    emit dataLineReceived(message.text);
                    m_lineOpen = false;
                }
                break;
            case Message::Kind::Text:
                // 空行(比如 \r 和 \n 分成两批到时多出来的那个 \n)不显示，也不算一行；
                // 但先显示了半截的那一行到这里才真正结束，告诉命令行一声
                if (!message.text.isEmpty() && looksLikeGarbage(message.text)) {
                    m_stats.unknownBytes += best.length;  // 乱码：不显示、不给流程、不算未读，算进「未识别」
                    if (m_lineOpen)
                        emit textDisplayed(QString(), true);  // 先显示了半截的那一行到此为止
                } else if (!message.text.isEmpty()) {
                    ++m_stats.lines;
                    emit textDisplayed(message.text, true);
                    emit textReceived(message.text);
                } else if (m_lineOpen) {
                    emit textDisplayed(QString(), true);
                }
                m_lineOpen = false;
                break;
            case Message::Kind::ChannelInfo:
            case Message::Kind::FrameInterval:
            case Message::Kind::DeviceId:
            case Message::Kind::StaticValues:
                // 说明行之前收到的帧先交出去：收到的人才分得清哪些帧在它后面(比如 #CH 要跟后面帧的路数核对)
                if (!frames.isEmpty()) {
                    emit framesDecoded(frames);
                    frames.clear();
                }
                break;
            default:
                break;
            }
            // 再交出各种说明行(上面先交了它前面的帧)
            switch (message.kind) {
            case Message::Kind::ChannelInfo:
                emit textDisplayed(message.text, true);  // #CH、#DT 这两种描述行也是设备打的字，照样显示
                m_lineOpen = false;
                emit channelInfoReceived(message.channels);
                break;
            case Message::Kind::FrameInterval:
                emit textDisplayed(message.text, true);
                m_lineOpen = false;
                emit frameIntervalReceived(message.intervalUs);
                break;
            case Message::Kind::DeviceId:
                emit textDisplayed(message.text, true);
                m_lineOpen = false;
                emit deviceIdReceived(message.deviceId);
                break;
            case Message::Kind::StaticValues:
                emit textDisplayed(message.text, true);
                m_lineOpen = false;
                emit staticValuesReceived(message.channels, message.values);
                break;
            case Message::Kind::Discarded:
                m_stats.unknownBytes += best.length;
                break;
            case Message::Kind::Image:
                emit imageReceived(message.image);
                break;
            case Message::Kind::Consumed:  // 有用但不出数：吃掉，不算「未识别」
            case Message::Kind::Frame:
            case Message::Kind::Text:
                break;  // 上面已经处理了
            }
            continue;
        }

        // 有解析器在等数据，而且攒的还不算多：先停下，等下一批字节。
        // 数据已经停了(settled)：只有文字行在等换行才接着等；只是 JustFloat 在等帧尾的话，
        // 开头这个字节就不是波形帧的开头(一帧是一口气发完的)，往下走，当成认不出的字节跳过
        // 自定义协议可能是设备慢慢发的一帧，按解析器声明的最大帧长等待。
        const bool customNeedsMore = m_mode == Mode::Custom && m_custom && !m_custom->producesText() && needMore;
        if (needMore && rest.size() < pendingLimit && (!settled || textNeedsMore || customNeedsMore))
            break;

        // 谁都不认识开头这个字节：跳过它，从下一个字节重新判断。所有解析器都说前面几个字节肯定不是开头的话，
        // 一次跳过这么多(见 ProtocolParser::skippableBytes)。终端照样要它们(比如颜色控制序列开头的 ESC，文字行不认它)
        qsizetype skip = rest.size();
        for (int i = 0; i < parserCount; ++i)
            skip = qMin(skip, parsers[i]->skippableBytes(rest));
        skip = qMax<qsizetype>(1, skip);
        passThrough(pos, pos + skip, terminal);
        if (logging && unknownFrom < 0)
            unknownFrom = pos;
        pos += skip;
        m_stats.unknownBytes += skip;
    }
    if (generation == m_bufferGeneration) {
        if (logging)
            flushUnknown(pos);

        // 剩下还没认出来的：看着像终端文字就先交出去(打字的回显、不换行的提示符不能等)
        if (m_passthrough && std::all_of(m_buffer.cbegin() + qMax(pos, m_passed), m_buffer.cend(), isTerminalByte))
            passThrough(pos, m_buffer.size(), terminal);

        m_buffer.remove(0, pos);  // 处理完的字节一次性删掉，剩下的留到下一批
        m_passed = qMax<qsizetype>(0, m_passed - pos);
    }

    if (!frames.isEmpty())
        emit framesDecoded(frames);
    if (!terminal.isEmpty())
        emit terminalBytes(terminal);
}
