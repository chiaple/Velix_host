#include "data/pluginpackage.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSysInfo>

namespace PluginPackage {
namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("PluginPackage", text);
}

const QString kPending = QStringLiteral(".pending");
const QString kUninstall = QStringLiteral(".uninstall");  // 一行一个 id

bool validId(const QString &id)
{
    static const QRegularExpression pattern(QStringLiteral("^[a-z0-9][a-z0-9.-]{0,63}$"));
    return pattern.match(id).hasMatch();
}

// 库文件名只能是一个文件名，不能带路径
bool validFileName(const QString &name)
{
    return !name.isEmpty() && name != QLatin1String(".") && name != QLatin1String("..")
           && !name.contains(QLatin1Char('/')) && !name.contains(QLatin1Char('\\')) && !name.startsWith(QLatin1Char('.'));
}

Manifest readManifest(const QJsonObject &object)
{
    Manifest manifest;
    manifest.id = object.value(QStringLiteral("id")).toString().trimmed();
    manifest.name = object.value(QStringLiteral("name")).toString().trimmed();
    manifest.version = object.value(QStringLiteral("version")).toString().trimmed();
    manifest.author = object.value(QStringLiteral("author")).toString().trimmed();
    manifest.description = object.value(QStringLiteral("description")).toString().trimmed();
    manifest.apiVersion = object.value(QStringLiteral("apiVersion")).toInt();
    for (const QJsonValue &value : object.value(QStringLiteral("permissions")).toArray())
        manifest.permissions << value.toString();
    return manifest;
}

QJsonObject writeManifest(const Manifest &manifest)
{
    return {{"id", manifest.id},
            {"name", manifest.name},
            {"version", manifest.version},
            {"author", manifest.author},
            {"description", manifest.description},
            {"apiVersion", manifest.apiVersion},
            {"permissions", QJsonArray::fromStringList(manifest.permissions)}};
}

bool readManifestFile(const QString &folder, Manifest *manifest)
{
    QFile file(QDir(folder).filePath(QStringLiteral("manifest.json")));
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject())
        return false;
    *manifest = readManifest(doc.object());
    return validId(manifest->id);
}

QStringList uninstallList(const QString &root)
{
    QFile file(QDir(root).filePath(kUninstall));
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
}

} // namespace

QString currentPlatform()
{
#if defined(Q_OS_MACOS)
    const QString os = QStringLiteral("macos");
#elif defined(Q_OS_WIN)
    const QString os = QStringLiteral("windows");
#else
    const QString os = QStringLiteral("linux");
#endif
    QString arch = QSysInfo::buildCpuArchitecture();
    if (arch == QLatin1String("x86_64") || arch == QLatin1String("amd64"))
        arch = QStringLiteral("x86_64");
    return os + QLatin1Char('-') + arch;
}

QString permissionLabel(const QString &permission)
{
    if (permission == QLatin1String("readChannels"))
        return tr("读取通道数据");
    if (permission == QLatin1String("sendCommands"))
        return tr("向设备发送指令");
    if (permission == QLatin1String("variables"))
        return tr("读写变量");
    if (permission == QLatin1String("flows"))
        return tr("运行、停止流程");
    if (permission == QLatin1String("files"))
        return tr("读取、保存文件区的文件");
    if (permission == QLatin1String("network"))
        return tr("访问网络");
    return permission;
}

bool parse(const QString &path, Package *package, QString *error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = tr("无法打开安装包：%1").arg(file.errorString());
        return false;
    }
    return parseData(file.readAll(), package, error);
}

bool parseData(const QByteArray &json, Package *package, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &parseError);
    if (!doc.isObject())
        return fail(tr("不是有效的插件安装包(JSON 格式错误：%1)").arg(parseError.errorString()));
    const QJsonObject root = doc.object();
    if (root.value(QStringLiteral("velixPlugin")).toInt() != 1)
        return fail(tr("不是 Velix 插件安装包，或安装包格式版本过新"));
    Package result;
    result.manifest = readManifest(root.value(QStringLiteral("manifest")).toObject());
    if (!validId(result.manifest.id))
        return fail(tr("安装包的插件标识「%1」无效(只能使用小写字母、数字、- 和 .)").arg(result.manifest.id));
    if (result.manifest.name.isEmpty())
        result.manifest.name = result.manifest.id;

    const QJsonObject binaries = root.value(QStringLiteral("binaries")).toObject();
    result.platforms = binaries.keys();
    const QString platform = currentPlatform();
    QJsonObject binary = binaries.value(platform).toObject();
    if (binary.isEmpty() && platform.startsWith(QLatin1String("macos-")))
        binary = binaries.value(QStringLiteral("macos-universal")).toObject();
    if (!binary.isEmpty()) {
        const QString fileName = binary.value(QStringLiteral("file")).toString();
        if (!validFileName(fileName))
            return fail(tr("安装包中的文件名「%1」无效").arg(fileName));
        const QString encoding = binary.value(QStringLiteral("encoding")).toString(QStringLiteral("base64"));
        const QByteArray data = binary.value(QStringLiteral("data")).toString().toLatin1();
        if (encoding == QLatin1String("hex"))
            result.library = QByteArray::fromHex(data);
        else if (encoding == QLatin1String("base64"))
            result.library = QByteArray::fromBase64(data);
        else
            return fail(tr("安装包使用了不支持的编码「%1」").arg(encoding));
        if (result.library.isEmpty())
            return fail(tr("安装包中 %1 平台的库文件为空").arg(platform));
        result.fileName = fileName;
    }
    *package = result;
    return true;
}

bool install(const QString &root, const Package &package, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    if (!validId(package.manifest.id))
        return fail(tr("插件标识无效"));
    if (package.fileName.isEmpty())
        return fail(tr("安装包中没有适用于本机(%1)的版本").arg(currentPlatform()));
    const QDir pending(QDir(root).filePath(kPending));
    const QString folder = pending.filePath(package.manifest.id);
    QDir(folder).removeRecursively();
    if (!QDir().mkpath(folder))
        return fail(tr("无法创建文件夹：%1").arg(QDir::toNativeSeparators(folder)));
    QSaveFile library(QDir(folder).filePath(package.fileName));
    if (!library.open(QIODevice::WriteOnly) || library.write(package.library) != package.library.size() || !library.commit())
        return fail(tr("无法写入 %1：%2").arg(QDir::toNativeSeparators(library.fileName()), library.errorString()));
    QSaveFile manifest(QDir(folder).filePath(QStringLiteral("manifest.json")));
    if (!manifest.open(QIODevice::WriteOnly))
        return fail(tr("无法写入 %1：%2").arg(QDir::toNativeSeparators(manifest.fileName()), manifest.errorString()));
    manifest.write(QJsonDocument(writeManifest(package.manifest)).toJson());
    if (!manifest.commit())
        return fail(tr("无法写入 %1：%2").arg(QDir::toNativeSeparators(manifest.fileName()), manifest.errorString()));
    // 之前点过卸载、又重新装：不再卸载
    QStringList uninstall = uninstallList(root);
    if (uninstall.removeAll(package.manifest.id) > 0) {
        QSaveFile list(QDir(root).filePath(kUninstall));
        if (list.open(QIODevice::WriteOnly)) {
            list.write(uninstall.join(QLatin1Char('\n')).toUtf8());
            list.commit();
        }
    }
    return true;
}

void scheduleUninstall(const QString &root, const QString &id)
{
    if (!validId(id))
        return;
    QDir(QDir(QDir(root).filePath(kPending)).filePath(id)).removeRecursively();  // 还没生效的安装直接取消
    QStringList list = uninstallList(root);
    if (list.contains(id))
        return;
    list << id;
    QDir().mkpath(root);
    QSaveFile file(QDir(root).filePath(kUninstall));
    if (file.open(QIODevice::WriteOnly)) {
        file.write(list.join(QLatin1Char('\n')).toUtf8());
        file.commit();
    }
}

void applyPending(const QString &root)
{
    const QDir dir(root);
    for (const QString &id : uninstallList(root)) {
        if (validId(id))
            QDir(dir.filePath(id)).removeRecursively();
    }
    QFile::remove(dir.filePath(kUninstall));
    const QDir pending(dir.filePath(kPending));
    for (const QString &id : pending.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (!validId(id))
            continue;
        QDir(dir.filePath(id)).removeRecursively();
        QDir().rename(pending.filePath(id), dir.filePath(id));
    }
    pending.rmdir(QStringLiteral("."));
    QDir(root).rmdir(kPending);
}

QList<Installed> installed(const QString &root)
{
    QList<Installed> result;
    const QDir dir(root);
    const QStringList uninstall = uninstallList(root);
    const QDir pending(dir.filePath(kPending));
    QStringList seen;
    for (const QString &id : dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        Installed entry;
        entry.folder = dir.filePath(id);
        if (!readManifestFile(entry.folder, &entry.manifest))
            continue;
        entry.pendingUninstall = uninstall.contains(entry.manifest.id);
        if (pending.exists(id)) {
            Manifest newer;
            if (readManifestFile(pending.filePath(id), &newer))
                entry.manifest = newer;
            entry.pendingInstall = true;
        }
        seen << id;
        result << entry;
    }
    for (const QString &id : pending.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        if (seen.contains(id))
            continue;
        Installed entry;
        entry.folder = pending.filePath(id);
        if (!readManifestFile(entry.folder, &entry.manifest))
            continue;
        entry.pendingInstall = true;
        result << entry;
    }
    return result;
}

} // namespace PluginPackage
