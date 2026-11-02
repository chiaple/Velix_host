#include "comm/recording.h"

#include <QJsonDocument>
#include <QtEndian>

namespace {

const QByteArray kMagic1 = QByteArrayLiteral("VXREC1\n");
const QByteArray kMagic2 = QByteArrayLiteral("VXREC2\n");

} // namespace

namespace Recording {

bool load(const QString &path, QList<Chunk> *chunks, QString *error, QJsonObject *metadata)
{
    chunks->clear();
    if (metadata)
        *metadata = QJsonObject();
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        *error = file.errorString();
        return false;
    }
    const QByteArray all = file.readAll();
    const bool current = all.startsWith(kMagic2);
    if (!current && !all.startsWith(kMagic1)) {
        *error = QObject::tr("不是录制文件(.vxrec)");
        return false;
    }
    qsizetype pos = current ? kMagic2.size() : kMagic1.size();
    if (current) {
        if (all.size() - pos < 4) {
            *error = QObject::tr("录制文件头不完整");
            return false;
        }
        const quint32 metadataSize = qFromLittleEndian<quint32>(all.constData() + pos);
        pos += 4;
        if (all.size() - pos < qsizetype(metadataSize)) {
            *error = QObject::tr("录制文件头不完整");
            return false;
        }
        if (metadata) {
            const QJsonDocument doc = QJsonDocument::fromJson(all.mid(pos, qsizetype(metadataSize)));
            if (doc.isObject())
                *metadata = doc.object();
        }
        pos += metadataSize;
    }
    while (pos < all.size()) {
        if (all.size() - pos < 8) {
            *error = QObject::tr("文件结尾不完整(录制时程序可能异常退出了)，前面的照样能放");
            return false;
        }
        // qFromLittleEndian：按小端读一个 uint32，跟 STM32 上 memcpy 一个 uint32_t 的字节顺序一样
        const quint32 time = qFromLittleEndian<quint32>(all.constData() + pos);
        const quint32 size = qFromLittleEndian<quint32>(all.constData() + pos + 4);
        pos += 8;
        if (all.size() - pos < qsizetype(size)) {
            *error = QObject::tr("文件结尾不完整(录制时程序可能异常退出了)，前面的照样能放");
            return false;
        }
        chunks->append({time, all.mid(pos, size)});
        pos += size;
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
    m_file.write(kMagic2);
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
    char header[8];
    qToLittleEndian<quint32>(quint32(m_clock.elapsed()), header);
    qToLittleEndian<quint32>(quint32(data.size()), header + 4);
    m_file.write(header, sizeof header);
    m_file.write(data);
    m_bytes += data.size();
}

void Recorder::stop()
{
    if (m_file.isOpen())
        m_file.close();
}
