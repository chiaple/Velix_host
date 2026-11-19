#include "comm/justfloatparser.h"

#include <QCoreApplication>
#include <QtGlobal>

#include <cstring>

// JustFloat 规定小端。下面直接按字节拷贝成 float，所以要求电脑本身也是小端。
// Mac(Intel / Apple 芯片)和普通 PC 都是；万一在大端机器上编译，这里会直接报错而不是悄悄算错
static_assert(Q_BYTE_ORDER == Q_LITTLE_ENDIAN, "JustFloat 解析假定本机为小端");

namespace {

constexpr char kTail[] = {'\x00', '\x00', '\x80', '\x7f'};  // float 的 +Inf
constexpr qsizetype kTailSize = sizeof(kTail);
constexpr qsizetype kMaxFrameSize = JustFloatParser::kMaxChannels * 4 + kTailSize;
constexpr int kLockRepeats = 3;

bool hasTailAt(QByteArrayView data, qsizetype pos)
{
    return pos + kTailSize <= data.size()
           && std::memcmp(data.data() + pos, kTail, kTailSize) == 0;
}

} // namespace

Match JustFloatParser::probe(QByteArrayView data) const
{
    // 已锁定：直接看预期位置有没有帧尾
    if (m_locked > 0 && hasTailAt(data, m_locked * 4))
        return {Match::Strong, m_locked * 4 + kTailSize};

    // 没锁定(或者通道数变了)：在最长一帧的范围内找第一个帧尾。
    // 帧尾前面必须是整数个 float(位置是 4 的倍数)，而且至少有一个；
    // 第一个帧尾就没对齐，说明开头是半截数据(比如刚连上时从一帧中间开始收)，
    // 回答"不是我的"，让解码器跳过开头的字节，直到对齐为止
    const qsizetype window = qMin(data.size(), kMaxFrameSize);
    for (qsizetype pos = 0; pos + kTailSize <= window; ++pos) {
        if (hasTailAt(data, pos)) {
            if (pos >= 4 && pos % 4 == 0)
                return {Match::Weak, pos + kTailSize};
            return {};
        }
    }

    // 范围内的数据还没收满，帧尾可能还在路上
    if (data.size() < kMaxFrameSize)
        return {Match::NeedMore, 0};
    return {};
}

qsizetype JustFloatParser::skippableBytes(QByteArrayView data) const
{
    // 从第 k 个字节开始 probe：在 [k, k + 最长一帧) 里找不到帧尾(锁定时的预期帧尾也在这个范围里)，
    // 而且这段已经收满了，就一定是 NoMatch。所以第一个帧尾 t 之前、离它超过一帧长的位置都能跳过；
    // 后面一直没有帧尾的话，只留最后不满一帧的那段(帧尾可能还在路上)
    const qsizetype tail = data.indexOf(QByteArrayView(kTail, kTailSize));
    const qsizetype firstTail = tail >= 0 ? tail : data.size();
    const qsizetype skip = qMin(firstTail - (kMaxFrameSize - kTailSize), data.size() - kMaxFrameSize + 1);
    return qMax<qsizetype>(1, skip);
}

Message JustFloatParser::take(QByteArrayView data, qsizetype length)
{
    const int count = int((length - kTailSize) / 4);

    Message message;
    message.kind = Message::Kind::Frame;
    message.values.resize(count);
    std::memcpy(message.values.data(), data.data(), count * sizeof(float));

    // 同一个通道数连续出现几次就锁定
    if (count == m_candidate) {
        ++m_repeats;
    } else {
        m_candidate = count;
        m_repeats = 1;
    }

    // 已经锁定了，这一帧的通道数却不一样，而且还没连续出现够次数：不能信，丢掉
    if (m_locked > 0 && count != m_locked && m_repeats < kLockRepeats) {
        message.kind = Message::Kind::Discarded;
        message.values.clear();
        message.text = QCoreApplication::translate("JustFloatParser", "通道数对不上：这一帧 %1 个，已经认定是 %2 个").arg(count).arg(m_locked);
        return message;
    }
    if (m_repeats >= kLockRepeats)
        m_locked = count;

    return message;
}

void JustFloatParser::reset()
{
    m_locked = 0;
    m_candidate = 0;
    m_repeats = 0;
}
