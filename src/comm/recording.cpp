#include "comm/recording.h"

#include <QJsonDocument>
#include <QtEndian>

namespace {

const QByteArray kMagic1 = QByteArrayLiteral("VXREC1\n");
const QByteArray kMagic2 = QByteArrayLiteral("VXREC2\n");
const QByteArray kMagic3 = QByteArrayLiteral("VXREC3\n");

} // namespace

namespace Recording {

bool load(const QString &path, QList<Chunk> *chunks, QString *error, QJsonObject *metadata, QList<Marker> *markers)
{
    chunks->clear();
    if (markers) markers->clear();
    if (metadata)
        *metadata = QJsonObject();
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        *error = file.errorString();
        return false;
    }
    const qint64 fileSize = file.size();
    const QByteArray magic = file.read(kMagic1.size());
    const bool version3 = magic == kMagic3;
    const bool current = version3 || magic == kMagic2;
    if (!current && magic != kMagic1) {
        *error = QObject::tr("不是录制文件(.vxrec)");
        return false;
    }
    if (current) {
        char sizeBuf[4];
        if (file.read(sizeBuf, sizeof sizeBuf) != sizeof sizeBuf) {
            *error = QObject::tr("录制文件头不完整");
            return false;
        }
        const quint32 metadataSize = qFromLittleEndian<quint32>(sizeBuf);
        if (qint64(metadataSize) > fileSize - file.pos()) {
            *error = QObject::tr("录制文件头不完整");
            return false;
        }
        if (metadata) {
            const QByteArray metaBytes = file.read(qint64(metadataSize));
            if (metaBytes.size() != qsizetype(metadataSize)) {
                *error = QObject::tr("录制文件头不完整");
                return false;
            }
            const QJsonDocument doc = QJsonDocument::fromJson(metaBytes);
            if (doc.isObject())
                *metadata = doc.object();
        } else if (!file.seek(file.pos() + qint64(metadataSize))) {
            *error = QObject::tr("录制文件头不完整");
            return false;
        }
    }
    while (!file.atEnd()) {
        char header[8];
        const qint64 got = file.read(header, sizeof header);
        if (got == 0)
            break;
        if (got != sizeof header) {
            *error = QObject::tr("文件结尾不完整(录制时程序可能异常退出了)，前面的照样能放");
            return false;
        }
        // qFromLittleEndian：按小端读一个 uint32，跟 STM32 上 memcpy 一个 uint32_t 的字节顺序一样
        const quint32 time = qFromLittleEndian<quint32>(header);
        const quint32 tag = qFromLittleEndian<quint32>(header + 4);
        const bool marker = version3 && (tag & 0x80000000u);
        const quint32 size = marker ? (tag & 0x7fffffffu) : tag;
        if (qint64(size) > fileSize - file.pos()) {
            *error = QObject::tr("文件结尾不完整(录制时程序可能异常退出了)，前面的照样能放");
            return false;
        }
        QByteArray payload = file.read(qint64(size));
        if (payload.size() != qsizetype(size)) {
            *error = QObject::tr("文件结尾不完整(录制时程序可能异常退出了)，前面的照样能放");
            return false;
        }
        if (marker) {
            const auto doc = QJsonDocument::fromJson(payload);
            const auto object = doc.object();
            if (!doc.isObject() || object.value("text").toString().trimmed().isEmpty()) {
                *error = QObject::tr("录制事件标记损坏，前面的数据仍可回放");
                return false;
            }
            if (markers)
                markers->append({time, object.value("text").toString(), object.value("kind").toString("manual")});
        } else {
            chunks->append({time, std::move(payload)});
        }
    }
    return true;
}

} // namespace Recording

bool Recorder::start(const QString &path, QString *error)
{
    return start(path, QJsonObject(), error);
}

bool Recorder::start(const QString &path, const QJsonObject &metadata, QString *error)
{
    stop();
    m_file.setFileName(path);
    if (!m_file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        *error = m_file.errorString();
        return false;
    }
    m_metadata = metadata;
    m_file.write(kMagic3);
    const QByteArray json = QJsonDocument(metadata).toJson(QJsonDocument::Compact);
    char sizeHeader[4];
    qToLittleEndian<quint32>(quint32(json.size()), sizeHeader);
    m_file.write(sizeHeader, sizeof sizeHeader);
    m_file.write(json);
    m_bytes = 0;
    m_clock.start();
    return true;
}

void Recorder::record(const QByteArray &data)
{
    if (!isRecording() || data.isEmpty())
        return;
    const quint32 time = quint32(m_clock.elapsed());
    // VXREC3 将长度最高位留给事件类型，原始字节按有界片段保存。
    for (qsizetype offset = 0; offset < data.size();) {
        const auto count = qMin<qsizetype>(data.size() - offset, 64 * 1024 * 1024);
        char header[8];
        qToLittleEndian<quint32>(time, header);
        qToLittleEndian<quint32>(quint32(count), header + 4);
        m_file.write(header, sizeof header);
        m_file.write(data.constData() + offset, count);
        m_bytes += count;
        offset += count;
    }
}

bool Recorder::addMarker(const QString &text, const QString &kind, QString *error)
{
    const QString label = text.trimmed().left(1024);
    if (!isRecording() || label.isEmpty()) {
        if (error) *error = tr("请先开始录制并填写标记内容");
        return false;
    }
    const QByteArray payload = QJsonDocument(QJsonObject{{"text", label}, {"kind", kind.left(32)}}).toJson(QJsonDocument::Compact);
    char header[8];
    qToLittleEndian<quint32>(quint32(m_clock.elapsed()), header);
    qToLittleEndian<quint32>(quint32(payload.size()) | 0x80000000u, header + 4);
    if (m_file.write(header, sizeof header) != sizeof header || m_file.write(payload) != payload.size()) {
        if (error) *error = m_file.errorString();
        stop();
        return false;
    }
    return true;
}

void Recorder::stop()
{
    if (m_file.isOpen())
        m_file.close();
}
