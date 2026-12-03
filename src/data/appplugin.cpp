#include "data/appplugin.h"
#include "data/extension.h"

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

void AppPluginStore::setProvided(const QList<AppPlugin> &plugins)
{
    m_provided = plugins;
    emit changed();
}

std::optional<AppPlugin> AppPluginStore::find(const QString &id) const
{
    if (auto plugin = findInstalled(id))
        return plugin;
    for (const AppPlugin &p : m_provided) {
        if (p.id == id)
            return p;
    }
    return std::nullopt;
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

QStringList AppPluginStore::retiredBuiltInIds()
{
    return {QStringLiteral("qq-web"), QStringLiteral("netease-music"), QStringLiteral("bilibili-mini"),
            QStringLiteral("pomodoro-focus")};
}

QStringList AppPluginStore::removeRetiredBuiltIns()
{
    const QString doneKey = QStringLiteral("appPlugins/retiredBuiltInsRemoved");
    QSettings settings;
    if (settings.value(doneKey, false).toBool())
        return {};
    QStringList removed;
    for (const QString &id : retiredBuiltInIds()) {
        const auto plugin = findInstalled(id);
        if (plugin && uninstall(id))
            removed.append(plugin->name);
    }
    settings.setValue(doneKey, true);
    return removed;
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

QString AppPluginStore::statePath(const QString &id) const
{
    // 扩展提供的面板：存在隐藏的 .extension-pages 里，不在插件目录里建「acme.panel」这种文件夹
    for (const AppPlugin &p : m_provided) {
        if (p.id == id)
            return QDir(m_rootDir).filePath(QStringLiteral(".extension-pages/%1.json").arg(id));
    }
    if (Extension::isValidExtensionId(id))
        return QDir(m_rootDir).filePath(QStringLiteral(".extension-pages/%1.json").arg(id));
    if (!AppPlugin::isValidId(id))
        return {};
    return QDir(pluginDir(id)).filePath(QStringLiteral("state.json"));
}

QJsonObject AppPluginStore::loadPluginState(const QString &id) const
{
    const QString path = statePath(id);
    if (path.isEmpty())
        return {};
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    return doc.isObject() ? doc.object() : QJsonObject();
}

bool AppPluginStore::savePluginState(const QString &id, const QJsonObject &state, QString *error) const
{
    const QString path = statePath(id);
    if (path.isEmpty()) {
        if (error)
            *error = tr("插件 ID 无效：%1").arg(id);
        return false;
    }
    return writeAtomicBytes(path,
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

    // 内置推荐只放调试相关的：查器件资料、调正则、查语法、算校验、进制换算、看通道
    list.append(makeWeb(
        QStringLiteral("lcsc-datasheet"),
        QStringLiteral("立创商城 · 元器件与数据手册"),
        QStringLiteral("器件"),
        QStringLiteral("🔎"),
        QStringLiteral("资料查询"),
        QStringLiteral("按型号查询元器件参数、封装与数据手册(中文)。在独立沙盒中运行，不能访问通道与设备。"),
        QStringLiteral("https://www.szlcsc.com/"),
        QStringLiteral("desktop")));

    list.append(makeWeb(
        QStringLiteral("regex101"),
        QStringLiteral("正则表达式测试"),
        QStringLiteral("正则"),
        QStringLiteral(".*"),
        QStringLiteral("调试辅助"),
        QStringLiteral("regex101 在线测试正则表达式：编写流程「等待」步骤和取值规则里的正则时，可粘贴设备输出逐项验证。"),
        QStringLiteral("https://regex101.com/"),
        QStringLiteral("desktop")));

    list.append(makeWeb(
        QStringLiteral("cppreference-zh"),
        QStringLiteral("C/C++ 参考手册"),
        QStringLiteral("C++"),
        QStringLiteral("📘"),
        QStringLiteral("资料查询"),
        QStringLiteral("cppreference 中文版：查阅 C/C++ 标准库与语法，编写下位机代码时参考。"),
        QStringLiteral("https://zh.cppreference.com/"),
        QStringLiteral("desktop")));

    list.append(makeWeb(
        QStringLiteral("mini-browser"),
        QStringLiteral("迷你浏览器"),
        QStringLiteral("浏览"),
        QStringLiteral("🌐"),
        QStringLiteral("资料查询"),
        QStringLiteral("在侧边栏查阅芯片手册、应用笔记等资料，带前进 / 后退 / 刷新、网址栏与手机 / 桌面视图切换。"),
        QStringLiteral("https://www.bing.com/"),
        QStringLiteral("mobile")));

    {
        AppPlugin p;
        p.id = QStringLiteral("checksum-calc");
        p.name = QStringLiteral("CRC / 校验计算");
        p.shortTitle = QStringLiteral("校验");
        p.iconGlyph = QStringLiteral("✓");
        p.category = QStringLiteral("调试辅助");
        p.author = QStringLiteral("Velix Builtin");
        p.description = QStringLiteral("输入十六进制字节，同时计算累加和、异或、CRC8、CRC16/MODBUS、CRC16/CCITT、CRC32；"
                                       "算法与自定义协议的校验一致，离线可用。");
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
    display: flex;
    flex-direction: column;
    gap: 8px;
  }
  .label { font-size: 12px; color: var(--velix-muted); }
  textarea {
    width: 100%; min-height: 72px; resize: vertical; padding: 8px; border-radius: 7px;
    border: 1px solid var(--velix-border); background: var(--velix-surface); color: var(--velix-text);
    font-family: ui-monospace, Menlo, Consolas, monospace; font-size: 13px; outline: none;
  }
  textarea:focus { border-color: var(--velix-accent); }
  .hint { font-size: 11px; color: var(--velix-muted); }
  .error { font-size: 12px; color: var(--velix-danger); min-height: 16px; }
  table { width: 100%; border-collapse: collapse; font-size: 12px; }
  td { padding: 6px 4px; border-bottom: 1px solid var(--velix-border); vertical-align: top; }
  td.name { color: var(--velix-muted); white-space: nowrap; width: 1%; padding-right: 10px; }
  td.value { font-family: ui-monospace, Menlo, Consolas, monospace; cursor: pointer; }
  td.value:hover { color: var(--velix-accent); }
  .order { color: var(--velix-muted); font-size: 11px; }
</style>
</head>
<body>
  <div class="label">数据(十六进制)</div>
  <textarea id="input" placeholder="例如 01 03 00 00 00 0A，也可写 0x01,0x03 或连写 0103"></textarea>
  <div class="hint">单击结果可复制；字节数：<span id="count">0</span></div>
  <div class="error" id="error"></div>
  <table id="results"></table>
<script>
  // 与软件自定义协议的校验算法一致(src/comm/checksum.cpp)
  function parseHex(text) {
    const cleaned = text.replace(/0x/gi, ' ').replace(/[\s,;:_-]+/g, ' ').trim();
    if (!cleaned) return [];
    const bytes = [];
    for (const token of cleaned.split(' ')) {
      if (!/^[0-9a-fA-F]+$/.test(token)) throw new Error('无法识别「' + token + '」：请输入十六进制字节');
      const digits = token.length % 2 ? '0' + token : token;
      for (let i = 0; i < digits.length; i += 2) bytes.push(parseInt(digits.substr(i, 2), 16));
    }
    return bytes;
  }
  function sum8(b) { let s = 0; for (const x of b) s = (s + x) & 0xFF; return s; }
  function xor8(b) { let s = 0; for (const x of b) s ^= x; return s; }
  function crc8(b) {
    let crc = 0;
    for (const x of b) { crc ^= x; for (let i = 0; i < 8; i++) crc = (crc & 0x80) ? ((crc << 1) ^ 0x07) & 0xFF : (crc << 1) & 0xFF; }
    return crc;
  }
  function crc16Modbus(b) {
    let crc = 0xFFFF;
    for (const x of b) { crc ^= x; for (let i = 0; i < 8; i++) crc = (crc & 1) ? (crc >>> 1) ^ 0xA001 : crc >>> 1; }
    return crc & 0xFFFF;
  }
  function crc16Ccitt(b) {
    let crc = 0xFFFF;
    for (const x of b) { crc ^= x << 8; for (let i = 0; i < 8; i++) crc = (crc & 0x8000) ? ((crc << 1) ^ 0x1021) & 0xFFFF : (crc << 1) & 0xFFFF; }
    return crc;
  }
  function crc32(b) {
    let crc = 0xFFFFFFFF;
    for (const x of b) { crc ^= x; for (let i = 0; i < 8; i++) crc = (crc & 1) ? (crc >>> 1) ^ 0xEDB88320 : crc >>> 1; }
    return (~crc) >>> 0;
  }
  function hex(v, n) { return v.toString(16).toUpperCase().padStart(n * 2, '0'); }
  function bytesOf(v, n, littleEndian) {
    const out = [];
    for (let i = 0; i < n; i++) out.push(hex((v >>> (8 * i)) & 0xFF, 1));
    if (!littleEndian) out.reverse();
    return out.join(' ');
  }
  const input = document.getElementById('input'), table = document.getElementById('results'),
        errorEl = document.getElementById('error'), countEl = document.getElementById('count');
  function row(name, value, extra) {
    const tr = document.createElement('tr');
    const tdName = document.createElement('td'); tdName.className = 'name'; tdName.textContent = name;
    const tdValue = document.createElement('td'); tdValue.className = 'value'; tdValue.textContent = value;
    if (extra) { const span = document.createElement('div'); span.className = 'order'; span.textContent = extra; tdValue.appendChild(span); }
    tdValue.title = '单击复制';
    tdValue.onclick = () => { if (navigator.clipboard) navigator.clipboard.writeText(value); };
    tr.append(tdName, tdValue);
    table.appendChild(tr);
  }
  function update() {
    table.innerHTML = '';
    errorEl.textContent = '';
    velix.storage.set('input', input.value);
    let bytes;
    try { bytes = parseHex(input.value); } catch (e) { errorEl.textContent = e.message; countEl.textContent = '0'; return; }
    countEl.textContent = String(bytes.length);
    if (!bytes.length) return;
    row('累加和 (sum8)', hex(sum8(bytes), 1));
    row('异或 (xor8)', hex(xor8(bytes), 1));
    row('CRC8', hex(crc8(bytes), 1));
    const m = crc16Modbus(bytes);
    row('CRC16/MODBUS', bytesOf(m, 2, true), '低字节在前(Modbus 帧尾顺序)；数值 0x' + hex(m, 2));
    const c = crc16Ccitt(bytes);
    row('CRC16/CCITT', bytesOf(c, 2, false), '高字节在前；数值 0x' + hex(c, 2));
    const k = crc32(bytes);
    row('CRC32', bytesOf(k, 4, false), '高字节在前；低字节在前为 ' + bytesOf(k, 4, true));
  }
  input.addEventListener('input', update);
  input.value = velix.storage.get('input', '');
  update();
</script>
</body>
</html>
)HTML");
        list.append(p);
    }

    {
        AppPlugin p;
        p.id = QStringLiteral("dev-scratchpad");
        p.name = QStringLiteral("进制换算与速记");
        p.shortTitle = QStringLiteral("速记");
        p.iconGlyph = QStringLiteral("📝");
        p.category = QStringLiteral("调试辅助");
        p.author = QStringLiteral("Velix Builtin");
        p.description = QStringLiteral("DEC / HEX / BIN / IEEE 754 单精度浮点即时换算，附自动保存的便签。");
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
        p.description = QStringLiteral("按设定的阈值实时检查通道数值，超出范围时提示(需要读取通道的权限)。");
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
