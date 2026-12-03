#include "data/tileextension.h"
#include "data/channelstore.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QStringDecoder>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <limits>

namespace {

constexpr int kPackageFormatVersion = 1;
constexpr int kWatchDebounceMs = 120;

bool writeAtomicFile(const QString &path, const QByteArray &data, QString *error)
{
    const QFileInfo fi(path);
    QDir().mkpath(fi.absolutePath());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error)
            *error = QObject::tr("无法写入文件 %1：%2").arg(path, file.errorString());
        return false;
    }
    if (file.write(data) != data.size()) {
        file.cancelWriting();
        if (error)
            *error = QObject::tr("写入文件失败 %1：%2").arg(path, file.errorString());
        return false;
    }
    if (!file.commit()) {
        if (error)
            *error = QObject::tr("提交文件失败 %1：%2").arg(path, file.errorString());
        return false;
    }
    return true;
}

bool isStrictUtf8Text(const QByteArray &bytes)
{
    if (bytes.contains('\0'))
        return false;
    QStringDecoder decoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
    const QString decoded = decoder(bytes);
    return !decoder.hasError();
}

QStringList sanitizePermissions(const QStringList &raw)
{
    const QStringList allowed = TileExtension::allPermissions();
    QStringList out;
    for (const QString &p : raw) {
        const QString trimmed = p.trimmed();
        if (allowed.contains(trimmed) && !out.contains(trimmed))
            out.append(trimmed);
    }
    return out;
}

} // namespace

bool TileExtension::isValidId(const QString &id)
{
    static const QRegularExpression re(QStringLiteral("^[a-z0-9][a-z0-9_-]{1,47}$"));
    return re.match(id).hasMatch();
}

bool TileExtension::isValidRelativePath(const QString &relPath)
{
    if (relPath.isEmpty() || relPath.startsWith(QLatin1Char('/')) || relPath.startsWith(QLatin1Char('\\')))
        return false;
    if (relPath.contains(QLatin1Char('\\')) || relPath.contains(QLatin1Char('\0')))
        return false;
    if (relPath.size() >= 2 && relPath.at(1) == QLatin1Char(':') && relPath.at(0).isLetter())
        return false;
    const QStringList parts = relPath.split(QLatin1Char('/'), Qt::KeepEmptyParts);
    for (const QString &part : parts) {
        if (part.isEmpty() || part == QLatin1String(".") || part == QLatin1String(".."))
            return false;
    }
    return true;
}

QStringList TileExtension::allPermissions()
{
    return {
        QStringLiteral("channels:read"),
        QStringLiteral("terminal:read"),
        QStringLiteral("frames:read"),
        QStringLiteral("timewindow:control"),
        QStringLiteral("device:send"),
        QStringLiteral("automation"),
        QStringLiteral("theme:read"),
        QStringLiteral("storage"),
        QStringLiteral("files:read"),
        QStringLiteral("network"),
    };
}

QString TileExtension::permissionLabel(const QString &perm)
{
    if (perm == QLatin1String("channels:read"))
        return QObject::tr("读取实时通道与历史采样数据");
    if (perm == QLatin1String("terminal:read"))
        return QObject::tr("读取终端收发文本流与最近日志");
    if (perm == QLatin1String("frames:read"))
        return QObject::tr("读取协议解析帧与原始字节流");
    if (perm == QLatin1String("timewindow:control"))
        return QObject::tr("同步并控制工作台公共时间窗与测量游标");
    if (perm == QLatin1String("device:send"))
        return QObject::tr("向已连接设备发送指令（高权限）");
    if (perm == QLatin1String("automation"))
        return QObject::tr("读写自动化全局变量与触发流程（高权限）");
    if (perm == QLatin1String("theme:read"))
        return QObject::tr("读取软件外观主题与配色");
    if (perm == QLatin1String("storage"))
        return QObject::tr("保存与恢复控件配置到工作台布局");
    if (perm == QLatin1String("files:read"))
        return QObject::tr("读取侧边栏「文件」列表中的文件");
    if (perm == QLatin1String("network"))
        return QObject::tr("访问外部网络资源与在线接口（高权限）");
    return perm;
}

bool TileExtension::isDangerousPermission(const QString &perm)
{
    return perm == QLatin1String("device:send")
           || perm == QLatin1String("automation")
           || perm == QLatin1String("network");
}

QJsonObject TileExtension::queryChannelRange(const ChannelStore *store,
                                             const QJsonValue &nameOrIndex,
                                             qint64 fromFrame,
                                             qint64 count,
                                             int targetPoints)
{
    auto emptyResult = []() {
        return QJsonObject{
            {QStringLiteral("index"), -1},
            {QStringLiteral("name"), QString()},
            {QStringLiteral("unit"), QString()},
            {QStringLiteral("totalFrames"), 0},
            {QStringLiteral("oldestFrame"), 0},
            {QStringLiteral("firstFrame"), 0},
            {QStringLiteral("lastFrame"), -1},
            {QStringLiteral("sampleCount"), 0},
            {QStringLiteral("decimated"), false},
            {QStringLiteral("frames"), QJsonArray()},
            {QStringLiteral("values"), QJsonArray()},
        };
    };

    if (!store || store->count() <= 0)
        return emptyResult();

    int idx = -1;
    if (nameOrIndex.isDouble()) {
        idx = nameOrIndex.toInt(-1);
    } else {
        const QString key = nameOrIndex.toString().trimmed();
        bool ok = false;
        const int parsed = key.toInt(&ok);
        idx = ok ? parsed : store->findChannel(key);
    }
    if (idx < 0 || idx >= store->count())
        return emptyResult();

    const auto &ch = store->channel(idx);
    const qint64 total = store->totalFrames();
    const qsizetype n = ch.samples.size();
    const qint64 oldest = total - qint64(n);

    if (count <= 0)
        count = qMin<qint64>(n, 5000);
    targetPoints = qBound(16, targetPoints, 4000);

    qint64 startFrame = 0;
    qint64 endFrame = 0;
    if (fromFrame < 0) {
        startFrame = qMax(oldest, total - count);
        endFrame = total;
    } else {
        startFrame = qMax(oldest, fromFrame);
        endFrame = qMin(total, startFrame + count);
    }
    const qint64 actualCount = qMax<qint64>(0, endFrame - startFrame);

    QJsonArray frames;
    QJsonArray values;
    bool decimated = false;

    if (actualCount > 0) {
        const qsizetype bufStart = qsizetype(startFrame - oldest);
        if (actualCount <= targetPoints) {
            qint64 i = 0;
            ch.samples.forEach(bufStart, qsizetype(actualCount), [&](float v) {
                frames.append(startFrame + i);
                if (std::isfinite(v))
                    values.append(double(v));
                else
                    values.append(QJsonValue::Null);
                ++i;
            });
        } else {
            decimated = true;
            const qint64 buckets = qMax<qint64>(1, targetPoints / 2);
            qint64 b = 0;
            qint64 bEnd = (actualCount * (b + 1)) / buckets;
            bool hasFinite = false;
            qint64 minIdx = -1;
            qint64 maxIdx = -1;
            float minVal = std::numeric_limits<float>::infinity();
            float maxVal = -std::numeric_limits<float>::infinity();
            qint64 bStart = 0;

            auto flushBucket = [&]() {
                if (!hasFinite) {
                    frames.append(startFrame + (bStart + bEnd) / 2);
                    values.append(QJsonValue::Null);
                } else if (minIdx == maxIdx) {
                    frames.append(startFrame + minIdx);
                    values.append(double(minVal));
                } else if (minIdx < maxIdx) {
                    frames.append(startFrame + minIdx);
                    values.append(double(minVal));
                    frames.append(startFrame + maxIdx);
                    values.append(double(maxVal));
                } else {
                    frames.append(startFrame + maxIdx);
                    values.append(double(maxVal));
                    frames.append(startFrame + minIdx);
                    values.append(double(minVal));
                }
            };

            qint64 i = 0;
            ch.samples.forEach(bufStart, qsizetype(actualCount), [&](float v) {
                if (i >= bEnd) {
                    flushBucket();
                    ++b;
                    bStart = bEnd;
                    bEnd = (actualCount * (b + 1)) / buckets;
                    hasFinite = false;
                    minIdx = -1;
                    maxIdx = -1;
                    minVal = std::numeric_limits<float>::infinity();
                    maxVal = -std::numeric_limits<float>::infinity();
                }
                if (std::isfinite(v)) {
                    if (!hasFinite || v < minVal) {
                        minVal = v;
                        minIdx = i;
                    }
                    if (!hasFinite || v > maxVal) {
                        maxVal = v;
                        maxIdx = i;
                    }
                    hasFinite = true;
                }
                ++i;
            });
            flushBucket();
        }
    }

    return QJsonObject{
        {QStringLiteral("index"), idx},
        {QStringLiteral("name"), ch.name},
        {QStringLiteral("unit"), ch.unit},
        {QStringLiteral("totalFrames"), total},
        {QStringLiteral("oldestFrame"), oldest},
        {QStringLiteral("firstFrame"), actualCount > 0 ? startFrame : 0},
        {QStringLiteral("lastFrame"), actualCount > 0 ? (endFrame - 1) : -1},
        {QStringLiteral("sampleCount"), actualCount},
        {QStringLiteral("decimated"), decimated},
        {QStringLiteral("frames"), frames},
        {QStringLiteral("values"), values},
    };
}

QJsonObject TileExtension::toManifestJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("id"), id);
    obj.insert(QStringLiteral("name"), name);
    obj.insert(QStringLiteral("version"), version.isEmpty() ? QStringLiteral("1.0.0") : version);
    if (minApiVersion > 1)
        obj.insert(QStringLiteral("minApiVersion"), minApiVersion);
    if (!author.isEmpty())
        obj.insert(QStringLiteral("author"), author);
    obj.insert(QStringLiteral("category"), category.isEmpty() ? QStringLiteral("自定义控件") : category);
    if (!description.isEmpty())
        obj.insert(QStringLiteral("description"), description);
    obj.insert(QStringLiteral("entry"), entry.isEmpty() ? QStringLiteral("index.html") : entry);
    obj.insert(QStringLiteral("defaultSize"), QJsonArray{qMax(12, defaultSize.width()), qMax(10, defaultSize.height())});
    obj.insert(QStringLiteral("minSize"), QJsonArray{qMax(12, minSize.width()), qMax(10, minSize.height())});
    obj.insert(QStringLiteral("permissions"), QJsonArray::fromStringList(sanitizePermissions(permissions)));
    if (!defaultSettings.isEmpty())
        obj.insert(QStringLiteral("defaultSettings"), defaultSettings);
    return obj;
}

std::optional<TileExtension> TileExtension::fromManifestJson(const QJsonObject &obj, QString *error)
{
    TileExtension ext;
    ext.id = obj.value(QStringLiteral("id")).toString().trimmed();
    if (!isValidId(ext.id)) {
        if (error)
            *error = QObject::tr("控件 ID 无效：需为 2~48 位小写字母、数字、连字符(-)或下划线(_)，且以字母或数字开头。");
        return std::nullopt;
    }
    ext.name = obj.value(QStringLiteral("name")).toString().trimmed();
    if (ext.name.isEmpty()) {
        if (error)
            *error = QObject::tr("控件名称不能为空。");
        return std::nullopt;
    }
    ext.version = obj.value(QStringLiteral("version")).toString(QStringLiteral("1.0.0")).trimmed();
    if (ext.version.isEmpty())
        ext.version = QStringLiteral("1.0.0");
    ext.minApiVersion = qMax(1, obj.value(QStringLiteral("minApiVersion")).toInt(1));
    ext.author = obj.value(QStringLiteral("author")).toString().trimmed();
    ext.category = obj.value(QStringLiteral("category")).toString(QStringLiteral("自定义控件")).trimmed();
    if (ext.category.isEmpty())
        ext.category = QStringLiteral("自定义控件");
    ext.description = obj.value(QStringLiteral("description")).toString().trimmed();
    ext.entry = obj.value(QStringLiteral("entry")).toString(QStringLiteral("index.html")).trimmed();
    if (!isValidRelativePath(ext.entry)) {
        if (error)
            *error = QObject::tr("入口文件名无效：%1").arg(ext.entry);
        return std::nullopt;
    }

    const QJsonArray defArr = obj.value(QStringLiteral("defaultSize")).toArray();
    if (defArr.size() == 2) {
        ext.defaultSize = QSize(qBound(12, defArr.at(0).toInt(60), 240),
                                qBound(10, defArr.at(1).toInt(36), 200));
    }
    const QJsonArray minArr = obj.value(QStringLiteral("minSize")).toArray();
    if (minArr.size() == 2) {
        ext.minSize = QSize(qBound(12, minArr.at(0).toInt(24), 240),
                            qBound(10, minArr.at(1).toInt(16), 200));
    }
    ext.defaultSize = ext.defaultSize.expandedTo(ext.minSize);

    if (obj.contains(QStringLiteral("permissions"))) {
        QStringList perms;
        for (const QJsonValue &v : obj.value(QStringLiteral("permissions")).toArray())
            perms.append(v.toString());
        ext.permissions = sanitizePermissions(perms);
    }
    ext.defaultSettings = obj.value(QStringLiteral("defaultSettings")).toObject();
    return ext;
}

TileExtensionStore::TileExtensionStore(const QString &rootDir, QObject *parent)
    : QObject(parent)
    , m_rootDir(rootDir.isEmpty()
                    ? QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/custom-tiles")
                    : QDir(rootDir).absolutePath())
    , m_watcher(new QFileSystemWatcher(this))
    , m_watchDebounce(new QTimer(this))
{
    m_watchDebounce->setSingleShot(true);
    m_watchDebounce->setInterval(kWatchDebounceMs);
    connect(m_watcher, &QFileSystemWatcher::directoryChanged, this, &TileExtensionStore::scheduleWatchReload);
    connect(m_watcher, &QFileSystemWatcher::fileChanged, this, &TileExtensionStore::scheduleWatchReload);
    connect(m_watchDebounce, &QTimer::timeout, this, &TileExtensionStore::processDirtyLinkedExtensions);
}

QString TileExtensionStore::extensionDir(const QString &id) const
{
    return QDir(m_rootDir).filePath(id);
}

QString TileExtensionStore::devLinksFilePath() const
{
    return QDir(m_rootDir).filePath(QStringLiteral("dev_links.json"));
}

QMap<QString, QString> TileExtensionStore::loadDevLinks() const
{
    QMap<QString, QString> links;
    QFile f(devLinksFilePath());
    if (!f.open(QIODevice::ReadOnly))
        return links;
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject())
        return links;
    const QJsonObject obj = doc.object();
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        const QString id = it.key().trimmed();
        const QString path = QDir(it.value().toString()).absolutePath();
        if (TileExtension::isValidId(id) && !path.isEmpty())
            links.insert(id, path);
    }
    return links;
}

bool TileExtensionStore::saveDevLinks(const QMap<QString, QString> &links, QString *error) const
{
    QJsonObject obj;
    for (auto it = links.constBegin(); it != links.constEnd(); ++it)
        obj.insert(it.key(), it.value());
    return writeAtomicFile(devLinksFilePath(), QJsonDocument(obj).toJson(QJsonDocument::Indented), error);
}

std::optional<TileExtension> TileExtensionStore::loadFromDirectory(const QString &dirPath,
                                                                   QMap<QString, QByteArray> *allExtraFiles,
                                                                   QString *error)
{
    const QDir extDir(dirPath);
    if (!extDir.exists()) {
        if (error)
            *error = tr("目录不存在：%1").arg(dirPath);
        return std::nullopt;
    }
    QFile mf(extDir.filePath(QStringLiteral("manifest.json")));
    if (!mf.open(QIODevice::ReadOnly)) {
        if (error)
            *error = tr("目录中缺少 manifest.json：%1").arg(dirPath);
        return std::nullopt;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(mf.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error)
            *error = tr("manifest.json 解析失败：%1").arg(pe.errorString());
        return std::nullopt;
    }
    auto ext = TileExtension::fromManifestJson(doc.object(), error);
    if (!ext)
        return std::nullopt;

    QFile entryFile(extDir.filePath(ext->entry));
    if (!entryFile.open(QIODevice::ReadOnly)) {
        if (error)
            *error = tr("缺少入口文件 %1").arg(ext->entry);
        return std::nullopt;
    }
    ext->html = QString::fromUtf8(entryFile.readAll());
    ext->dirPath = extDir.absolutePath();

    if (allExtraFiles) {
        allExtraFiles->clear();
        QDirIterator it(extDir.absolutePath(), QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString absPath = it.next();
            const QString relPath = extDir.relativeFilePath(absPath);
            if (relPath == QLatin1String("manifest.json")
                || relPath == QLatin1String("velix.d.ts")
                || relPath.endsWith(QLatin1String(".DS_Store"))
                || relPath == ext->entry
                || !TileExtension::isValidRelativePath(relPath)) {
                continue;
            }
            QFile ef(absPath);
            if (ef.open(QIODevice::ReadOnly))
                allExtraFiles->insert(relPath, ef.readAll());
        }
    }
    return ext;
}

void TileExtensionStore::syncWatcher()
{
    const QStringList curDirs = m_watcher->directories();
    if (!curDirs.isEmpty())
        m_watcher->removePaths(curDirs);
    const QStringList curFiles = m_watcher->files();
    if (!curFiles.isEmpty())
        m_watcher->removePaths(curFiles);

    QStringList dirsToWatch;
    QStringList filesToWatch;
    for (const TileExtension &ext : std::as_const(m_extensions)) {
        if (!ext.isDevLinked())
            continue;
        const QDir dir(ext.sourceDir);
        if (!dir.exists())
            continue;
        dirsToWatch.append(dir.absolutePath());
        const QString manifestPath = dir.filePath(QStringLiteral("manifest.json"));
        if (QFile::exists(manifestPath))
            filesToWatch.append(manifestPath);
        const QString entryPath = dir.filePath(ext.entry);
        if (QFile::exists(entryPath))
            filesToWatch.append(entryPath);
        QDirIterator it(dir.absolutePath(), QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot,
                        QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QFileInfo fi(it.next());
            if (fi.isDir()) {
                dirsToWatch.append(fi.absoluteFilePath());
            } else if (fi.fileName() != QLatin1String(".DS_Store")
                       && fi.fileName() != QLatin1String("velix.d.ts")) {
                filesToWatch.append(fi.absoluteFilePath());
            }
        }
    }
    dirsToWatch.removeDuplicates();
    filesToWatch.removeDuplicates();
    if (!dirsToWatch.isEmpty())
        m_watcher->addPaths(dirsToWatch);
    if (!filesToWatch.isEmpty())
        m_watcher->addPaths(filesToWatch);
}

void TileExtensionStore::scheduleWatchReload(const QString &changedPath)
{
    if (m_suppressWatch)
        return;
    const QString cleanChanged = QDir::cleanPath(changedPath);
    for (const TileExtension &ext : std::as_const(m_extensions)) {
        if (!ext.isDevLinked())
            continue;
        const QString base = QDir::cleanPath(ext.sourceDir);
        if (cleanChanged == base || cleanChanged.startsWith(base + QLatin1Char('/')))
            m_dirtyLinkedIds.insert(ext.id);
    }
    if (!m_dirtyLinkedIds.isEmpty())
        m_watchDebounce->start();
}

void TileExtensionStore::processDirtyLinkedExtensions()
{
    const QSet<QString> ids = m_dirtyLinkedIds;
    m_dirtyLinkedIds.clear();
    if (ids.isEmpty())
        return;

    QMap<QString, QString> links = loadDevLinks();
    QStringList updatedIds;
    QStringList removedIds;

    for (const QString &id : ids) {
        const QString extDir = links.value(id);
        if (extDir.isEmpty())
            continue;
        auto reloaded = loadFromDirectory(extDir);
        if (reloaded && reloaded->id == id) {
            reloaded->sourceDir = QDir(extDir).absolutePath();
            bool replaced = false;
            for (TileExtension &item : m_extensions) {
                if (item.id == id) {
                    item = *reloaded;
                    replaced = true;
                    break;
                }
            }
            if (!replaced)
                m_extensions.append(*reloaded);
            updatedIds.append(id);
        } else if (!QDir(extDir).exists()) {
            links.remove(id);
            saveDevLinks(links);
            for (int i = 0; i < m_extensions.size(); ++i) {
                if (m_extensions.at(i).id == id) {
                    m_extensions.removeAt(i);
                    removedIds.append(id);
                    break;
                }
            }
        }
    }

    std::sort(m_extensions.begin(), m_extensions.end(), [](const TileExtension &a, const TileExtension &b) {
        return a.name.localeAwareCompare(b.name) < 0;
    });
    syncWatcher();

    for (const QString &id : std::as_const(updatedIds))
        emit extensionUpserted(id);
    for (const QString &id : std::as_const(removedIds))
        emit extensionRemoved(id);
    if (!updatedIds.isEmpty() || !removedIds.isEmpty())
        emit changed();
}

std::optional<TileExtension> TileExtensionStore::find(const QString &id) const
{
    for (const TileExtension &ext : m_extensions) {
        if (ext.id == id)
            return ext;
    }
    for (const TileExtension &ext : m_provided) {
        if (ext.id == id)
            return ext;
    }
    return std::nullopt;
}

void TileExtensionStore::setProvided(const QList<TileExtension> &tiles)
{
    QSet<QString> changedIds;
    for (const TileExtension &ext : std::as_const(m_provided))
        changedIds.insert(ext.id);
    for (const TileExtension &ext : tiles)
        changedIds.insert(ext.id);
    m_provided = tiles;
    // 扩展控件取代的旧自定义控件：删掉(删除时发 extensionRemoved，工作台上的旧控件改用扩展控件)
    for (const TileExtension &ext : tiles) {
        for (const QString &oldId : ext.replaces) {
            changedIds.insert(oldId);
            const bool own = std::any_of(m_extensions.cbegin(), m_extensions.cend(),
                                         [&](const TileExtension &e) { return e.id == oldId; });
            QString error;
            if (own && !remove(oldId, &error))  // remove 会重读 m_extensions，所以先查完再删
                qWarning("TileExtensionStore: %s", qPrintable(error));
        }
    }
    emit changed();
    // 工作台上已经放着的扩展控件跟着刷新(没了的显示「找不到」)
    for (const QString &id : std::as_const(changedIds))
        emit extensionUpserted(id);
}

QString TileExtensionStore::resolveId(const QString &id) const
{
    for (const TileExtension &ext : m_extensions) {
        if (ext.id == id)
            return id;
    }
    for (const TileExtension &ext : m_provided) {
        if (ext.replaces.contains(id))
            return ext.id;
    }
    return id;
}

bool TileExtensionStore::isProvided(const QString &id) const
{
    for (const TileExtension &ext : m_extensions) {
        if (ext.id == id)
            return false;
    }
    for (const TileExtension &ext : m_provided) {
        if (ext.id == id)
            return true;
    }
    return false;
}

bool TileExtensionStore::contains(const QString &id) const
{
    return find(id).has_value();
}

void TileExtensionStore::reload()
{
    m_extensions.clear();
    const QDir root(m_rootDir);
    if (root.exists()) {
        const QStringList dirs = root.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
        for (const QString &dirName : dirs) {
            auto ext = loadFromDirectory(root.filePath(dirName));
            if (ext && ext->id == dirName) {
                ext->sourceDir.clear();
                m_extensions.append(*ext);
            }
        }
    }

    const QMap<QString, QString> links = loadDevLinks();
    for (auto it = links.constBegin(); it != links.constEnd(); ++it) {
        auto ext = loadFromDirectory(it.value());
        if (!ext || ext->id != it.key())
            continue;
        ext->sourceDir = QDir(it.value()).absolutePath();
        bool replaced = false;
        for (TileExtension &item : m_extensions) {
            if (item.id == ext->id) {
                item = *ext;
                replaced = true;
                break;
            }
        }
        if (!replaced)
            m_extensions.append(*ext);
    }

    std::sort(m_extensions.begin(), m_extensions.end(), [](const TileExtension &a, const TileExtension &b) {
        return a.name.localeAwareCompare(b.name) < 0;
    });
    syncWatcher();
    emit changed();
}

bool TileExtensionStore::installOrUpdate(const TileExtension &ext,
                                         const QMap<QString, QByteArray> &extraFiles,
                                         QString *error)
{
    TileExtension clean = ext;
    clean.id = clean.id.trimmed();
    clean.name = clean.name.trimmed();
    if (clean.entry.trimmed().isEmpty())
        clean.entry = QStringLiteral("index.html");
    clean.permissions = sanitizePermissions(clean.permissions);
    if (clean.version.trimmed().isEmpty())
        clean.version = QStringLiteral("1.0.0");
    if (clean.category.trimmed().isEmpty())
        clean.category = QStringLiteral("自定义控件");

    if (!TileExtension::isValidId(clean.id)) {
        if (error)
            *error = tr("控件 ID 无效：需为 2~48 位小写字母、数字、连字符(-)或下划线(_)。");
        return false;
    }
    if (clean.name.isEmpty()) {
        if (error)
            *error = tr("控件名称不能为空。");
        return false;
    }
    if (!TileExtension::isValidRelativePath(clean.entry)) {
        if (error)
            *error = tr("入口文件路径无效：%1").arg(clean.entry);
        return false;
    }
    for (auto it = extraFiles.constBegin(); it != extraFiles.constEnd(); ++it) {
        if (!TileExtension::isValidRelativePath(it.key()) || it.key() == QLatin1String("manifest.json")) {
            if (error)
                *error = tr("附属文件路径非法：%1").arg(it.key());
            return false;
        }
    }

    const bool writeToExternal = clean.isDevLinked();
    const QString dirPath = writeToExternal ? QDir(clean.sourceDir).absolutePath() : extensionDir(clean.id);
    if (!QDir().mkpath(dirPath)) {
        if (error)
            *error = tr("无法创建控件目录：%1").arg(dirPath);
        return false;
    }

    m_suppressWatch = true;
    const QDir dir(dirPath);
    const QByteArray manifestBytes = QJsonDocument(clean.toManifestJson()).toJson(QJsonDocument::Indented);
    bool writeOk = writeAtomicFile(dir.filePath(QStringLiteral("manifest.json")), manifestBytes, error)
                   && writeAtomicFile(dir.filePath(clean.entry), clean.html.toUtf8(), error);
    if (writeOk) {
        for (auto it = extraFiles.constBegin(); it != extraFiles.constEnd(); ++it) {
            if (it.key() == clean.entry)
                continue;
            if (!writeAtomicFile(dir.filePath(it.key()), it.value(), error)) {
                writeOk = false;
                break;
            }
        }
    }
    m_suppressWatch = false;
    if (!writeOk)
        return false;

    QMap<QString, QString> links = loadDevLinks();
    if (writeToExternal) {
        links.insert(clean.id, dirPath);
        saveDevLinks(links);
    } else if (links.remove(clean.id) > 0) {
        saveDevLinks(links);
    }

    clean.dirPath = dir.absolutePath();
    bool replaced = false;
    for (TileExtension &item : m_extensions) {
        if (item.id == clean.id) {
            item = clean;
            replaced = true;
            break;
        }
    }
    if (!replaced)
        m_extensions.append(clean);
    std::sort(m_extensions.begin(), m_extensions.end(), [](const TileExtension &a, const TileExtension &b) {
        return a.name.localeAwareCompare(b.name) < 0;
    });

    syncWatcher();
    emit extensionUpserted(clean.id);
    emit changed();
    return true;
}

bool TileExtensionStore::remove(const QString &id, QString *error)
{
    if (!TileExtension::isValidId(id)) {
        if (error)
            *error = tr("控件 ID 无效：%1").arg(id);
        return false;
    }
    const auto existing = find(id);
    if (existing && existing->isDevLinked())
        return unlinkDevFolder(id, error);

    QMap<QString, QString> links = loadDevLinks();
    if (links.remove(id) > 0)
        saveDevLinks(links);

    const QString dirPath = extensionDir(id);
    QDir dir(dirPath);
    if (dir.exists() && !dir.removeRecursively()) {
        if (error)
            *error = tr("删除控件目录失败：%1").arg(dirPath);
        return false;
    }
    bool removed = false;
    for (int i = 0; i < m_extensions.size(); ++i) {
        if (m_extensions.at(i).id == id) {
            m_extensions.removeAt(i);
            removed = true;
            break;
        }
    }
    syncWatcher();
    if (removed) {
        emit extensionRemoved(id);
        emit changed();
    }
    return true;
}

bool TileExtensionStore::linkDevFolder(const QString &externalDir, QString *linkedId, QString *error)
{
    auto ext = loadFromDirectory(externalDir, nullptr, error);
    if (!ext)
        return false;
    const QString absExternal = QDir(externalDir).absolutePath();
    ext->sourceDir = absExternal;
    ext->dirPath = absExternal;

    QMap<QString, QString> links = loadDevLinks();
    links.insert(ext->id, absExternal);
    if (!saveDevLinks(links, error))
        return false;

    m_suppressWatch = true;
    ensureTypeDefinitionsInDir(absExternal);
    m_suppressWatch = false;

    bool replaced = false;
    for (TileExtension &item : m_extensions) {
        if (item.id == ext->id) {
            item = *ext;
            replaced = true;
            break;
        }
    }
    if (!replaced)
        m_extensions.append(*ext);
    std::sort(m_extensions.begin(), m_extensions.end(), [](const TileExtension &a, const TileExtension &b) {
        return a.name.localeAwareCompare(b.name) < 0;
    });

    syncWatcher();
    if (linkedId)
        *linkedId = ext->id;
    emit extensionUpserted(ext->id);
    emit changed();
    return true;
}

bool TileExtensionStore::createExternalDevProject(const QString &targetDir,
                                                  const TileExtension &tpl,
                                                  QString *error)
{
    TileExtension clean = tpl;
    clean.sourceDir = QDir(targetDir).absolutePath();
    if (!installOrUpdate(clean, {}, error))
        return false;
    m_suppressWatch = true;
    ensureTypeDefinitionsInDir(clean.sourceDir);
    m_suppressWatch = false;
    return true;
}

bool TileExtensionStore::importFromFolder(const QString &externalDir,
                                          QString *installedId,
                                          QString *error)
{
    QMap<QString, QByteArray> extraFiles;
    auto ext = loadFromDirectory(externalDir, &extraFiles, error);
    if (!ext)
        return false;
    ext->sourceDir.clear();  // 转为软件内部独立托管副本
    if (!installOrUpdate(*ext, extraFiles, error))
        return false;
    if (installedId)
        *installedId = ext->id;
    return true;
}

bool TileExtensionStore::adoptDevFolder(const QString &id, QString *error)
{
    const auto existing = find(id);
    if (!existing) {
        if (error)
            *error = tr("未找到自定义控件：%1").arg(id);
        return false;
    }
    if (!existing->isDevLinked())
        return true;
    return importFromFolder(existing->sourceDir, nullptr, error);
}

bool TileExtensionStore::unlinkDevFolder(const QString &id, QString *error)
{
    QMap<QString, QString> links = loadDevLinks();
    const bool hadLink = links.remove(id) > 0;
    if (hadLink && !saveDevLinks(links, error))
        return false;

    const QDir managedDir(extensionDir(id));
    if (auto managed = loadFromDirectory(managedDir.absolutePath())) {
        managed->sourceDir.clear();
        for (TileExtension &item : m_extensions) {
            if (item.id == id) {
                item = *managed;
                break;
            }
        }
        syncWatcher();
        emit extensionUpserted(id);
        emit changed();
        return true;
    }

    bool removed = false;
    for (int i = 0; i < m_extensions.size(); ++i) {
        if (m_extensions.at(i).id == id) {
            m_extensions.removeAt(i);
            removed = true;
            break;
        }
    }
    syncWatcher();
    if (removed) {
        emit extensionRemoved(id);
        emit changed();
    }
    return true;
}

QJsonObject TileExtensionStore::exportPackageToJson(const QString &id, QString *error) const
{
    const auto ext = find(id);
    if (!ext) {
        if (error)
            *error = tr("未找到自定义控件：%1").arg(id);
        return {};
    }
    const QDir dir(ext->dirPath.isEmpty() ? extensionDir(id) : ext->dirPath);
    QJsonObject filesObj;
    if (dir.exists()) {
        QDirIterator it(dir.absolutePath(), QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString absPath = it.next();
            const QString relPath = dir.relativeFilePath(absPath);
            if (relPath == QLatin1String("manifest.json")
                || relPath == QLatin1String("velix.d.ts")
                || relPath.endsWith(QLatin1String(".DS_Store"))
                || !TileExtension::isValidRelativePath(relPath))
                continue;
            QFile f(absPath);
            if (!f.open(QIODevice::ReadOnly)) {
                if (error)
                    *error = tr("无法读取文件 %1：%2").arg(relPath, f.errorString());
                return {};
            }
            const QByteArray raw = f.readAll();
            QJsonObject entry;
            if (isStrictUtf8Text(raw)) {
                entry.insert(QStringLiteral("encoding"), QStringLiteral("utf8"));
                entry.insert(QStringLiteral("data"), QString::fromUtf8(raw));
            } else {
                entry.insert(QStringLiteral("encoding"), QStringLiteral("base64"));
                entry.insert(QStringLiteral("data"), QString::fromLatin1(raw.toBase64()));
            }
            filesObj.insert(relPath, entry);
        }
    }

    if (!filesObj.contains(ext->entry)) {
        filesObj.insert(ext->entry, QJsonObject{
            {QStringLiteral("encoding"), QStringLiteral("utf8")},
            {QStringLiteral("data"), ext->html},
        });
    }

    QJsonObject pkg;
    pkg.insert(QStringLiteral("velixTile"), kPackageFormatVersion);
    pkg.insert(QStringLiteral("exportedAt"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    pkg.insert(QStringLiteral("manifest"), ext->toManifestJson());
    pkg.insert(QStringLiteral("files"), filesObj);
    return pkg;
}

bool TileExtensionStore::exportPackage(const QString &id, const QString &filePath, QString *error) const
{
    const QJsonObject pkg = exportPackageToJson(id, error);
    if (pkg.isEmpty())
        return false;
    return writeAtomicFile(filePath, QJsonDocument(pkg).toJson(QJsonDocument::Indented), error);
}

bool TileExtensionStore::parsePackageJson(const QJsonObject &pkg,
                                          TileExtension *out,
                                          QMap<QString, QByteArray> *extraFiles,
                                          QString *error)
{
    if (pkg.value(QStringLiteral("velixTile")).toInt() != kPackageFormatVersion) {
        if (error)
            *error = tr("不支持的 .velixtile 格式或版本号");
        return false;
    }
    auto ext = TileExtension::fromManifestJson(pkg.value(QStringLiteral("manifest")).toObject(), error);
    if (!ext)
        return false;

    const QJsonObject filesObj = pkg.value(QStringLiteral("files")).toObject();
    if (!filesObj.contains(ext->entry)) {
        if (error)
            *error = tr("安装包缺少入口文件：%1").arg(ext->entry);
        return false;
    }

    QMap<QString, QByteArray> decodedExtra;
    for (auto it = filesObj.constBegin(); it != filesObj.constEnd(); ++it) {
        const QString relPath = it.key();
        if (!TileExtension::isValidRelativePath(relPath) || relPath == QLatin1String("manifest.json")) {
            if (error)
                *error = tr("安装包包含非法路径：%1").arg(relPath);
            return false;
        }
        const QJsonObject fileObj = it.value().toObject();
        const QString encoding = fileObj.value(QStringLiteral("encoding")).toString(QStringLiteral("utf8"));
        const QString dataStr = fileObj.value(QStringLiteral("data")).toString();
        const QByteArray bytes = (encoding == QLatin1String("base64"))
                                     ? QByteArray::fromBase64(dataStr.toLatin1())
                                     : dataStr.toUtf8();
        if (relPath == ext->entry)
            ext->html = QString::fromUtf8(bytes);
        else
            decodedExtra.insert(relPath, bytes);
    }

    if (out)
        *out = *ext;
    if (extraFiles)
        *extraFiles = decodedExtra;
    return true;
}

bool TileExtensionStore::parsePackage(const QString &filePath,
                                      TileExtension *out,
                                      QMap<QString, QByteArray> *extraFiles,
                                      QString *error)
{
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error)
            *error = tr("无法打开安装包：%1").arg(f.errorString());
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error)
            *error = tr("安装包不是有效的 JSON 格式：%1").arg(pe.errorString());
        return false;
    }
    return parsePackageJson(doc.object(), out, extraFiles, error);
}

bool TileExtensionStore::importPackageJson(const QJsonObject &pkg, QString *installedId, QString *error)
{
    TileExtension ext;
    QMap<QString, QByteArray> extra;
    if (!parsePackageJson(pkg, &ext, &extra, error))
        return false;
    ext.sourceDir.clear();  // 导入的一定由软件独立托管
    if (!installOrUpdate(ext, extra, error))
        return false;
    if (installedId)
        *installedId = ext.id;
    return true;
}

bool TileExtensionStore::importPackage(const QString &filePath, QString *installedId, QString *error)
{
    TileExtension ext;
    QMap<QString, QByteArray> extra;
    if (!parsePackage(filePath, &ext, &extra, error))
        return false;
    ext.sourceDir.clear();
    if (!installOrUpdate(ext, extra, error))
        return false;
    if (installedId)
        *installedId = ext.id;
    return true;
}

QStringList TileExtensionStore::referencedCustomTileIds(const QJsonObject &workspaceLayout)
{
    QStringList ids;
    const QString prefix = QStringLiteral("custom:");
    const QJsonArray pages = workspaceLayout.value(QStringLiteral("pages")).toArray();
    for (const QJsonValue &pv : pages) {
        const QJsonArray tiles = pv.toObject().value(QStringLiteral("tiles")).toArray();
        for (const QJsonValue &tv : tiles) {
            const QString type = tv.toObject().value(QStringLiteral("type")).toString();
            if (type.startsWith(prefix)) {
                const QString id = type.mid(prefix.size());
                if (TileExtension::isValidId(id) && !ids.contains(id))
                    ids.append(id);
            }
        }
    }
    return ids;
}

TileExtension TileExtensionStore::createStarterTemplate(const QString &id, const QString &name, const QString &kind)
{
    TileExtension ext;
    ext.id = TileExtension::isValidId(id) ? id : QStringLiteral("custom-widget");
    ext.name = name.trimmed().isEmpty() ? QStringLiteral("自定义控件") : name.trimmed();
    ext.version = QStringLiteral("1.0.0");
    ext.author = QStringLiteral("User");
    ext.category = QStringLiteral("自定义控件");
    ext.entry = QStringLiteral("index.html");
    ext.permissions = {
        QStringLiteral("channels:read"),
        QStringLiteral("device:send"),
        QStringLiteral("automation"),
        QStringLiteral("theme:read"),
        QStringLiteral("storage"),
    };

    if (kind == QLatin1String("dashboard")) {
        ext.description = QStringLiteral("多通道实时卡片 + 历史轨迹预览（支持读取频道历史样本）");
        ext.defaultSize = QSize(80, 44);
        ext.minSize = QSize(44, 24);
        ext.html = QStringLiteral(R"HTML(<!doctype html>
<html>
<head>
<meta charset="utf-8">
<style>
  * { box-sizing: border-box; margin: 0; padding: 0; }
  body {
    font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", sans-serif;
    color: var(--velix-text);
    background: transparent;
    padding: 8px;
    height: 100vh;
    display: flex;
    flex-direction: column;
    gap: 8px;
    overflow: hidden;
    user-select: none;
  }
  .toolbar {
    display: flex;
    align-items: center;
    justify-content: space-between;
    font-size: 11px;
    color: var(--velix-muted);
  }
  .pill {
    padding: 2px 7px;
    border-radius: 999px;
    border: 1px solid var(--velix-border);
    color: var(--velix-accent);
  }
  .grid {
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(90px, 1fr));
    gap: 6px;
  }
  .card {
    background: var(--velix-surface);
    border: 1px solid var(--velix-border);
    border-radius: 7px;
    padding: 6px 8px;
  }
  .cname { font-size: 11px; color: var(--velix-muted); white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
  .cval { font-size: 16px; font-weight: 600; margin-top: 2px; font-variant-numeric: tabular-nums; }
  .cunit { font-size: 10px; color: var(--velix-muted); margin-left: 3px; }
  canvas {
    flex: 1;
    width: 100%;
    min-height: 46px;
    border: 1px solid var(--velix-border);
    border-radius: 7px;
    background: var(--velix-surface);
  }
</style>
</head>
<body>
  <div class="toolbar">
    <span id="status">等待通道数据…</span>
    <span class="pill" id="count">0 CH</span>
  </div>
  <div class="grid" id="cards"></div>
  <canvas id="spark"></canvas>
<script>
  /// <reference path="./velix.d.ts" />
  let history = [];
  const canvas = document.getElementById('spark');
  const ctx = canvas.getContext('2d');

  async function initHistory() {
    try {
      const res = await velix.channels.history(0, 120);
      if (res && Array.isArray(res.values)) {
        history = res.values.filter(Number.isFinite);
        drawSpark(velix.channels.get(0)?.color);
      }
    } catch (e) {}
  }

  function render(channels) {
    document.getElementById('count').textContent = channels.length + ' CH';
    document.getElementById('status').textContent = channels.length ? '实时监测中' : '未收到通道数据';
    const top = channels.slice(0, 4);
    const cards = document.getElementById('cards');
    cards.innerHTML = top.map(ch => `
      <div class="card">
        <div class="cname" style="color:${ch.color || 'var(--velix-muted)'}">${ch.name}</div>
        <div class="cval">${Number.isFinite(ch.value) ? ch.value.toFixed(2) : '--'}<span class="cunit">${ch.unit || ''}</span></div>
      </div>
    `).join('');

    if (channels.length > 0 && Number.isFinite(channels[0].value)) {
      history.push(channels[0].value);
      if (history.length > 120) history.shift();
    }
    drawSpark(channels[0]?.color);
  }

  function drawSpark(color) {
    const dpr = window.devicePixelRatio || 1;
    const w = canvas.clientWidth, h = canvas.clientHeight;
    if (!w || !h) return;
    canvas.width = w * dpr;
    canvas.height = h * dpr;
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, w, h);
    if (history.length < 2) return;
    const min = Math.min(...history), max = Math.max(...history);
    const span = (max - min) || 1;
    ctx.strokeStyle = color || getComputedStyle(document.documentElement).getPropertyValue('--velix-accent');
    ctx.lineWidth = 2;
    ctx.beginPath();
    history.forEach((v, i) => {
      const x = (i / (history.length - 1)) * (w - 12) + 6;
      const y = h - 6 - ((v - min) / span) * (h - 12);
      if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
    });
    ctx.stroke();
  }

  velix.channels.onFrame(render);
  velix.theme.onChange(() => render(velix.channels.list()));
  window.addEventListener('resize', () => drawSpark());
  initHistory();
  render(velix.channels.list());
</script>
</body>
</html>
)HTML");
    } else if (kind == QLatin1String("blank")) {
        ext.description = QStringLiteral("极简空白工作台控件模板，附带 window.velix 接口示例");
        ext.defaultSize = QSize(60, 34);
        ext.minSize = QSize(24, 16);
        ext.html = QStringLiteral(R"HTML(<!doctype html>
<html>
<head>
<meta charset="utf-8">
<style>
  * { box-sizing: border-box; }
  body {
    margin: 0;
    padding: 10px;
    height: 100vh;
    font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", sans-serif;
    color: var(--velix-text);
    background: transparent;
    display: flex;
    flex-direction: column;
    justify-content: center;
    gap: 8px;
  }
  .row { display: flex; align-items: center; justify-content: space-between; gap: 8px; }
  button {
    border: 1px solid var(--velix-border);
    background: var(--velix-surface);
    color: var(--velix-text);
    border-radius: 6px;
    padding: 5px 10px;
    cursor: pointer;
    font-size: 12px;
  }
  button:hover { border-color: var(--velix-accent); color: var(--velix-accent); }
  .val { font-size: 20px; font-weight: 700; color: var(--velix-accent); }
  .hint { font-size: 11px; color: var(--velix-muted); }
</style>
</head>
<body>
  <div class="row">
    <div>
      <div class="hint" id="chName">通道 CH0</div>
      <div class="val" id="chValue">--</div>
    </div>
    <button id="sendBtn">发送测试指令</button>
  </div>
  <div class="hint" id="info">点击发送或修改代码实时热更新</div>
<script>
  /// <reference path="./velix.d.ts" />
  function update(channels) {
    const ch = channels[0];
    document.getElementById('chName').textContent = ch ? ch.name : '暂无通道';
    document.getElementById('chValue').textContent =
      ch && Number.isFinite(ch.value) ? (ch.value.toFixed(3) + ' ' + (ch.unit || '')) : '--';
  }
  document.getElementById('sendBtn').onclick = () => {
    velix.device.send('PING\r\n');
    document.getElementById('info').textContent = '已发送: PING';
  };
  velix.channels.onFrame(update);
  update(velix.channels.list());
</script>
</body>
</html>
)HTML");
    } else {
        ext.description = QStringLiteral("可绑定任意通道的环形 SVG 仪表，支持持久化量程与点击发送指令");
        ext.defaultSize = QSize(62, 40);
        ext.minSize = QSize(32, 24);
        ext.defaultSettings = QJsonObject{
            {QStringLiteral("channelIndex"), 0},
            {QStringLiteral("maxValue"), 100.0},
            {QStringLiteral("command"), QStringLiteral("STATUS\r\n")},
        };
        ext.html = QStringLiteral(R"HTML(<!doctype html>
<html>
<head>
<meta charset="utf-8">
<style>
  * { box-sizing: border-box; margin: 0; padding: 0; }
  body {
    height: 100vh;
    padding: 8px 10px;
    font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", sans-serif;
    color: var(--velix-text);
    background: transparent;
    display: flex;
    flex-direction: column;
    justify-content: space-between;
    user-select: none;
  }
  .center {
    flex: 1;
    display: flex;
    align-items: center;
    justify-content: center;
    position: relative;
  }
  svg { width: 100%; height: 100%; max-height: 140px; }
  .readout {
    position: absolute;
    text-align: center;
    pointer-events: none;
  }
  .num { font-size: 20px; font-weight: 700; font-variant-numeric: tabular-nums; }
  .unit { font-size: 11px; color: var(--velix-muted); }
  .footer {
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: 6px;
    font-size: 11px;
  }
  select, button {
    background: var(--velix-surface);
    color: var(--velix-text);
    border: 1px solid var(--velix-border);
    border-radius: 5px;
    padding: 2px 6px;
    font-size: 11px;
  }
  button { cursor: pointer; color: var(--velix-accent); }
  button:hover { border-color: var(--velix-accent); }
</style>
</head>
<body>
  <div class="center">
    <svg viewBox="0 0 120 88">
      <path d="M 18 76 A 46 46 0 1 1 102 76" fill="none" stroke="var(--velix-border)" stroke-width="8" stroke-linecap="round"/>
      <path id="arc" d="M 18 76 A 46 46 0 1 1 102 76" fill="none" stroke="var(--velix-accent)" stroke-width="8" stroke-linecap="round"
            stroke-dasharray="212" stroke-dashoffset="212" style="transition: stroke-dashoffset 120ms ease-out"/>
    </svg>
    <div class="readout">
      <div class="num" id="num">--</div>
      <div class="unit" id="unit">CH0</div>
    </div>
  </div>
  <div class="footer">
    <select id="picker"></select>
    <button id="cmdBtn" title="发送命令">触发</button>
  </div>
<script>
  /// <reference path="./velix.d.ts" />
  const TOTAL = 212;
  const arc = document.getElementById('arc');
  const numEl = document.getElementById('num');
  const unitEl = document.getElementById('unit');
  const picker = document.getElementById('picker');
  let selectedIndex = velix.storage.get('channelIndex', 0);

  function syncPicker(channels) {
    if (picker.options.length === channels.length && channels.length > 0) return;
    picker.innerHTML = channels.length
      ? channels.map((c, i) => `<option value="${i}">${c.name}</option>`).join('')
      : '<option value="0">CH0</option>';
    picker.value = String(Math.min(selectedIndex, Math.max(0, channels.length - 1)));
  }

  function render(channels) {
    syncPicker(channels);
    const ch = channels[selectedIndex] || channels[0];
    const maxVal = Number(velix.storage.get('maxValue', 100)) || 100;
    if (!ch || !Number.isFinite(ch.value)) {
      numEl.textContent = '--';
      unitEl.textContent = ch ? ch.name : '未绑定';
      arc.style.strokeDashoffset = TOTAL;
      return;
    }
    numEl.textContent = ch.value.toFixed(2);
    unitEl.textContent = ch.name + (ch.unit ? (' · ' + ch.unit) : '');
    const ratio = Math.max(0, Math.min(1, ch.value / maxVal));
    arc.style.strokeDashoffset = String(TOTAL * (1 - ratio));
    if (ch.color) arc.style.stroke = ch.color;
  }

  picker.onchange = () => {
    selectedIndex = Number(picker.value) || 0;
    velix.storage.set('channelIndex', selectedIndex);
    render(velix.channels.list());
  };
  document.getElementById('cmdBtn').onclick = () => {
    const cmd = velix.storage.get('command', 'STATUS\r\n');
    velix.device.send(cmd);
  };
  velix.channels.onFrame(render);
  velix.theme.onChange(() => render(velix.channels.list()));
  render(velix.channels.list());
</script>
</body>
</html>
)HTML");
    }
    return ext;
}

QString TileExtensionStore::sdkTypeDefinitions()
{
    return QStringLiteral(R"TS(// Auto-generated by VelixHost Custom Tile SDK v2
// Add `/// <reference path="./velix.d.ts" />` in your JS files for VS Code IntelliSense.

export {};

export type VelixPermission =
  | 'channels:read'
  | 'terminal:read'
  | 'frames:read'
  | 'timewindow:control'
  | 'device:send'
  | 'automation'
  | 'theme:read'
  | 'storage'
  | 'network';

export interface VelixChannel {
  index: number;
  name: string;
  unit: string;
  color: string;
  value: number | null;
  virtual?: boolean;
  static?: boolean;
}

export interface VelixChannelStats {
  count: number;
  totalFrames: number;
  bufferedFrames: number;
  capacity: number;
}

export interface VelixChannelHistoryResult {
  index: number;
  name: string;
  unit: string;
  values: Array<number | null>;
}

export interface VelixChannelRangeOptions {
  /** Starting frame number; omit or set < 0 to fetch the latest `count` frames. */
  fromFrame?: number;
  /** Number of source frames to query (default 5000). */
  count?: number;
  /** Target decimated output length (min-max bucketed in C++, 16..4000, default 1000). */
  targetPoints?: number;
}

export interface VelixChannelRangeResult {
  index: number;
  name: string;
  unit: string;
  totalFrames: number;
  oldestFrame: number;
  firstFrame: number;
  lastFrame: number;
  sampleCount: number;
  decimated: boolean;
  frames: number[];
  values: Array<number | null>;
}

export interface VelixTopologyEvent {
  channels: VelixChannel[];
  stats: VelixChannelStats;
}

export interface VelixTerminalLine {
  timestampMs: number;
  marker: string;
  text: string;
}

export interface VelixFrameRecord {
  sequence: number;
  timestampMs: number;
  kind: 'frame' | 'text' | 'info' | 'discarded' | 'unknown';
  source: string;
  length: number;
  rawHex: string;
  values: number[];
  note: string;
}

export interface VelixConnectionState {
  connected: boolean;
  connecting: boolean;
  description: string;
}

export interface VelixTimeWindowState {
  size: number;
  paused: boolean;
  firstFrame: number;
  count: number;
  viewFirst: number;
  span: number;
  frameIntervalUs: number;
  cursorsShown: boolean;
  cursorA: number;
  cursorB: number;
}

export interface VelixThemeChangeEvent {
  dark: boolean;
  colors: Record<string, string>;
}

export interface VelixSdk {
  readonly version: number;
  readonly sdkVersion: string;
  readonly extensionId: string;
  readonly permissions: readonly VelixPermission[];

  readonly channels: {
    list(): VelixChannel[];
    get(nameOrIndex: number | string): VelixChannel | null;
    stats(): VelixChannelStats;
    history(nameOrIndex?: number | string, maxPoints?: number): Promise<VelixChannelHistoryResult>;
    range(nameOrIndex?: number | string, opts?: VelixChannelRangeOptions): Promise<VelixChannelRangeResult>;
    onFrame(cb: (channels: VelixChannel[], stats?: VelixChannelStats) => void): () => void;
    onTopologyChange(cb: (event: VelixTopologyEvent) => void): () => void;
  };

  readonly terminal: {
    recent(limit?: number): Promise<VelixTerminalLine[]>;
    onLine(cb: (entry: VelixTerminalLine) => void): () => void;
  };

  readonly frames: {
    recent(limit?: number): Promise<VelixFrameRecord[]>;
    onFrame(cb: (record: VelixFrameRecord) => void): () => void;
  };

  readonly connection: {
    state(): VelixConnectionState;
    onChange(cb: (state: VelixConnectionState) => void): () => void;
  };

  readonly timeWindow: {
    state(): VelixTimeWindowState;
    onChange(cb: (state: VelixTimeWindowState) => void): () => void;
    setPaused(paused: boolean): boolean;
    setSize(frames: number): boolean;
    setCursorsShown(shown: boolean): boolean;
    setCursorFrame(cursor: 0 | 1 | 'A' | 'B', frame: number): boolean;
    scrollTo(scrollBackFrames: number): boolean;
  };

  readonly device: {
    send(data: string, opts?: { hex?: boolean }): boolean;
  };

  readonly automation: {
    getVar(name: string): Promise<string>;
    setVar(name: string, value: string | number | boolean): boolean;
    runFlow(flowId: string): boolean;
  };

  readonly theme: {
    isDark(): boolean;
    colors(): Record<string, string>;
    onChange(cb: (event: VelixThemeChangeEvent) => void): () => void;
  };

  readonly storage: {
    getAll(): Record<string, unknown>;
    get<T = unknown>(key: string, fallback?: T): T;
    set(key: string, value: unknown): boolean;
    setAll(obj: Record<string, unknown>): boolean;
  };

  readonly tile: {
    setTitle(title: string): void;
    /** 按内容的长宽比调整控件大小(宽度不变，挡住别的控件时改宽度)；布局锁定时不调整 */
    fitAspectRatio(width: number, height: number): void;
    /** 锁定长宽比：用户拖动缩放时保持这个比例；传 0, 0 取消 */
    setAspectLock(width: number, height: number): void;
  };

  readonly files: {
    list(): Array<{ id: string; name: string; fileName: string; folder: string; tags: string[]; exists: boolean; size: number; url: string }>;
    onChange(cb: (files: Array<{ id: string; name: string; fileName: string; folder: string; tags: string[]; exists: boolean; size: number; url: string }>) => void): () => void;
    pick(opts?: { title?: string; filter?: string }): Promise<{ name: string; fileName: string; size: number; url: string } | null>;
  };

  readonly extension: {
    postMessage(data: unknown): void;
    onMessage(cb: (data: unknown) => void): () => void;
  };
}

declare global {
  interface Window {
    readonly velix: VelixSdk;
  }
  const velix: VelixSdk;
}
)TS");
}

bool TileExtensionStore::ensureTypeDefinitionsInDir(const QString &dirPath, QString *error)
{
    if (dirPath.trimmed().isEmpty()) {
        if (error)
            *error = QObject::tr("目标目录路径为空");
        return false;
    }
    const QDir dir(dirPath);
    const QString dtsPath = dir.filePath(QStringLiteral("velix.d.ts"));
    const QByteArray desired = sdkTypeDefinitions().toUtf8();

    QFile existing(dtsPath);
    if (existing.exists() && existing.open(QIODevice::ReadOnly)) {
        if (existing.readAll() == desired)
            return true;
    }
    return writeAtomicFile(dtsPath, desired, error);
}

