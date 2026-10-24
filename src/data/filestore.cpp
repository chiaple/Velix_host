#include "data/filestore.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QUuid>

#include <array>

QString FileEntry::fileName() const
{
    return QFileInfo(path).fileName();
}

bool FileEntry::read(QByteArray *data, QString *error) const
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = QFileInfo::exists(path) ? QObject::tr("读不了文件 %1：%2").arg(path, file.errorString())
                                             : QObject::tr("文件不在了：%1").arg(path);
        return false;
    }
    *data = file.readAll();
    return true;
}

quint32 FileEntry::crc32(QByteArrayView data)
{
    // 查表法：先把 0~255 每个字节的结果算好放进表里，之后每个字节查一次表。
    // static 局部变量只在第一次调用时初始化，跟单片机里放在 Flash 里的常量表一个意思
    static const std::array<quint32, 256> table = [] {
        std::array<quint32, 256> t{};
        for (quint32 i = 0; i < 256; ++i) {
            quint32 c = i;
            for (int bit = 0; bit < 8; ++bit)
                c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            t[i] = c;
        }
        return t;
    }();

    quint32 crc = 0xFFFFFFFFu;
    for (char byte : data)
        crc = table[(crc ^ quint8(byte)) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

FileStore::FileStore(QObject *parent)
    : QObject(parent)
{
}

int FileStore::indexOf(const QString &id) const
{
    for (int i = 0; i < count(); ++i) {
        if (m_files.at(i).id == id)
            return i;
    }
    return -1;
}

QString FileStore::add(FileEntry file)
{
    if (file.id.isEmpty() || indexOf(file.id) >= 0)
        file.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_files.append(file);
    emit changed();
    return file.id;
}

void FileStore::update(int index, const FileEntry &file)
{
    if (index < 0 || index >= count())
        return;
    const QString id = m_files.at(index).id;
    m_files[index] = file;
    m_files[index].id = id;
    emit changed();
}

void FileStore::remove(int index)
{
    if (index < 0 || index >= count())
        return;
    m_files.removeAt(index);
    emit changed();
}

// 每个存成 {"id": "...", "name": "固件", "path": "E:/fw/app.bin", "transfer": {"protocol": "ymodem", ...}}
QJsonArray FileStore::toJson() const
{
    QJsonArray array;
    for (const FileEntry &file : m_files)
        array.append(QJsonObject{{"id", file.id}, {"name", file.name}, {"path", file.path}, {"transfer", file.options.toJson()}});
    return array;
}

void FileStore::loadJson(const QJsonArray &array)
{
    m_files.clear();
    for (const QJsonValue &value : array) {
        const QJsonObject json = value.toObject();
        FileEntry file;
        file.id = json.value("id").toString();
        file.name = json.value("name").toString();
        file.path = json.value("path").toString();
        // 传输方式写坏了就用默认的，文件本身留着
        TransferOptions::fromJson(json.value("transfer").toObject(), file.options, nullptr);
        if (file.id.isEmpty() || indexOf(file.id) >= 0)
            file.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        m_files.append(file);
    }
    emit changed();
}
