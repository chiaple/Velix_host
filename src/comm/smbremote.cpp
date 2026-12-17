#include "comm/smbremote.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QUrl>

#ifdef Q_OS_WIN
#include <windows.h>
#include <winnetwk.h>
#endif

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("SmbRemote", text);
}

constexpr int kMountTimeoutMs = 30000;

}  // namespace

// ───────────────────────── 本机文件夹 ─────────────────────────

QString LocalDirRemote::localPath(const QString &path) const
{
    // 去掉 ".."：在线路径来自界面和服务器，不能跑到共享外面
    QStringList parts;
    for (const QString &part : path.split(QLatin1Char('/'), Qt::SkipEmptyParts))
        if (part != QLatin1String("..") && part != QLatin1String("."))
            parts.append(part);
    QString root = m_root;
    while (root.size() > 1 && (root.endsWith(QLatin1Char('/')) || root.endsWith(QLatin1Char('\\'))))
        root.chop(1);
    return parts.isEmpty() ? root : root + QLatin1Char('/') + parts.join(QLatin1Char('/'));
}

bool LocalDirRemote::list(const QString &path, QList<RemoteItem> *items, QString *error)
{
    if (!prepare(error))
        return false;
    const QDir dir(localPath(path));
    if (!dir.exists()) {
        *error = tr("在线位置中不存在该路径");
        return false;
    }
    const QFileInfoList entries = dir.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Readable);
    if (entries.isEmpty() && !dir.isReadable()) {
        *error = tr("没有访问权限：%1").arg(path);
        return false;
    }
    const QString base = remoteNormalizePath(path);
    for (const QFileInfo &info : entries) {
        RemoteItem item;
        item.name = info.fileName();
        item.path = remoteJoinPath(base, item.name);
        item.isDir = info.isDir();
        item.size = item.isDir ? -1 : info.size();
        item.modified = info.lastModified();
        items->append(item);
    }
    return true;
}

bool LocalDirRemote::download(const QString &path, QIODevice *out, const std::function<bool(qint64, qint64)> &progress,
                              QString *error)
{
    if (!prepare(error))
        return false;
    QFile file(localPath(path));
    if (!file.exists()) {
        *error = tr("在线位置中不存在该路径");
        return false;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        *error = file.errorString();
        return false;
    }
    const qint64 total = file.size();
    qint64 received = 0;
    QByteArray buffer(1 << 20, Qt::Uninitialized);
    for (;;) {
        const qint64 n = file.read(buffer.data(), buffer.size());
        if (n < 0) {
            *error = file.errorString();
            return false;
        }
        if (n == 0)
            return true;
        if (out->write(buffer.constData(), n) != n) {
            *error = tr("无法写入本机文件：%1").arg(out->errorString());
            return false;
        }
        received += n;
        if (progress && !progress(received, total)) {
            *error = tr("已取消");
            return false;
        }
    }
}

bool LocalDirRemote::upload(const QString &path, QIODevice *in, qint64 size,
                            const std::function<bool(qint64, qint64)> &progress, QString *error)
{
    if (!prepare(error))
        return false;
    const QString target = localPath(path);
    if (!QFileInfo(QFileInfo(target).absolutePath()).isDir()) {
        *error = tr("在线位置中不存在目标文件夹");
        return false;
    }
    // 先写 .part，写完再换掉原来的：传到一半失败不会把原文件弄坏
    QFile file(target + QStringLiteral(".part"));
    if (!file.open(QIODevice::WriteOnly)) {
        *error = tr("无法写入在线位置：%1").arg(file.errorString());
        return false;
    }
    qint64 sent = 0;
    QByteArray buffer(1 << 20, Qt::Uninitialized);
    QString failure;
    for (;;) {
        const qint64 n = in->read(buffer.data(), buffer.size());
        if (n < 0) {
            failure = tr("无法读取本机文件：%1").arg(in->errorString());
            break;
        }
        if (n == 0)
            break;
        if (file.write(buffer.constData(), n) != n) {
            failure = tr("无法写入在线位置：%1").arg(file.errorString());
            break;
        }
        sent += n;
        if (progress && !progress(sent, size)) {
            failure = tr("已取消");
            break;
        }
    }
    if (failure.isEmpty() && !file.flush())
        failure = tr("无法写入在线位置：%1").arg(file.errorString());
    file.close();
    if (failure.isEmpty()) {
        QFile::remove(target);
        if (!QFile::rename(file.fileName(), target))
            failure = tr("无法写入在线位置：%1").arg(target);
    }
    if (!failure.isEmpty()) {
        QFile::remove(file.fileName());
        *error = failure;
        return false;
    }
    return true;
}

bool LocalDirRemote::read(const QString &path, qint64 offset, qint64 length, QByteArray *data, qint64 *total,
                          QString *error)
{
    if (!prepare(error))
        return false;
    QFile file(localPath(path));
    if (!file.open(QIODevice::ReadOnly)) {
        *error = file.exists() ? file.errorString() : tr("在线位置中不存在该路径");
        return false;
    }
    *total = file.size();
    if (!file.seek(qMin(offset, file.size()))) {
        *error = file.errorString();
        return false;
    }
    *data = file.read(length);
    if (file.error() != QFileDevice::NoError) {
        *error = file.errorString();
        return false;
    }
    return true;
}

bool LocalDirRemote::makeDir(const QString &path, QString *error)
{
    if (!prepare(error))
        return false;
    const QString target = localPath(path);
    if (QFileInfo(target).isDir())
        return true;
    if (!QFileInfo(QFileInfo(target).absolutePath()).isDir()) {
        *error = tr("在线位置中不存在目标文件夹");
        return false;
    }
    if (!QDir().mkdir(target)) {
        *error = QFileInfo::exists(target) ? tr("在线位置中已有同名文件") : tr("无法新建文件夹(没有写入权限？)");
        return false;
    }
    return true;
}

bool LocalDirRemote::remove(const QString &path, bool isDir, QString *error)
{
    if (!prepare(error))
        return false;
    const QString target = localPath(path);
    if (target == localPath(QString())) {
        *error = tr("不能删除在线位置的根目录");
        return false;
    }
    const QFileInfo info(target);
    if (!info.exists() && !info.isSymLink())
        return true;
    const bool ok = isDir && info.isDir() && !info.isSymLink() ? QDir(target).removeRecursively() : QFile::remove(target);
    if (!ok)
        *error = tr("无法删除「%1」(没有写入权限或文件正在使用)").arg(info.fileName());
    return ok;
}

bool LocalDirRemote::rename(const QString &path, const QString &newPath, QString *error)
{
    if (!prepare(error))
        return false;
    const QString from = localPath(path);
    const QString to = localPath(newPath);
    if (!QFileInfo::exists(from)) {
        *error = tr("在线位置中不存在该路径");
        return false;
    }
    // 只改大小写时目标「已存在」的是它自己(不区分大小写的文件系统)
    if (QFileInfo::exists(to) && from.compare(to, Qt::CaseInsensitive) != 0) {
        *error = tr("在线位置中已有同名的文件或文件夹");
        return false;
    }
    if (!QFileInfo(QFileInfo(to).absolutePath()).isDir()) {
        *error = tr("在线位置中不存在目标文件夹");
        return false;
    }
    if (!QFile::rename(from, to)) {
        *error = tr("无法重命名(没有写入权限或文件正在使用)");
        return false;
    }
    return true;
}

// ───────────────────────── SMB ─────────────────────────

SmbRemote::SmbRemote(const QString &url, const QString &user, const QString &password)
    : m_user(user)
    , m_password(password)
{
    m_valid = parseUrl(url, &m_host, &m_share, &m_subPath);
}

bool SmbRemote::parseUrl(const QString &url, QString *host, QString *share, QString *path)
{
    QString text = url.trimmed();
    text.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (text.startsWith(QLatin1String("//")))
        text.prepend(QStringLiteral("smb:"));
    if (!text.contains(QLatin1String("://")))
        text.prepend(QStringLiteral("smb://"));
    const QUrl parsed(text);
    if (parsed.scheme().compare(QLatin1String("smb"), Qt::CaseInsensitive) != 0 || parsed.host().isEmpty())
        return false;
    const QStringList parts = parsed.path(QUrl::FullyDecoded).split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (parts.isEmpty())
        return false;
    *host = parsed.host();
    *share = parts.first();
    *path = remoteNormalizePath(parts.mid(1).join(QLatin1Char('/')));
    return true;
}

QString SmbRemote::gvfsPath(const QString &runtimeDir, const QString &host, const QString &share)
{
    return QDir(runtimeDir).filePath(QStringLiteral("gvfs/smb-share:server=%1,share=%2").arg(host.toLower(), share.toLower()));
}

bool SmbRemote::deviceMatches(const QString &device, const QString &host, const QString &share)
{
    // //user;domain@host/share 或 //host/share
    QString text = QUrl::fromPercentEncoding(device.toUtf8());
    if (!text.startsWith(QLatin1String("//")))
        return false;
    text = text.mid(2);
    const int at = text.lastIndexOf(QLatin1Char('@'), text.indexOf(QLatin1Char('/')));
    if (at >= 0)
        text = text.mid(at + 1);
    const QString deviceHost = text.section(QLatin1Char('/'), 0, 0);
    const QString deviceShare = text.section(QLatin1Char('/'), 1, 1);
    return deviceHost.compare(host, Qt::CaseInsensitive) == 0 && deviceShare.compare(share, Qt::CaseInsensitive) == 0;
}

QString SmbRemote::appleScriptQuote(const QString &text)
{
    QString escaped = text;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QString SmbRemote::mountErrorText(const QString &host, const QString &share, const QString &subPath, const QString &detail)
{
    QString reason = detail;
    if (reason.isEmpty())
        reason = tr("连接超时");
    else if (reason.contains(QLatin1String("(-128)")) || reason.contains(QLatin1String("(-43)")))
        reason = tr("共享「%1」不存在或无权访问").arg(share);  // osascript：挂载失败时访达弹窗被关掉，只报「用户已取消」
    QString text = tr("无法挂载共享 smb://%1/%2：%3").arg(host, share, reason);
    const QStringList rest = subPath.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (!rest.isEmpty()) {
        text += QLatin1Char('\n')
                + tr("服务器地址中主机后的第一段须为共享名。Windows 显示的 \\\\%1\\%2 中「%1」通常是电脑名，"
                     "此时应填写 smb://%3/%2")
                      .arg(share, rest.first(), host);
    }
    return text;
}

QString SmbRemote::findMounted() const
{
#if defined(Q_OS_WIN)
    return QStringLiteral("//%1/%2").arg(m_host, m_share);
#elif defined(Q_OS_MACOS)
    const auto volumes = QStorageInfo::mountedVolumes();
    for (const QStorageInfo &volume : volumes)
        if (deviceMatches(QString::fromUtf8(volume.device()), m_host, m_share))
            return volume.rootPath();
    return {};
#else
    QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (runtime.isEmpty())
        runtime = QStringLiteral("/run/user/%1").arg(getuid());
    const QString path = gvfsPath(runtime, m_host, m_share);
    return QFileInfo(path).isDir() ? path : QString();
#endif
}

bool SmbRemote::prepare(QString *error)
{
    if (!m_valid) {
        *error = tr("服务器地址格式应为 smb://服务器/共享[/路径]");
        return false;
    }
    QString root = findMounted();
#if defined(Q_OS_WIN)
    if (!QFileInfo(root).isDir() && !m_user.isEmpty()) {
        // 交给系统登录这个共享(跟资源管理器里输入用户名密码一样)，之后 \\服务器\共享 就能直接访问
        std::wstring remote = QStringLiteral("\\\\%1\\%2").arg(m_host, m_share).toStdWString();
        std::wstring user = m_user.toStdWString();
        std::wstring password = m_password.toStdWString();
        NETRESOURCEW resource = {};
        resource.dwType = RESOURCETYPE_DISK;
        resource.lpRemoteName = remote.data();
        const DWORD result = WNetAddConnection2W(&resource, password.c_str(), user.c_str(), 0);
        if (result != NO_ERROR && result != ERROR_SESSION_CREDENTIAL_CONFLICT) {
            *error = result == ERROR_LOGON_FAILURE || result == ERROR_ACCESS_DENIED
                         ? tr("用户名或密码不正确")
                         : mountErrorText(m_host, m_share, m_subPath, tr("错误 %1").arg(result));
            return false;
        }
    }
    if (!QFileInfo(root).isDir()) {
        *error = tr("无法访问共享 \\\\%1\\%2，请检查地址和网络").arg(m_host, m_share);
        return false;
    }
#elif defined(Q_OS_MACOS)
    if (root.isEmpty()) {
        // 跟访达「连接服务器」一样挂载到 /Volumes。脚本从标准输入传，密码不出现在进程列表里
        QString script = QStringLiteral("mount volume %1").arg(appleScriptQuote(QStringLiteral("smb://%1/%2").arg(m_host, m_share)));
        if (!m_user.isEmpty())
            script += QStringLiteral(" as user name %1 with password %2").arg(appleScriptQuote(m_user), appleScriptQuote(m_password));
        QProcess process;
        process.start(QStringLiteral("/usr/bin/osascript"), {QStringLiteral("-")});
        process.write(script.toUtf8());
        process.closeWriteChannel();
        if (!process.waitForFinished(kMountTimeoutMs) || process.exitCode() != 0) {
            const QString detail = QString::fromUtf8(process.readAllStandardError()).trimmed();
            process.kill();
            *error = mountErrorText(m_host, m_share, m_subPath, detail);
            return false;
        }
        root = findMounted();
        if (root.isEmpty()) {
            *error = tr("共享已挂载，但找不到挂载位置");
            return false;
        }
    }
#elif !QT_CONFIG(process)
    Q_UNUSED(root);
    *error = tr("网页版不支持直接挂载 SMB 共享");
    return false;
#else
    if (root.isEmpty()) {
        const QString gio = QStandardPaths::findExecutable(QStringLiteral("gio"));
        if (gio.isEmpty()) {
            *error = tr("需要安装 gvfs(gio 命令)才能访问 SMB 共享");
            return false;
        }
        QProcess process;
        QStringList args{QStringLiteral("mount")};
        if (m_user.isEmpty())
            args << QStringLiteral("-a");
        args << QStringLiteral("smb://%1/%2").arg(m_host, m_share);
        process.start(gio, args);
        // gio 依次问用户名、域、密码
        if (!m_user.isEmpty())
            process.write((m_user + QStringLiteral("\n\n") + m_password + QLatin1Char('\n')).toUtf8());
        process.closeWriteChannel();
        if (!process.waitForFinished(kMountTimeoutMs) || process.exitCode() != 0) {
            const QString detail = QString::fromUtf8(process.readAllStandardError()).trimmed();
            process.kill();
            *error = mountErrorText(m_host, m_share, m_subPath, detail);
            return false;
        }
        root = findMounted();
        if (root.isEmpty()) {
            *error = tr("共享已挂载，但找不到挂载位置");
            return false;
        }
    }
#endif
    m_root = m_subPath == QLatin1String("/") ? root : root + m_subPath;
    return true;
}
