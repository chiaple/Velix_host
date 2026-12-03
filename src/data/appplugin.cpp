#include "data/appplugin.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QStringDecoder>
#include <QTimer>
#include <QUrl>

#include <algorithm>

namespace {

constexpr int kAppPackageFormatVersion = 1;
constexpr qint64 kMaxRemotePackageBytes = 32LL * 1024 * 1024;
const QLatin1String kRegistryUrlKey("plugins/marketplaceRegistryUrl");

bool writeAtomicBytes(const QString &path, const QByteArray &data, QString *error)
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

bool isUtf8Text(const QByteArray &bytes)
{
    if (bytes.contains('\0'))
        return false;
    QStringDecoder decoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
    const QString decoded = decoder(bytes);
    return !decoder.hasError();
}

QStringList sanitizeAppPermissions(const QStringList &raw)
{
    const QStringList allowed = AppPlugin::allPermissions();
    QStringList out;
    for (const QString &p : raw) {
        const QString trimmed = p.trimmed();
        if (allowed.contains(trimmed) && !out.contains(trimmed))
            out.append(trimmed);
    }
    return out;
}

bool httpGetSync(const QUrl &url, QByteArray *outBytes, QString *error, int timeoutMs)
{
    const QString scheme = url.scheme().toLower();
    if (!url.isValid() || (scheme != QLatin1String("http") && scheme != QLatin1String("https"))) {
        if (error)
            *error = QObject::tr("仅支持 http/https 地址：%1").arg(url.toString());
        return false;
    }

    QNetworkAccessManager nam;
    QNetworkRequest req(url);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader("User-Agent", "VelixHost/1.0");
    QNetworkReply *reply = nam.get(req);
    if (!reply) {
        if (error)
            *error = QObject::tr("无法创建网络请求");
        return false;
    }

    bool timedOut = false;
    bool tooLarge = false;
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, [&] {
        timedOut = true;
        reply->abort();
    });
    QObject::connect(reply, &QNetworkReply::downloadProgress, &loop, [&](qint64 rec, qint64 tot) {
        if (rec > kMaxRemotePackageBytes || tot > kMaxRemotePackageBytes) {
            tooLarge = true;
            reply->abort();
        }
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(qBound(1000, timeoutMs, 60000));
    loop.exec();

    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString errStr = reply->errorString();
    const QByteArray raw = (timedOut || tooLarge) ? QByteArray() : reply->readAll();
    reply->deleteLater();

    if (timedOut) {
        if (error)
            *error = QObject::tr("请求超时（%1 ms）：%2").arg(timeoutMs).arg(url.toString());
        return false;
    }
    if (tooLarge || raw.size() > kMaxRemotePackageBytes) {
        if (error)
            *error = QObject::tr("远程插件体积超过 32 MB 限制");
        return false;
    }
    if (netErr != QNetworkReply::NoError || status >= 400 || (status > 0 && status < 200)) {
        if (error) {
            *error = status > 0
                         ? QObject::tr("HTTP %1：%2").arg(status).arg(errStr)
                         : QObject::tr("网络请求失败：%1").arg(errStr);
        }
        return false;
    }

    if (outBytes)
        *outBytes = raw;
    return true;
}

} // namespace

QString AppPlugin::tabTitle() const
{
    const QString base = shortTitle.trimmed().isEmpty() ? name.trimmed() : shortTitle.trimmed();
    if (iconGlyph.trimmed().isEmpty())
        return base;
    return QStringLiteral("%1 %2").arg(iconGlyph.trimmed(), base);
}

bool AppPlugin::isValidId(const QString &id)
{
    static const QRegularExpression re(QStringLiteral("^[a-z0-9][a-z0-9_-]{1,47}$"));
    return re.match(id).hasMatch();
}

bool AppPlugin::isValidRelativePath(const QString &relPath)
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

QStringList AppPlugin::allPermissions()
{
    return {
        QStringLiteral("network"),
        QStringLiteral("session:persist"),
        QStringLiteral("storage"),
        QStringLiteral("theme:read"),
        QStringLiteral("channels:read"),
        QStringLiteral("device:send"),
    };
}

QString AppPlugin::permissionLabel(const QString &perm)
{
    if (perm == QLatin1String("network"))
        return QObject::tr("联网访问（在独立沙盒中加载在线网页 / 接口）");
    if (perm == QLatin1String("session:persist"))
        return QObject::tr("独立持久化登录态与 Cookie（仅限当前插件沙盒）");
    if (perm == QLatin1String("storage"))
        return QObject::tr("读写该插件专属本地存储（state.json）");
    if (perm == QLatin1String("theme:read"))
        return QObject::tr("读取软件夜间 / 白天外观主题配色");
    if (perm == QLatin1String("channels:read"))
        return QObject::tr("读取上位机实时通道数据（高权限）");
    if (perm == QLatin1String("device:send"))
        return QObject::tr("向下位机发送指令（高权限）");
    return perm;
}

bool AppPlugin::isDangerousPermission(const QString &perm)
{
    return perm == QLatin1String("device:send")
           || perm == QLatin1String("channels:read")
           || perm == QLatin1String("network");
}

bool AppPlugin::isHostAllowed(const QString &host, const QStringList &allowedDomains)
{
    if (allowedDomains.isEmpty())
        return true;
    const QString lowerHost = host.trimmed().toLower();
    if (lowerHost.isEmpty())
        return false;
    for (const QString &rawPat : allowedDomains) {
        const QString pat = rawPat.trimmed().toLower();
        if (pat.isEmpty())
            continue;
        if (pat == QLatin1String("*"))
            return true;
        if (pat.startsWith(QStringLiteral("*."))) {
            const QString suffix = pat.mid(1);  // ".example.com"
            const QString bare = pat.mid(2);    // "example.com"
            if (lowerHost == bare || lowerHost.endsWith(suffix))
                return true;
        } else if (lowerHost == pat) {
            return true;
        }
    }
    return false;
}

QJsonObject AppPlugin::toManifestJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("id"), id);
    obj.insert(QStringLiteral("name"), name);
    if (!shortTitle.isEmpty())
        obj.insert(QStringLiteral("shortTitle"), shortTitle);
    obj.insert(QStringLiteral("version"), version.isEmpty() ? QStringLiteral("1.0.0") : version);
    if (!author.isEmpty())
        obj.insert(QStringLiteral("author"), author);
    obj.insert(QStringLiteral("category"), category.isEmpty() ? QStringLiteral("实用工具") : category);
    if (!description.isEmpty())
        obj.insert(QStringLiteral("description"), description);
    if (!iconGlyph.isEmpty())
        obj.insert(QStringLiteral("iconGlyph"), iconGlyph);
    obj.insert(QStringLiteral("kind"), isWebApp() ? QStringLiteral("web_app") : QStringLiteral("local_app"));
    if (!url.isEmpty())
        obj.insert(QStringLiteral("url"), url);
    if (!isWebApp())
        obj.insert(QStringLiteral("entry"), entry.isEmpty() ? QStringLiteral("index.html") : entry);
    obj.insert(QStringLiteral("userAgent"), userAgent.isEmpty() ? QStringLiteral("mobile") : userAgent);
    if (!homepage.isEmpty())
        obj.insert(QStringLiteral("homepage"), homepage);
    obj.insert(QStringLiteral("showNavBar"), showNavBar);
    obj.insert(QStringLiteral("persistentSession"), persistentSession);
    obj.insert(QStringLiteral("enabled"), enabled);
    if (!allowedDomains.isEmpty())
        obj.insert(QStringLiteral("allowedDomains"), QJsonArray::fromStringList(allowedDomains));
    obj.insert(QStringLiteral("permissions"), QJsonArray::fromStringList(sanitizeAppPermissions(permissions)));
    if (!downloadUrl.isEmpty())
        obj.insert(QStringLiteral("downloadUrl"), downloadUrl);
    if (!sha256.isEmpty())
        obj.insert(QStringLiteral("sha256"), sha256);
    return obj;
}

std::optional<AppPlugin> AppPlugin::fromManifestJson(const QJsonObject &obj, QString *error)
{
    AppPlugin plugin;
    plugin.id = obj.value(QStringLiteral("id")).toString().trimmed();
    if (!isValidId(plugin.id)) {
        if (error)
            *error = QObject::tr("插件 ID 无效：需为 2~48 位小写字母、数字、连字符(-)或下划线(_)。");
        return std::nullopt;
    }
    plugin.name = obj.value(QStringLiteral("name")).toString().trimmed();
    if (plugin.name.isEmpty()) {
        if (error)
            *error = QObject::tr("插件名称不能为空。");
        return std::nullopt;
    }
    plugin.shortTitle = obj.value(QStringLiteral("shortTitle")).toString().trimmed();
    plugin.version = obj.value(QStringLiteral("version")).toString(QStringLiteral("1.0.0")).trimmed();
    if (plugin.version.isEmpty())
        plugin.version = QStringLiteral("1.0.0");
    plugin.author = obj.value(QStringLiteral("author")).toString().trimmed();
    plugin.category = obj.value(QStringLiteral("category")).toString(QStringLiteral("实用工具")).trimmed();
    if (plugin.category.isEmpty())
        plugin.category = QStringLiteral("实用工具");
    plugin.description = obj.value(QStringLiteral("description")).toString().trimmed();
    plugin.iconGlyph = obj.value(QStringLiteral("iconGlyph")).toString(QStringLiteral("🧩")).trimmed();

    plugin.kind = obj.value(QStringLiteral("kind")).toString(QStringLiteral("web_app")).trimmed();
    if (plugin.kind != QLatin1String("web_app") && plugin.kind != QLatin1String("local_app")) {
        if (error)
            *error = QObject::tr("未知插件类型：%1").arg(plugin.kind);
        return std::nullopt;
    }

    plugin.url = obj.value(QStringLiteral("url")).toString().trimmed();
    if (plugin.kind == QLatin1String("web_app")) {
        const QUrl u(plugin.url);
        const QString sch = u.scheme().toLower();
        if (!u.isValid() || (sch != QLatin1String("http") && sch != QLatin1String("https"))) {
            if (error)
                *error = QObject::tr("网页插件需要有效的 http/https 地址：%1").arg(plugin.url);
            return std::nullopt;
        }
    }

    plugin.entry = obj.value(QStringLiteral("entry")).toString(QStringLiteral("index.html")).trimmed();
    if (!isValidRelativePath(plugin.entry)) {
        if (error)
            *error = QObject::tr("插件入口路径无效：%1").arg(plugin.entry);
        return std::nullopt;
    }
    plugin.html = obj.value(QStringLiteral("html")).toString();
    plugin.userAgent = obj.value(QStringLiteral("userAgent")).toString(QStringLiteral("mobile")).trimmed();
    plugin.homepage = obj.value(QStringLiteral("homepage")).toString().trimmed();
    plugin.showNavBar = obj.value(QStringLiteral("showNavBar")).toBool(plugin.isWebApp());
    plugin.persistentSession = obj.value(QStringLiteral("persistentSession")).toBool(true);
    plugin.enabled = obj.value(QStringLiteral("enabled")).toBool(true);

    for (const QJsonValue &v : obj.value(QStringLiteral("allowedDomains")).toArray()) {
        const QString d = v.toString().trimmed();
        if (!d.isEmpty())
            plugin.allowedDomains.append(d);
    }
    if (obj.contains(QStringLiteral("permissions"))) {
        QStringList perms;
        for (const QJsonValue &v : obj.value(QStringLiteral("permissions")).toArray())
            perms.append(v.toString());
        plugin.permissions = sanitizeAppPermissions(perms);
    }

    plugin.downloadUrl = obj.value(QStringLiteral("downloadUrl")).toString().trimmed();
    plugin.sha256 = obj.value(QStringLiteral("sha256")).toString().trimmed().toLower();
    return plugin;
}

AppPluginStore::AppPluginStore(const QString &rootDir, QObject *parent)
    : QObject(parent)
    , m_rootDir(rootDir.isEmpty()
                    ? QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/app-plugins")
                    : QDir(rootDir).absolutePath())
{
}

QString AppPluginStore::pluginDir(const QString &id) const
{
    return QDir(m_rootDir).filePath(id);
}

std::optional<AppPlugin> AppPluginStore::loadFromDir(const QString &dirPath, QString *error)
{
    const QDir dir(dirPath);
    QFile mf(dir.filePath(QStringLiteral("manifest.json")));
    if (!mf.open(QIODevice::ReadOnly)) {
        if (error)
            *error = tr("缺少 manifest.json");
        return std::nullopt;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(mf.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error)
            *error = pe.errorString();
        return std::nullopt;
    }
    auto plugin = AppPlugin::fromManifestJson(doc.object(), error);
    if (!plugin)
        return std::nullopt;
    if (!plugin->isWebApp()) {
        QFile entryFile(dir.filePath(plugin->entry));
        if (!entryFile.open(QIODevice::ReadOnly)) {
            if (error)
                *error = tr("缺少入口文件 %1").arg(plugin->entry);
            return std::nullopt;
        }
        plugin->html = QString::fromUtf8(entryFile.readAll());
    }
    plugin->dirPath = dir.absolutePath();
    return plugin;
}

std::optional<AppPlugin> AppPluginStore::findInstalled(const QString &id) const
{
    for (const AppPlugin &p : m_installed) {
        if (p.id == id)
            return p;
    }
    return std::nullopt;
}

bool AppPluginStore::isInstalled(const QString &id) const
{
    return findInstalled(id).has_value();
}

void AppPluginStore::reload()
{
    m_installed.clear();
    const QDir root(m_rootDir);
    if (root.exists()) {
        const QStringList dirs = root.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
        for (const QString &dirName : dirs) {
            auto plugin = loadFromDir(root.filePath(dirName));
            if (plugin && plugin->id == dirName)
                m_installed.append(*plugin);
        }
    }
    std::sort(m_installed.begin(), m_installed.end(), [](const AppPlugin &a, const AppPlugin &b) {
        return a.name.localeAwareCompare(b.name) < 0;
    });
    emit changed();
}

bool AppPluginStore::installOrUpdate(const AppPlugin &plugin,
                                     const QMap<QString, QByteArray> &extraFiles,
                                     QString *error)
{
    AppPlugin clean = plugin;
    clean.id = clean.id.trimmed();
    clean.name = clean.name.trimmed();
    if (clean.entry.trimmed().isEmpty())
        clean.entry = QStringLiteral("index.html");
    clean.permissions = sanitizeAppPermissions(clean.permissions);
    if (clean.version.trimmed().isEmpty())
        clean.version = QStringLiteral("1.0.0");
    if (clean.category.trimmed().isEmpty())
        clean.category = QStringLiteral("实用工具");

    if (!AppPlugin::isValidId(clean.id)) {
        if (error)
            *error = tr("插件 ID 无效：%1").arg(clean.id);
        return false;
    }
    if (clean.name.isEmpty()) {
        if (error)
            *error = tr("插件名称不能为空。");
        return false;
    }
    if (clean.isWebApp()) {
        const QUrl u(clean.url);
        const QString sch = u.scheme().toLower();
        if (!u.isValid() || (sch != QLatin1String("http") && sch != QLatin1String("https"))) {
            if (error)
                *error = tr("网页插件需要有效的 http/https 地址");
            return false;
        }
    } else if (!AppPlugin::isValidRelativePath(clean.entry)) {
        if (error)
            *error = tr("入口文件路径无效：%1").arg(clean.entry);
        return false;
    }
    for (auto it = extraFiles.constBegin(); it != extraFiles.constEnd(); ++it) {
        if (!AppPlugin::isValidRelativePath(it.key())
            || it.key() == QLatin1String("manifest.json")
            || it.key() == QLatin1String("state.json")) {
            if (error)
                *error = tr("附属文件路径非法：%1").arg(it.key());
            return false;
        }
    }

    const QString dirPath = pluginDir(clean.id);
    if (!QDir().mkpath(dirPath)) {
        if (error)
            *error = tr("无法创建插件目录：%1").arg(dirPath);
        return false;
    }
    const QDir dir(dirPath);
    if (!writeAtomicBytes(dir.filePath(QStringLiteral("manifest.json")),
                          QJsonDocument(clean.toManifestJson()).toJson(QJsonDocument::Indented),
                          error)) {
        return false;
    }
    if (!clean.isWebApp()) {
        if (!writeAtomicBytes(dir.filePath(clean.entry), clean.html.toUtf8(), error))
            return false;
    }
    for (auto it = extraFiles.constBegin(); it != extraFiles.constEnd(); ++it) {
        if (!clean.isWebApp() && it.key() == clean.entry)
            continue;
        if (!writeAtomicBytes(dir.filePath(it.key()), it.value(), error))
            return false;
    }

    clean.dirPath = dir.absolutePath();
    bool replaced = false;
    for (AppPlugin &item : m_installed) {
        if (item.id == clean.id) {
            item = clean;
            replaced = true;
            break;
        }
    }
    if (!replaced)
        m_installed.append(clean);
    std::sort(m_installed.begin(), m_installed.end(), [](const AppPlugin &a, const AppPlugin &b) {
        return a.name.localeAwareCompare(b.name) < 0;
    });

    emit pluginChanged(clean.id);
    emit changed();
    return true;
}

bool AppPluginStore::setEnabled(const QString &id, bool enabled, QString *error)
{
    auto found = findInstalled(id);
    if (!found) {
        if (error)
            *error = tr("未找到插件：%1").arg(id);
        return false;
    }
    if (found->enabled == enabled)
        return true;
    found->enabled = enabled;
    return installOrUpdate(*found, {}, error);
}

bool AppPluginStore::uninstall(const QString &id, QString *error)
{
    if (!AppPlugin::isValidId(id)) {
        if (error)
            *error = tr("插件 ID 无效：%1").arg(id);
        return false;
    }
    const QString dirPath = pluginDir(id);
    QDir dir(dirPath);
    if (dir.exists() && !dir.removeRecursively()) {
        if (error)
            *error = tr("删除插件目录失败：%1").arg(dirPath);
        return false;
    }
    bool removed = false;
    for (int i = 0; i < m_installed.size(); ++i) {
        if (m_installed.at(i).id == id) {
            m_installed.removeAt(i);
            removed = true;
            break;
        }
    }
    if (removed) {
        emit pluginRemoved(id);
        emit changed();
    }
    return true;
}

QJsonObject AppPluginStore::exportPackageToJson(const QString &id, QString *error) const
{
    const auto found = findInstalled(id);
    if (!found) {
        if (error)
            *error = tr("未找到插件：%1").arg(id);
        return {};
    }
    QJsonObject filesObj;
    const QDir dir(found->dirPath.isEmpty() ? pluginDir(id) : found->dirPath);
    if (dir.exists()) {
        QDirIterator it(dir.absolutePath(), QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString abs = it.next();
            const QString rel = dir.relativeFilePath(abs);
            if (rel == QLatin1String("manifest.json")
                || rel == QLatin1String("state.json")
                || !AppPlugin::isValidRelativePath(rel)) {
                continue;
            }
            QFile f(abs);
            if (!f.open(QIODevice::ReadOnly))
                continue;
            const QByteArray raw = f.readAll();
            filesObj.insert(rel, QJsonObject{
                {QStringLiteral("encoding"), isUtf8Text(raw) ? QStringLiteral("utf8") : QStringLiteral("base64")},
                {QStringLiteral("data"), isUtf8Text(raw) ? QString::fromUtf8(raw) : QString::fromLatin1(raw.toBase64())},
            });
        }
    }
    if (!found->isWebApp() && !filesObj.contains(found->entry)) {
        filesObj.insert(found->entry, QJsonObject{
            {QStringLiteral("encoding"), QStringLiteral("utf8")},
            {QStringLiteral("data"), found->html},
        });
    }

    return QJsonObject{
        {QStringLiteral("velixAppPlugin"), kAppPackageFormatVersion},
        {QStringLiteral("exportedAt"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
        {QStringLiteral("manifest"), found->toManifestJson()},
        {QStringLiteral("files"), filesObj},
    };
}

bool AppPluginStore::exportPackage(const QString &id, const QString &filePath, QString *error) const
{
    const QJsonObject pkg = exportPackageToJson(id, error);
    if (pkg.isEmpty())
        return false;
    return writeAtomicBytes(filePath, QJsonDocument(pkg).toJson(QJsonDocument::Indented), error);
}

bool AppPluginStore::parsePackageJson(const QJsonObject &pkg,
                                      AppPlugin *out,
                                      QMap<QString, QByteArray> *extraFiles,
                                      QString *error)
{
    if (pkg.value(QStringLiteral("velixAppPlugin")).toInt() != kAppPackageFormatVersion) {
        if (error)
            *error = tr("不支持的 .vxext 插件包格式或版本");
        return false;
    }
    auto plugin = AppPlugin::fromManifestJson(pkg.value(QStringLiteral("manifest")).toObject(), error);
    if (!plugin)
        return false;

    const QJsonObject filesObj = pkg.value(QStringLiteral("files")).toObject();
    if (!plugin->isWebApp() && !filesObj.contains(plugin->entry) && plugin->html.isEmpty()) {
        if (error)
            *error = tr("本地扩展缺少入口文件：%1").arg(plugin->entry);
        return false;
    }

    QMap<QString, QByteArray> decodedExtra;
    for (auto it = filesObj.constBegin(); it != filesObj.constEnd(); ++it) {
        const QString rel = it.key();
        if (!AppPlugin::isValidRelativePath(rel)
            || rel == QLatin1String("manifest.json")
            || rel == QLatin1String("state.json")) {
            if (error)
                *error = tr("插件包包含非法路径：%1").arg(rel);
            return false;
        }
        const QJsonObject fObj = it.value().toObject();
        const QString enc = fObj.value(QStringLiteral("encoding")).toString(QStringLiteral("utf8"));
        const QString dataStr = fObj.value(QStringLiteral("data")).toString();
        const QByteArray bytes = (enc == QLatin1String("base64"))
                                     ? QByteArray::fromBase64(dataStr.toLatin1())
                                     : dataStr.toUtf8();
        if (!plugin->isWebApp() && rel == plugin->entry)
            plugin->html = QString::fromUtf8(bytes);
        else
            decodedExtra.insert(rel, bytes);
    }

    if (out)
        *out = *plugin;
    if (extraFiles)
        *extraFiles = decodedExtra;
    return true;
}

bool AppPluginStore::parsePackage(const QString &filePath,
                                  AppPlugin *out,
                                  QMap<QString, QByteArray> *extraFiles,
                                  QString *error)
{
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error)
            *error = tr("无法打开插件包：%1").arg(f.errorString());
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error)
            *error = tr("插件包不是有效的 JSON 格式：%1").arg(pe.errorString());
        return false;
    }
    return parsePackageJson(doc.object(), out, extraFiles, error);
}

bool AppPluginStore::importPackage(const QString &filePath, QString *installedId, QString *error)
{
    AppPlugin plugin;
    QMap<QString, QByteArray> extra;
    if (!parsePackage(filePath, &plugin, &extra, error))
        return false;
    if (!installOrUpdate(plugin, extra, error))
        return false;
    if (installedId)
        *installedId = plugin.id;
    return true;
}

QString AppPluginStore::registryUrl() const
{
    return QSettings().value(kRegistryUrlKey).toString().trimmed();
}

void AppPluginStore::setRegistryUrl(const QString &url)
{
    QSettings().setValue(kRegistryUrlKey, url.trimmed());
}

bool AppPluginStore::fetchRemoteCatalog(const QString &url, QList<AppPlugin> *out, QString *error, int timeoutMs)
{
    QByteArray raw;
    if (!httpGetSync(QUrl(url.trimmed()), &raw, error, timeoutMs))
        return false;

    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &pe);
    if (pe.error != QJsonParseError::NoError) {
        if (error)
            *error = tr("在线插件索引解析失败：%1").arg(pe.errorString());
        return false;
    }

    QJsonArray arr;
    if (doc.isArray())
        arr = doc.array();
    else if (doc.isObject())
        arr = doc.object().value(QStringLiteral("plugins")).toArray();
    else {
        if (error)
            *error = tr("在线插件索引格式不正确");
        return false;
    }

    QList<AppPlugin> parsed;
    for (const QJsonValue &v : arr) {
        if (!v.isObject())
            continue;
        auto item = AppPlugin::fromManifestJson(v.toObject());
        if (item) {
            item->builtInCatalog = false;
            parsed.append(*item);
        }
    }
    if (out)
        *out = parsed;
    return true;
}

bool AppPluginStore::installFromRemote(const AppPlugin &entry, QString *error, int timeoutMs)
{
    if (entry.downloadUrl.isEmpty())
        return installOrUpdate(entry, {}, error);

    QByteArray raw;
    if (!httpGetSync(QUrl(entry.downloadUrl), &raw, error, timeoutMs))
        return false;

    if (!entry.sha256.isEmpty()) {
        const QString actual = QString::fromLatin1(
            QCryptographicHash::hash(raw, QCryptographicHash::Sha256).toHex()).toLower();
        if (actual != entry.sha256.trimmed().toLower()) {
            if (error)
                *error = tr("插件校验失败（SHA-256 不匹配）：期望 %1，实际 %2").arg(entry.sha256, actual);
            return false;
        }
    }

    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error)
            *error = tr("下载的插件包损坏：%1").arg(pe.errorString());
        return false;
    }

    AppPlugin pkgPlugin;
    QMap<QString, QByteArray> extra;
    if (!parsePackageJson(doc.object(), &pkgPlugin, &extra, error))
        return false;
    return installOrUpdate(pkgPlugin, extra, error);
}

QJsonObject AppPluginStore::loadPluginState(const QString &id) const
{
    if (!AppPlugin::isValidId(id))
        return {};
    QFile f(QDir(pluginDir(id)).filePath(QStringLiteral("state.json")));
    if (!f.open(QIODevice::ReadOnly))
        return {};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    return doc.isObject() ? doc.object() : QJsonObject();
}

bool AppPluginStore::savePluginState(const QString &id, const QJsonObject &state, QString *error) const
{
    if (!AppPlugin::isValidId(id)) {
        if (error)
            *error = tr("插件 ID 无效：%1").arg(id);
        return false;
    }
    return writeAtomicBytes(QDir(pluginDir(id)).filePath(QStringLiteral("state.json")),
                            QJsonDocument(state).toJson(QJsonDocument::Compact),
                            error);
}

QList<AppPlugin> AppPluginStore::builtInCatalog()
{
    QList<AppPlugin> list;

    auto makeWeb = [](const QString &id, const QString &name, const QString &shortTitle,
                      const QString &glyph, const QString &cat, const QString &desc,
                      const QString &url, const QString &ua) {
        AppPlugin p;
        p.id = id;
        p.name = name;
        p.shortTitle = shortTitle;
        p.iconGlyph = glyph;
        p.category = cat;
        p.author = QStringLiteral("Velix Community");
        p.description = desc;
        p.kind = QStringLiteral("web_app");
        p.url = url;
        p.userAgent = ua;
        p.showNavBar = true;
        p.persistentSession = true;
        p.permissions = {QStringLiteral("network"), QStringLiteral("session:persist")};
        p.builtInCatalog = true;
        return p;
    };

    list.append(makeWeb(
        QStringLiteral("netease-music"),
        QStringLiteral("网易云音乐"),
        QStringLiteral("音乐"),
        QStringLiteral("♫"),
        QStringLiteral("音乐与娱乐"),
        QStringLiteral("在侧边栏独立沙盒里听歌与登录账号（独立持久 Cookie，零硬件权限隔离，调试不断节奏）。"),
        QStringLiteral("https://music.163.com/"),
        QStringLiteral("mobile")));

    list.append(makeWeb(
        QStringLiteral("qq-web"),
        QStringLiteral("QQ / 网页通讯"),
        QStringLiteral("QQ"),
        QStringLiteral("💬"),
        QStringLiteral("社交与协作"),
        QStringLiteral("在侧边栏独立沙盒打开 QQ 与协同网页，支持独立持久化会话与一键清理 Cookie，与硬件通道完全隔离。"),
        QStringLiteral("https://im.qq.com/"),
        QStringLiteral("desktop")));

    list.append(makeWeb(
        QStringLiteral("mini-browser"),
        QStringLiteral("迷你浏览器"),
        QStringLiteral("浏览"),
        QStringLiteral("🌐"),
        QStringLiteral("效率工具"),
        QStringLiteral("内嵌轻量查芯片手册 / 资料网页工具，自带前进/后退/刷新、网址栏与手机/桌面视图切换。"),
        QStringLiteral("https://www.bing.com/"),
        QStringLiteral("mobile")));

    list.append(makeWeb(
        QStringLiteral("bilibili-mini"),
        QStringLiteral("B 站侧边栏"),
        QStringLiteral("B站"),
        QStringLiteral("📺"),
        QStringLiteral("音乐与娱乐"),
        QStringLiteral("移动端自适应版哔哩哔哩沙盒，适合挂教程视频或白噪音陪调试。"),
        QStringLiteral("https://m.bilibili.com/"),
        QStringLiteral("mobile")));

    {
        AppPlugin p;
        p.id = QStringLiteral("pomodoro-focus");
        p.name = QStringLiteral("番茄专注时钟");
        p.shortTitle = QStringLiteral("专注");
        p.iconGlyph = QStringLiteral("⏱");
        p.category = QStringLiteral("效率工具");
        p.author = QStringLiteral("Velix Builtin");
        p.description = QStringLiteral("离线极简调试番茄钟（25m 调试 / 5m 休息），自动跟随主题与持久化今日专注次数。");
        p.kind = QStringLiteral("local_app");
        p.showNavBar = false;
        p.persistentSession = false;
        p.permissions = {QStringLiteral("theme:read"), QStringLiteral("storage")};
        p.builtInCatalog = true;
        p.html = QStringLiteral(R"HTML(<!doctype html>
<html>
<head>
<meta charset="utf-8">
<style>
  * { box-sizing: border-box; margin: 0; padding: 0; }
  body {
    font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", sans-serif;
    color: var(--velix-text);
    background: transparent;
    padding: 16px;
    display: flex;
    flex-direction: column;
    align-items: center;
    gap: 14px;
    user-select: none;
  }
  .mode-row { display: flex; gap: 6px; width: 100%; }
  .tab {
    flex: 1; padding: 6px 8px; border-radius: 6px; border: 1px solid var(--velix-border);
    background: var(--velix-surface); color: var(--velix-muted); cursor: pointer; font-size: 12px;
  }
  .tab.active { border-color: var(--velix-accent); color: var(--velix-accent); font-weight: 600; }
  .ring {
    width: 180px; height: 180px; position: relative; display: flex; align-items: center; justify-content: center;
  }
  svg { width: 100%; height: 100%; transform: rotate(-90deg); }
  .time-wrap { position: absolute; text-align: center; }
  .time { font-size: 34px; font-weight: 700; font-variant-numeric: tabular-nums; }
  .sub { font-size: 11px; color: var(--velix-muted); margin-top: 2px; }
  .actions { display: flex; gap: 8px; width: 100%; }
  .btn {
    flex: 1; padding: 8px; border-radius: 7px; border: 1px solid var(--velix-border);
    background: var(--velix-surface); color: var(--velix-text); cursor: pointer; font-size: 13px;
  }
  .btn.primary { background: var(--velix-accent); border-color: var(--velix-accent); color: #fff; font-weight: 600; }
  .stat {
    width: 100%; padding: 10px 12px; border-radius: 8px; border: 1px solid var(--velix-border);
    background: var(--velix-surface); display: flex; justify-content: space-between; font-size: 12px;
  }
</style>
</head>
<body>
  <div class="mode-row">
    <button class="tab active" id="mFocus">专注 25m</button>
    <button class="tab" id="mBreak">休息 5m</button>
  </div>
  <div class="ring">
    <svg viewBox="0 0 120 120">
      <circle cx="60" cy="60" r="52" fill="none" stroke="var(--velix-border)" stroke-width="7"/>
      <circle id="prog" cx="60" cy="60" r="52" fill="none" stroke="var(--velix-accent)" stroke-width="7"
              stroke-linecap="round" stroke-dasharray="326.7" stroke-dashoffset="0"/>
    </svg>
    <div class="time-wrap">
      <div class="time" id="clock">25:00</div>
      <div class="sub" id="state">准备开始</div>
    </div>
  </div>
  <div class="actions">
    <button class="btn primary" id="toggleBtn">开始</button>
    <button class="btn" id="resetBtn">重置</button>
  </div>
  <div class="stat">
    <span>累计完成番茄</span>
    <strong id="doneCount">0 次</strong>
  </div>
<script>
  const CIRC = 326.7;
  let totalSec = 25 * 60, leftSec = 25 * 60, running = false, timer = null, isFocus = true;
  let done = Number(velix.storage.get('done', 0)) || 0;
  const clockEl = document.getElementById('clock'), progEl = document.getElementById('prog'),
        stateEl = document.getElementById('state'), toggleEl = document.getElementById('toggleBtn'),
        doneEl = document.getElementById('doneCount');

  function render() {
    const m = String(Math.floor(leftSec / 60)).padStart(2, '0');
    const s = String(leftSec % 60).padStart(2, '0');
    clockEl.textContent = m + ':' + s;
    progEl.style.strokeDashoffset = String(CIRC * (1 - leftSec / totalSec));
    toggleEl.textContent = running ? '暂停' : '开始';
    doneEl.textContent = done + ' 次';
  }
  function switchMode(focus) {
    running = false; clearInterval(timer); isFocus = focus;
    totalSec = leftSec = (focus ? 25 : 5) * 60;
    document.getElementById('mFocus').classList.toggle('active', focus);
    document.getElementById('mBreak').classList.toggle('active', !focus);
    stateEl.textContent = focus ? '准备专注调试' : '小憩片刻';
    render();
  }
  document.getElementById('mFocus').onclick = () => switchMode(true);
  document.getElementById('mBreak').onclick = () => switchMode(false);
  document.getElementById('resetBtn').onclick = () => switchMode(isFocus);
  toggleEl.onclick = () => {
    running = !running;
    if (running) {
      stateEl.textContent = isFocus ? '专注进行中…' : '休息倒计时…';
      timer = setInterval(() => {
        if (leftSec > 0) { leftSec--; render(); return; }
        clearInterval(timer); running = false;
        if (isFocus) { done++; velix.storage.set('done', done); }
        stateEl.textContent = isFocus ? '完成一轮！休息一下吧' : '休息结束！';
        render();
      }, 1000);
    } else {
      clearInterval(timer); stateEl.textContent = '已暂停';
    }
    render();
  };
  render();
</script>
</body>
</html>
)HTML");
        list.append(p);
    }

    {
        AppPlugin p;
        p.id = QStringLiteral("dev-scratchpad");
        p.name = QStringLiteral("极客速记 & 进制换算");
        p.shortTitle = QStringLiteral("速记");
        p.iconGlyph = QStringLiteral("📝");
        p.category = QStringLiteral("调试辅助");
        p.author = QStringLiteral("Velix Builtin");
        p.description = QStringLiteral("嵌入式常用 DEC/HEX/BIN/IEEE754 Float32 即时换算器 + 自动保存便签本。");
        p.kind = QStringLiteral("local_app");
        p.showNavBar = false;
        p.persistentSession = false;
        p.permissions = {QStringLiteral("theme:read"), QStringLiteral("storage")};
        p.builtInCatalog = true;
        p.html = QStringLiteral(R"HTML(<!doctype html>
<html>
<head>
<meta charset="utf-8">
<style>
  * { box-sizing: border-box; margin: 0; padding: 0; }
  body {
    font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", sans-serif;
    color: var(--velix-text);
    background: transparent;
    padding: 10px;
    height: 100vh;
    display: flex;
    flex-direction: column;
    gap: 8px;
  }
  .card {
    background: var(--velix-surface);
    border: 1px solid var(--velix-border);
    border-radius: 8px;
    padding: 8px;
    display: flex;
    flex-direction: column;
    gap: 6px;
  }
  .title { font-size: 12px; font-weight: 600; color: var(--velix-muted); }
  input, textarea {
    width: 100%;
    background: var(--velix-bg);
    color: var(--velix-text);
    border: 1px solid var(--velix-border);
    border-radius: 6px;
    padding: 6px 8px;
    font-family: ui-monospace, SFMono-Regular, Menlo, monospace;
    font-size: 12px;
  }
  .kv { font-family: ui-monospace, SFMono-Regular, Menlo, monospace; font-size: 11px; color: var(--velix-muted); line-height: 1.55; }
  textarea { flex: 1; resize: none; line-height: 1.45; }
</style>
</head>
<body>
  <div class="card">
    <div class="title">数值 / HEX 快速换算</div>
    <input id="numIn" placeholder="输入整数、0xFFFF 或 3.14f">
    <div class="kv" id="out">DEC: -- | HEX: -- | BIN: --</div>
  </div>
  <div class="card" style="flex:1">
    <div class="title">调试草稿本（自动保存）</div>
    <textarea id="note" placeholder="随手记录寄存器地址、测试结论、命令片段…"></textarea>
  </div>
<script>
  const numIn = document.getElementById('numIn');
  const out = document.getElementById('out');
  const note = document.getElementById('note');
  note.value = velix.storage.get('note', '');
  numIn.value = velix.storage.get('lastNum', '');

  function calc() {
    const s = numIn.value.trim();
    velix.storage.set('lastNum', s);
    if (!s) { out.textContent = 'DEC: -- | HEX: -- | BIN: --'; return; }
    if (s.endsWith('f') || s.includes('.')) {
      const f = parseFloat(s);
      if (!Number.isFinite(f)) { out.textContent = '无效浮点数'; return; }
      const buf = new ArrayBuffer(4), view = new DataView(buf);
      view.setFloat32(0, f, false);
      const u32 = view.getUint32(0, false);
      const le = view.getUint32(0, true);
      out.innerHTML = `Float32: ${f}<br>BE HEX: 0x${u32.toString(16).toUpperCase().padStart(8,'0')}<br>LE HEX: 0x${le.toString(16).toUpperCase().padStart(8,'0')}`;
      return;
    }
    const val = s.startsWith('0x') || s.startsWith('0X') ? parseInt(s, 16) : (s.startsWith('0b') ? parseInt(s.slice(2), 2) : parseInt(s, 10));
    if (!Number.isFinite(val)) { out.textContent = '无效数字'; return; }
    const u = val >>> 0;
    out.innerHTML = `DEC: ${val} (u32: ${u})<br>HEX: 0x${u.toString(16).toUpperCase()}<br>BIN: 0b${u.toString(2)}`;
  }
  numIn.oninput = calc;
  note.oninput = () => velix.storage.set('note', note.value);
  calc();
</script>
</body>
</html>
)HTML");
        list.append(p);
    }

    {
        AppPlugin p;
        p.id = QStringLiteral("channel-watch-app");
        p.name = QStringLiteral("通道告警监控");
        p.shortTitle = QStringLiteral("监控");
        p.iconGlyph = QStringLiteral("⚡");
        p.category = QStringLiteral("调试辅助");
        p.author = QStringLiteral("Velix Builtin");
        p.description = QStringLiteral("侧边栏实时阈值巡检应用（演示应用插件声明 channels:read 权限读取实时通道）。");
        p.kind = QStringLiteral("local_app");
        p.showNavBar = false;
        p.persistentSession = false;
        p.permissions = {QStringLiteral("channels:read"), QStringLiteral("theme:read"), QStringLiteral("storage")};
        p.builtInCatalog = true;
        p.html = QStringLiteral(R"HTML(<!doctype html>
<html>
<head>
<meta charset="utf-8">
<style>
  * { box-sizing: border-box; margin: 0; padding: 0; }
  body {
    font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", sans-serif;
    color: var(--velix-text);
    background: transparent;
    padding: 10px;
    display: flex;
    flex-direction: column;
    gap: 8px;
  }
  .row { display: flex; gap: 6px; align-items: center; font-size: 12px; }
  input {
    width: 88px; background: var(--velix-surface); color: var(--velix-text);
    border: 1px solid var(--velix-border); border-radius: 5px; padding: 4px 6px;
  }
  .list { display: flex; flex-direction: column; gap: 6px; }
  .item {
    display: flex; justify-content: space-between; align-items: center;
    padding: 6px 8px; border-radius: 6px; border: 1px solid var(--velix-border); background: var(--velix-surface); font-size: 12px;
  }
  .item.alarm { border-color: var(--velix-danger); color: var(--velix-danger); }
</style>
</head>
<body>
  <div class="row">
    <span>越限阈值：</span>
    <input id="limit" type="number" step="0.5">
  </div>
  <div class="list" id="list"></div>
<script>
  const limitEl = document.getElementById('limit');
  limitEl.value = String(velix.storage.get('limit', 100));
  limitEl.onchange = () => velix.storage.set('limit', Number(limitEl.value));
  function render(channels) {
    const lim = Number(limitEl.value);
    const list = document.getElementById('list');
    if (!channels.length) { list.innerHTML = '<div class="item">暂无活动通道</div>'; return; }
    list.innerHTML = channels.map(ch => {
      const over = Number.isFinite(ch.value) && Number.isFinite(lim) && ch.value > lim;
      return `<div class="item ${over ? 'alarm' : ''}"><span>${ch.name}</span><strong>${Number.isFinite(ch.value) ? ch.value.toFixed(2) : '--'} ${ch.unit || ''}</strong></div>`;
    }).join('');
  }
  velix.channels.onFrame(render);
  render(velix.channels.list());
</script>
</body>
</html>
)HTML");
        list.append(p);
    }

    return list;
}
