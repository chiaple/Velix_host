#include "data/filestore.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUuid>

#include <algorithm>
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

QString FileStore::matchKey(Match match)
{
    switch (match) {
    case Match::Name: return QStringLiteral("name");
    case Match::Tag: return QStringLiteral("tag");
    case Match::Any: break;
    }
    return QString();
}

bool FileStore::matchFromKey(const QString &key, Match *match)
{
    for (const Match candidate : {Match::Any, Match::Name, Match::Tag}) {
        if (key == matchKey(candidate)) {
            *match = candidate;
            return true;
        }
    }
    return false;
}

int FileStore::find(const QString &key, Match match, QString *error) const
{
    if (const int index = indexOf(key); index >= 0)  // C++17：if 里先声明变量，只在 if 里能用
        return index;

    // 按名字找，没有再按标签找(只按其中一种时跳过另一种)。同一种找到不止一个就报错，免得传错固件
    for (const bool byTag : {false, true}) {
        if ((byTag && match == Match::Name) || (!byTag && match == Match::Tag))
            continue;
        QList<int> matches;
        for (int i = 0; i < count(); ++i) {
            const FileEntry &file = m_files.at(i);
            if (byTag ? file.tags.contains(key) : file.name == key)
                matches.append(i);
        }
        if (matches.size() == 1)
            return matches.first();
        if (matches.size() > 1) {
            QStringList names;
            for (int i : std::as_const(matches))
                names.append(QObject::tr("「%1」").arg(m_files.at(i).name));
            if (error)
                *error = byTag ? QObject::tr("文件区里有 %1 个文件都带标签「%2」：%3，不知道传哪个")
                                     .arg(matches.size()).arg(key, names.join(QStringLiteral("、")))
                               : QObject::tr("文件区里有 %1 个文件都叫「%2」，不知道传哪个").arg(matches.size()).arg(key);
            return -1;
        }
    }
    if (error) {
        const QString what = match == Match::Name  ? QObject::tr("名字")
                             : match == Match::Tag ? QObject::tr("标签")
                                                   : QObject::tr("名字或标签");
        *error = QObject::tr("文件区里没有%1是「%2」的文件").arg(what, key);
    }
    return -1;
}

QStringList FileStore::allTags() const
{
    QStringList tags;
    for (const FileEntry &file : m_files) {
        for (const QString &tag : file.tags) {
            if (!tags.contains(tag))
                tags.append(tag);
        }
    }
    return tags;
}

int FileStore::tagOwner(const QString &tag, const QString &exceptId) const
{
    for (int i = 0; i < count(); ++i) {
        if (m_files.at(i).id != exceptId && m_files.at(i).tags.contains(tag))
            return i;
    }
    return -1;
}

QStringList FileStore::folders() const
{
    QStringList named = m_folders;
    bool unfiled = false;
    for (const FileEntry &file : m_files) {
        if (file.folder.isEmpty())
            unfiled = true;
        else if (!named.contains(file.folder))
            named.append(file.folder);
    }
    // localeAwareCompare：按系统语言的习惯排序(中文按拼音)，跟访达 / 资源管理器里看到的顺序一样
    std::sort(named.begin(), named.end(), [](const QString &a, const QString &b) { return QString::localeAwareCompare(a, b) < 0; });
    if (unfiled)
        named.append(QString());
    return named;
}

void FileStore::rememberFolder(const QString &folder)
{
    if (!folder.isEmpty() && !m_folders.contains(folder))
        m_folders.append(folder);
}

bool FileStore::addFolder(const QString &name)
{
    const QString n = name.trimmed();
    if (n.isEmpty() || folders().contains(n))
        return false;
    m_folders.append(n);
    emit changed();
    return true;
}

bool FileStore::renameFolder(const QString &from, const QString &to)
{
    const QString n = to.trimmed();
    if (from.isEmpty() || n.isEmpty())
        return false;
    if (n == from)
        return true;
    if (folders().contains(n))
        return false;
    m_folders.removeAll(from);
    m_folders.append(n);
    for (FileEntry &file : m_files) {
        if (file.folder == from)
            file.folder = n;
    }
    emit changed();
    return true;
}

void FileStore::removeFolder(const QString &name)
{
    if (name.isEmpty())
        return;
    m_folders.removeAll(name);
    for (FileEntry &file : m_files) {
        if (file.folder == name)
            file.folder.clear();
    }
    emit changed();
}

void FileStore::moveToFolder(const QString &fileId, const QString &folder)
{
    const int index = indexOf(fileId);
    if (index < 0 || m_files.at(index).folder == folder)
        return;
    m_files[index].folder = folder.trimmed();
    rememberFolder(m_files[index].folder);
    emit changed();
}

bool FileStore::matches(const FileEntry &file, const QString &text)
{
    const QString t = text.trimmed();
    if (t.isEmpty())
        return true;
    const auto has = [&](const QString &s) { return s.contains(t, Qt::CaseInsensitive); };
    return has(file.name) || has(file.folder) || has(file.fileName())
           || std::any_of(file.tags.cbegin(), file.tags.cend(), has);
}

QStringList FileStore::parseTags(const QString &text)
{
    static const QRegularExpression separators(QStringLiteral("[,，\\s]+"));
    QStringList tags;
    for (const QString &part : text.split(separators, Qt::SkipEmptyParts)) {
        if (!tags.contains(part))
            tags.append(part);
    }
    return tags;
}

QString FileStore::add(FileEntry file)
{
    if (file.id.isEmpty() || indexOf(file.id) >= 0)
        file.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    rememberFolder(file.folder);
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
    rememberFolder(file.folder);
    emit changed();
}

void FileStore::remove(int index)
{
    if (index < 0 || index >= count())
        return;
    m_files.removeAt(index);
    emit changed();
}

// 每个存成 {"id": "...", "name": "固件", "path": "E:/fw/app.bin", "tags": ["0x1234"], "transfer": {"protocol": "ymodem", ...}}
// 没有标签就不写 "tags"，以前的布局文件照样能读
//
// 文件夹也放在这个数组里(在最前面)：{"type": "folder", "name": "主控 Flash"}。
// 不另开一项，是因为方案、导出文件里都只带这一个数组，空文件夹也要跟着走
QJsonArray FileStore::toJson() const
{
    QJsonArray array;
    for (const QString &folder : folders()) {
        if (!folder.isEmpty())
            array.append(QJsonObject{{"type", "folder"}, {"name", folder}});
    }
    for (const FileEntry &file : m_files) {
        QJsonObject json{{"id", file.id}, {"name", file.name}, {"path", file.path}, {"transfer", file.options.toJson()}};
        if (!file.tags.isEmpty())
            json.insert("tags", QJsonArray::fromStringList(file.tags));
        if (!file.folder.isEmpty())
            json.insert("folder", file.folder);
        array.append(json);
    }
    return array;
}

void FileStore::loadJson(const QJsonArray &array)
{
    m_files.clear();
    m_folders.clear();
    for (const QJsonValue &value : array) {
        const QJsonObject json = value.toObject();
        if (json.value("type").toString() == QLatin1String("folder")) {
            const QString name = json.value("name").toString().trimmed();
            if (!name.isEmpty() && !m_folders.contains(name))
                m_folders.append(name);
            continue;
        }
        FileEntry file;
        file.id = json.value("id").toString();
        file.name = json.value("name").toString();
        file.path = json.value("path").toString();
        file.folder = json.value("folder").toString().trimmed();
        for (const QJsonValue &tag : json.value("tags").toArray()) {
            const QString text = tag.toString().trimmed();
            if (!text.isEmpty() && !file.tags.contains(text))
                file.tags.append(text);
        }
        // 传输方式写坏了就用默认的，文件本身留着
        TransferOptions::fromJson(json.value("transfer").toObject(), file.options, nullptr);
        if (file.id.isEmpty() || indexOf(file.id) >= 0)
            file.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        rememberFolder(file.folder);
        m_files.append(file);
    }
    emit changed();
}
