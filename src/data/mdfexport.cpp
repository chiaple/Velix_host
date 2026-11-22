#include "data/mdfexport.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QIODevice>
#include <QtEndian>

#include <cmath>
#include <cstring>
#include <limits>

#include "data/channelstore.h"

// 格式照 ASAM MDF 4.1 规范：文件开头 64 字节的 IDBLOCK，后面都是「块」：
// "##XX" + 4 字节保留 + 8 字节块长度 + 8 字节链接个数 + 链接(每个 8 字节，指向别的块的文件位置，0 = 没有) + 数据。
// 块都从 8 的倍数的位置开始。这里只写读的软件需要的那几种：HD(文件头)、FH(文件历史)、MD / TX(文字)、
// DG(数据组)、CG(通道组)、CN(通道)、DT(数据)
namespace MdfExport {
namespace {

class Writer
{
public:
    explicit Writer(QIODevice *out) : m_out(out) {}

    qint64 position() const { return m_position; }
    bool ok() const { return m_ok; }

    // 写一个块，返回它的位置。links 个数 = 链接个数
    qint64 block(const char id[4], const QList<qint64> &links, const QByteArray &data)
    {
        align();
        const qint64 at = m_position;
        QByteArray bytes;
        bytes.reserve(24 + links.size() * 8 + data.size());
        bytes.append("##", 2);
        bytes.append(id, 2);
        bytes.append(4, '\0');
        appendU64(bytes, quint64(24 + links.size() * 8 + data.size()));
        appendU64(bytes, quint64(links.size()));
        for (const qint64 link : links)
            appendU64(bytes, quint64(link));
        bytes += data;
        raw(bytes);
        return at;
    }
    // 文字块(TX)：UTF-8，结尾补 0
    qint64 text(const QString &value)
    {
        if (value.isEmpty())
            return 0;
        QByteArray data = value.toUtf8();
        data.append('\0');
        while (data.size() % 8)
            data.append('\0');
        return block("TX", {}, data);
    }
    qint64 xml(const QString &value)
    {
        QByteArray data = value.toUtf8();
        data.append('\0');
        while (data.size() % 8)
            data.append('\0');
        return block("MD", {}, data);
    }
    void raw(const QByteArray &bytes)
    {
        if (!m_ok)
            return;
        if (m_out->write(bytes) != bytes.size())
            m_ok = false;
        m_position += bytes.size();
    }
    void align()
    {
        if (m_position % 8)
            raw(QByteArray(int(8 - m_position % 8), '\0'));
    }
    // 回头改已经写过的地方(HD 的链接最后才知道)
    void patch(qint64 at, quint64 value)
    {
        if (!m_ok)
            return;
        const qint64 here = m_out->pos();
        char bytes[8];
        qToLittleEndian(value, bytes);
        if (!m_out->seek(at) || m_out->write(bytes, 8) != 8 || !m_out->seek(here))
            m_ok = false;
    }

    static void appendU64(QByteArray &bytes, quint64 value)
    {
        char raw[8];
        qToLittleEndian(value, raw);
        bytes.append(raw, 8);
    }
    static void appendU32(QByteArray &bytes, quint32 value)
    {
        char raw[4];
        qToLittleEndian(value, raw);
        bytes.append(raw, 4);
    }
    static void appendU16(QByteArray &bytes, quint16 value)
    {
        char raw[2];
        qToLittleEndian(value, raw);
        bytes.append(raw, 2);
    }
    static void appendF64(QByteArray &bytes, double value)
    {
        quint64 bits;
        std::memcpy(&bits, &value, 8);
        appendU64(bytes, bits);
    }

private:
    QIODevice *m_out;
    qint64 m_position = 0;
    bool m_ok = true;
};

// CN 块的数据部分：类型、在一条记录里的位置、位数
QByteArray channelData(bool master, int byteOffset, int bits)
{
    QByteArray data;
    data.append(char(master ? 2 : 0));  // cn_type：2 = 主通道(时间)，0 = 普通数据
    data.append(char(master ? 1 : 0));  // cn_sync_type：1 = 时间
    data.append(char(4));               // cn_data_type：4 = IEEE 754 浮点，小端
    data.append(char(0));               // cn_bit_offset
    Writer::appendU32(data, quint32(byteOffset));
    Writer::appendU32(data, quint32(bits));
    Writer::appendU32(data, 0);  // cn_flags
    Writer::appendU32(data, 0);  // cn_inval_bit_pos
    data.append(char(0));        // cn_precision
    data.append(char(0));
    Writer::appendU16(data, 0);  // cn_attachment_count
    for (int i = 0; i < 6; ++i)  // 取值范围、限值：不写(flags 里没标，读的软件不看)
        Writer::appendF64(data, 0.0);
    return data;
}

} // namespace

bool write(const ChannelStore &store, const QList<int> &channels, CsvExport::Range range, QIODevice *out,
           QString *error, const std::function<double(qint64)> &timeOfFrame)
{
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    range = CsvExport::clampToBuffer(store, range);
    Writer w(out);

    // IDBLOCK：固定 64 字节
    QByteArray id;
    id.append("MDF     ", 8);
    id.append("4.10    ", 8);
    id.append("Velix   ", 8);
    id.append(4, '\0');
    Writer::appendU16(id, 410);
    id.append(30, '\0');
    id.append(4, '\0');
    w.raw(id.left(64));

    // HDBLOCK 先占位：链接(数据组、文件历史)最后补
    QByteArray hd;
    Writer::appendU64(hd, quint64(QDateTime::currentDateTimeUtc().toMSecsSinceEpoch()) * 1000000ULL);  // 开始时间 ns
    Writer::appendU16(hd, 0);  // 时区
    Writer::appendU16(hd, 0);  // 夏令时
    hd.append(char(0));        // time flags
    hd.append(char(0));        // time class
    hd.append(char(0));        // flags
    hd.append(char(0));
    Writer::appendF64(hd, 0.0);
    Writer::appendF64(hd, 0.0);
    const qint64 hdAt = w.block("HD", {0, 0, 0, 0, 0, 0}, hd);

    // FHBLOCK：MDF 4 规定至少有一个，写是哪个软件建的
    const qint64 fhComment = w.xml(QStringLiteral("<FHcomment><TX>%1</TX><tool_id>Velix</tool_id><tool_vendor>Velix</tool_vendor>"
                                                  "<tool_version>%2</tool_version></FHcomment>")
                                       .arg(QCoreApplication::translate("MdfExport", "Velix 上位机导出"),
                                            QCoreApplication::applicationVersion().toHtmlEscaped()));
    QByteArray fh;
    Writer::appendU64(fh, quint64(QDateTime::currentDateTimeUtc().toMSecsSinceEpoch()) * 1000000ULL);
    Writer::appendU16(fh, 0);
    Writer::appendU16(fh, 0);
    fh.append(char(0));
    fh.append(3, '\0');
    const qint64 fhAt = w.block("FH", {0, fhComment}, fh);

    // 通道：从最后一个往前写，next 链接就都知道了
    const int recordBytes = 8 + int(channels.size()) * 4;
    qint64 next = 0;
    for (qsizetype i = channels.size() - 1; i >= 0; --i) {
        const ChannelStore::Channel &channel = store.channel(channels.at(i));
        const qint64 name = w.text(channel.name.isEmpty() ? QStringLiteral("CH%1").arg(channels.at(i)) : channel.name);
        const qint64 unit = w.text(channel.unit);
        next = w.block("CN", {next, 0, name, 0, 0, 0, unit, 0}, channelData(false, 8 + int(i) * 4, 32));
    }
    const qint64 timeName = w.text(QStringLiteral("time"));
    const qint64 timeUnit = w.text(QStringLiteral("s"));
    const qint64 firstChannel = w.block("CN", {next, 0, timeName, 0, 0, 0, timeUnit, 0}, channelData(true, 0, 64));

    QByteArray cg;
    Writer::appendU64(cg, 0);                       // record id
    Writer::appendU64(cg, quint64(range.count()));  // 多少条记录
    Writer::appendU16(cg, 0);                       // flags
    Writer::appendU16(cg, 0);                       // path separator
    cg.append(4, '\0');
    Writer::appendU32(cg, quint32(recordBytes));
    Writer::appendU32(cg, 0);  // 无效位字节数(没用，没值写 NaN)
    const qint64 cgAt = w.block("CG", {0, firstChannel, 0, 0, 0, 0}, cg);

    // DG 后面紧跟 DT：DG 是 24 + 4 × 8 + 8 = 64 字节，从 8 的倍数开始，DT 就在它后面
    w.align();
    const qint64 dtAt = w.position() + 64;
    w.block("DG", {0, cgAt, dtAt, 0}, QByteArray(8, '\0'));

    // DT：每帧一条记录 [time f64][通道 f32 …]，边读缓冲区边写，不在内存里攒整个文件
    QByteArray dtHeader("##DT", 4);
    dtHeader.append(4, '\0');
    Writer::appendU64(dtHeader, quint64(24 + range.count() * recordBytes));
    Writer::appendU64(dtHeader, 0);
    if (w.position() != dtAt)
        return fail(QStringLiteral("MDF 内部错误：数据块位置不对"));
    w.raw(dtHeader);
    QByteArray chunk;
    chunk.reserve(recordBytes * 4096);
    for (qint64 frame = range.first; frame <= range.last && w.ok(); ++frame) {
        Writer::appendF64(chunk, timeOfFrame ? timeOfFrame(frame) : double(frame));
        for (const int channel : channels) {
            const float value = store.valueAt(channel, frame);
            quint32 bits;
            std::memcpy(&bits, &value, 4);
            Writer::appendU32(chunk, bits);
        }
        if (chunk.size() >= recordBytes * 4096) {
            w.raw(chunk);
            chunk.clear();
        }
    }
    w.raw(chunk);
    w.align();

    // 回头把 HD 的链接补上：第一个链接是数据组，第二个是文件历史
    w.patch(hdAt + 24, quint64(dtAt - 64));
    w.patch(hdAt + 32, quint64(fhAt));
    if (!w.ok())
        return fail(out->errorString());
    return true;
}

} // namespace MdfExport
