#include "comm/sftpremote.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QIODevice>
#include <QUrl>

#include <libssh/libssh.h>
#include <libssh/sftp.h>

#include <fcntl.h>

namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("SftpRemote", text);
}

}  // namespace

SftpRemote::SftpRemote(const QString &url, const QString &user, const QString &password)
    : m_user(user)
    , m_password(password)
{
    QString text = url.trimmed();
    if (!text.contains(QLatin1String("://")))
        text.prepend(QStringLiteral("sftp://"));
    const QUrl parsed(text);
    m_host = parsed.host();
    m_port = quint16(parsed.port(22));
    m_basePath = remoteNormalizePath(parsed.path(QUrl::FullyDecoded));
    if (m_user.isEmpty())
        m_user = parsed.userName();
}

SftpRemote::~SftpRemote()
{
    disconnect();
}

void SftpRemote::disconnect()
{
    if (m_streamFile) {
        sftp_close(static_cast<sftp_file>(m_streamFile));
        m_streamFile = nullptr;
    }
    if (m_sftp) {
        sftp_free(static_cast<sftp_session>(m_sftp));
        m_sftp = nullptr;
    }
    if (m_session) {
        auto session = static_cast<ssh_session>(m_session);
        if (ssh_is_connected(session))
            ssh_disconnect(session);
        ssh_free(session);
        m_session = nullptr;
    }
}

bool SftpRemote::ensureConnected(QString *error)
{
    if (m_session && m_sftp && ssh_is_connected(static_cast<ssh_session>(m_session)))
        return true;
    disconnect();
    if (m_host.isEmpty()) {
        *error = tr("服务器地址不正确");
        return false;
    }
    ssh_session session = ssh_new();
    if (!session) {
        *error = tr("无法创建 SSH 会话");
        return false;
    }
    m_session = session;
    const QByteArray host = m_host.toUtf8();
    const QByteArray user = m_user.toUtf8();
    unsigned int port = m_port;
    long timeout = 10;
    ssh_options_set(session, SSH_OPTIONS_HOST, host.constData());
    ssh_options_set(session, SSH_OPTIONS_PORT, &port);
    if (!user.isEmpty())
        ssh_options_set(session, SSH_OPTIONS_USER, user.constData());
    ssh_options_set(session, SSH_OPTIONS_TIMEOUT, &timeout);

    if (ssh_connect(session) != SSH_OK) {
        *error = tr("无法连接 %1：%2").arg(m_host, QString::fromUtf8(ssh_get_error(session)));
        disconnect();
        return false;
    }
    // 核对服务器身份，跟 SSH 连接方式一样：指纹变了不连，第一次连记下
    switch (ssh_session_is_known_server(session)) {
    case SSH_KNOWN_HOSTS_OK:
        break;
    case SSH_KNOWN_HOSTS_CHANGED:
    case SSH_KNOWN_HOSTS_OTHER:
        *error = tr("%1 的身份指纹与上次不一致(可能重装过系统)。确认无误后，在终端运行 ssh-keygen -R %1 删除旧记录再连接")
                     .arg(m_host);
        disconnect();
        return false;
    case SSH_KNOWN_HOSTS_NOT_FOUND:
    case SSH_KNOWN_HOSTS_UNKNOWN: {
        // 第一次连：记下指纹。~/.ssh 不存在时先建(只有自己能读写)，不然记不下来，以后每次都当第一次
        const QString sshDir = QDir::home().filePath(QStringLiteral(".ssh"));
        if (!QDir(sshDir).exists() && QDir().mkpath(sshDir))
            QFile::setPermissions(sshDir, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        ssh_session_update_known_hosts(session);
        break;
    }
    case SSH_KNOWN_HOSTS_ERROR:
        *error = tr("核对服务器身份时出错：%1").arg(QString::fromUtf8(ssh_get_error(session)));
        disconnect();
        return false;
    }

    bool authed = ssh_userauth_publickey_auto(session, nullptr, nullptr) == SSH_AUTH_SUCCESS;
    if (!authed && !m_password.isEmpty())
        authed = ssh_userauth_password(session, nullptr, m_password.toUtf8().constData()) == SSH_AUTH_SUCCESS;
    if (!authed) {
        *error = tr("登录 %1@%2 失败：用户名、密码或私钥不正确").arg(m_user, m_host);
        disconnect();
        return false;
    }

    sftp_session sftp = sftp_new(session);
    if (!sftp || sftp_init(sftp) != SSH_OK) {
        *error = tr("服务器未开启 SFTP：%1").arg(QString::fromUtf8(ssh_get_error(session)));
        if (sftp)
            sftp_free(sftp);
        disconnect();
        return false;
    }
    m_sftp = sftp;
    return true;
}

QString SftpRemote::sftpError(const QString &path) const
{
    const int code = m_sftp ? sftp_get_error(static_cast<sftp_session>(m_sftp)) : SSH_FX_FAILURE;
    switch (code) {
    case SSH_FX_NO_SUCH_FILE:
    case SSH_FX_NO_SUCH_PATH:
        return tr("在线位置中不存在该路径");
    case SSH_FX_PERMISSION_DENIED:
        return tr("没有访问权限：%1").arg(path);
    default:
        break;
    }
    // 有的 libssh 版本打开失败后不设 sftp 错误码：看一下路径还在不在
    if (m_sftp) {
        const QByteArray encoded = path.toUtf8();
        if (sftp_attributes attr = sftp_stat(static_cast<sftp_session>(m_sftp), encoded.constData()))
            sftp_attributes_free(attr);
        else
            return tr("在线位置中不存在该路径");
    }
    return QString::fromUtf8(ssh_get_error(static_cast<ssh_session>(m_session)));
}

bool SftpRemote::list(const QString &path, QList<RemoteItem> *items, QString *error)
{
    for (int attempt = 0; attempt < 2; ++attempt) {
        error->clear();
        if (!ensureConnected(error))
            return false;
        auto sftp = static_cast<sftp_session>(m_sftp);
        const QString dirPath = fullPath(path);
        const QByteArray encoded = dirPath.toUtf8();
        sftp_dir dir = sftp_opendir(sftp, encoded.constData());
        if (!dir) {
            if (!ssh_is_connected(static_cast<ssh_session>(m_session))) {
                disconnect();  // 闲置被断开：重连再试一次
                continue;
            }
            *error = sftpError(dirPath);
            return false;
        }
        const QString base = remoteNormalizePath(path);
        while (sftp_attributes attr = sftp_readdir(sftp, dir)) {
            const QString name = QString::fromUtf8(attr->name);
            if (name != QLatin1String(".") && name != QLatin1String("..") && !name.isEmpty()) {
                RemoteItem item;
                item.name = name;
                item.path = remoteJoinPath(base, name);
                item.isDir = attr->type == SSH_FILEXFER_TYPE_DIRECTORY;
                if (attr->type == SSH_FILEXFER_TYPE_SYMLINK) {
                    // 链接：看它指向的是不是文件夹
                    const QByteArray target = remoteJoinPath(dirPath, name).toUtf8();
                    if (sftp_attributes resolved = sftp_stat(sftp, target.constData())) {
                        item.isDir = resolved->type == SSH_FILEXFER_TYPE_DIRECTORY;
                        sftp_attributes_free(resolved);
                    }
                }
                item.size = item.isDir ? -1 : qint64(attr->size);
                if (attr->mtime)
                    item.modified = QDateTime::fromSecsSinceEpoch(qint64(attr->mtime));
                items->append(item);
            }
            sftp_attributes_free(attr);
        }
        const bool ok = sftp_dir_eof(dir);
        sftp_closedir(dir);
        if (!ok)
            *error = sftpError(dirPath);
        return ok;
    }
    return false;
}

bool SftpRemote::download(const QString &path, QIODevice *out, const std::function<bool(qint64, qint64)> &progress,
                          QString *error)
{
    for (int attempt = 0; attempt < 2; ++attempt) {
        error->clear();
        if (!ensureConnected(error))
            return false;
        auto sftp = static_cast<sftp_session>(m_sftp);
        const QString filePath = fullPath(path);
        const QByteArray encoded = filePath.toUtf8();
        sftp_file file = sftp_open(sftp, encoded.constData(), O_RDONLY, 0);
        if (!file) {
            if (!ssh_is_connected(static_cast<ssh_session>(m_session))) {
                disconnect();
                continue;
            }
            *error = sftpError(filePath);
            return false;
        }
        qint64 total = -1;
        if (sftp_attributes attr = sftp_fstat(file)) {
            total = qint64(attr->size);
            sftp_attributes_free(attr);
        }
        qint64 received = 0;
        QByteArray buffer(64 * 1024, Qt::Uninitialized);
        bool ok = true;
        for (;;) {
            const auto n = sftp_read(file, buffer.data(), size_t(buffer.size()));
            if (n == 0)
                break;
            if (n < 0) {
                *error = sftpError(filePath);
                ok = false;
                break;
            }
            if (out->write(buffer.constData(), n) != n) {
                *error = tr("无法写入本机文件：%1").arg(out->errorString());
                ok = false;
                break;
            }
            received += n;
            if (progress && !progress(received, total)) {
                *error = tr("已取消");
                ok = false;
                break;
            }
        }
        sftp_close(file);
        return ok;
    }
    return false;
}

bool SftpRemote::upload(const QString &path, QIODevice *in, qint64 size, const std::function<bool(qint64, qint64)> &progress,
                        QString *error)
{
    for (int attempt = 0; attempt < 2; ++attempt) {
        error->clear();
        if (!in->seek(0)) {
            *error = tr("无法读取本机文件：%1").arg(in->errorString());
            return false;
        }
        if (!ensureConnected(error))
            return false;
        auto sftp = static_cast<sftp_session>(m_sftp);
        const QString filePath = fullPath(path);
        const QByteArray encoded = filePath.toUtf8();
        sftp_file file = sftp_open(sftp, encoded.constData(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (!file) {
            if (!ssh_is_connected(static_cast<ssh_session>(m_session))) {
                disconnect();
                continue;
            }
            const int code = sftp_get_error(sftp);
            *error = code == SSH_FX_PERMISSION_DENIED ? tr("没有写入权限")
                   : code == SSH_FX_NO_SUCH_FILE      ? tr("在线位置中不存在目标文件夹")
                                                      : QString::fromUtf8(ssh_get_error(static_cast<ssh_session>(m_session)));
            return false;
        }
        qint64 sent = 0;
        QByteArray buffer(64 * 1024, Qt::Uninitialized);
        bool ok = true;
        for (;;) {
            const qint64 n = in->read(buffer.data(), buffer.size());
            if (n < 0) {
                *error = tr("无法读取本机文件：%1").arg(in->errorString());
                ok = false;
                break;
            }
            if (n == 0)
                break;
            if (sftp_write(file, buffer.constData(), size_t(n)) != n) {
                *error = QString::fromUtf8(ssh_get_error(static_cast<ssh_session>(m_session)));
                ok = false;
                break;
            }
            sent += n;
            if (progress && !progress(sent, size)) {
                *error = tr("已取消");
                ok = false;
                break;
            }
        }
        if (sftp_close(file) != SSH_OK && ok) {
            *error = QString::fromUtf8(ssh_get_error(static_cast<ssh_session>(m_session)));
            ok = false;
        }
        return ok;
    }
    return false;
}

bool SftpRemote::read(const QString &path, qint64 offset, qint64 length, QByteArray *data, qint64 *total,
                      QString *error)
{
    for (int attempt = 0; attempt < 2; ++attempt) {
        error->clear();
        data->clear();
        if (!ensureConnected(error))
            return false;
        auto sftp = static_cast<sftp_session>(m_sftp);
        const QString filePath = fullPath(path);
        if (!m_streamFile || m_streamPath != path) {
            if (m_streamFile)
                sftp_close(static_cast<sftp_file>(m_streamFile));
            const QByteArray encoded = filePath.toUtf8();
            m_streamFile = sftp_open(sftp, encoded.constData(), O_RDONLY, 0);
            if (!m_streamFile) {
                if (!ssh_is_connected(static_cast<ssh_session>(m_session))) {
                    disconnect();
                    continue;
                }
                *error = sftpError(filePath);
                return false;
            }
            m_streamPath = path;
            m_streamTotal = -1;
            if (sftp_attributes attr = sftp_fstat(static_cast<sftp_file>(m_streamFile))) {
                m_streamTotal = qint64(attr->size);
                sftp_attributes_free(attr);
            }
        }
        auto file = static_cast<sftp_file>(m_streamFile);
        *total = m_streamTotal;
        if (sftp_seek64(file, quint64(offset)) < 0) {
            disconnect();
            continue;
        }
        data->resize(length);
        qint64 got = 0;
        bool failed = false;
        while (got < length) {
            const auto n = sftp_read(file, data->data() + got, size_t(qMin<qint64>(length - got, 64 * 1024)));
            if (n == 0)
                break;
            if (n < 0) {
                failed = true;
                break;
            }
            got += n;
        }
        if (failed) {
            if (!ssh_is_connected(static_cast<ssh_session>(m_session))) {
                disconnect();
                continue;
            }
            *error = sftpError(filePath);
            return false;
        }
        data->truncate(got);
        return true;
    }
    return false;
}

namespace {

// 删除整个文件夹：先删里面的(链接只删链接本身，不进去)，再删文件夹
bool sftpRemoveTree(sftp_session sftp, const QByteArray &dirPath)
{
    sftp_dir dir = sftp_opendir(sftp, dirPath.constData());
    if (!dir)
        return false;
    bool ok = true;
    while (sftp_attributes attr = sftp_readdir(sftp, dir)) {
        const QByteArray name(attr->name);
        const bool isDir = attr->type == SSH_FILEXFER_TYPE_DIRECTORY;
        sftp_attributes_free(attr);
        if (name == "." || name == ".." || name.isEmpty())
            continue;
        const QByteArray child = dirPath + '/' + name;
        if (!(isDir ? sftpRemoveTree(sftp, child) : sftp_unlink(sftp, child.constData()) == SSH_OK)) {
            ok = false;
            break;
        }
    }
    sftp_closedir(dir);
    return ok && sftp_rmdir(sftp, dirPath.constData()) == SSH_OK;
}

}  // namespace

bool SftpRemote::makeDir(const QString &path, QString *error)
{
    for (int attempt = 0; attempt < 2; ++attempt) {
        error->clear();
        if (!ensureConnected(error))
            return false;
        auto sftp = static_cast<sftp_session>(m_sftp);
        const QByteArray encoded = fullPath(path).toUtf8();
        if (sftp_mkdir(sftp, encoded.constData(), 0755) == SSH_OK)
            return true;
        if (!ssh_is_connected(static_cast<ssh_session>(m_session))) {
            disconnect();
            continue;
        }
        // 已经有了也算成功(有的服务器回 FILE_ALREADY_EXISTS，有的只回 FAILURE)
        if (sftp_attributes attr = sftp_stat(sftp, encoded.constData())) {
            const bool isDir = attr->type == SSH_FILEXFER_TYPE_DIRECTORY;
            sftp_attributes_free(attr);
            if (isDir)
                return true;
            *error = tr("在线位置中已有同名文件");
            return false;
        }
        *error = sftp_get_error(sftp) == SSH_FX_PERMISSION_DENIED ? tr("没有写入权限") : sftpError(fullPath(path));
        return false;
    }
    return false;
}

bool SftpRemote::remove(const QString &path, bool isDir, QString *error)
{
    if (remoteNormalizePath(path) == QLatin1String("/")) {
        *error = tr("不能删除在线位置的根目录");
        return false;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        error->clear();
        if (!ensureConnected(error))
            return false;
        auto sftp = static_cast<sftp_session>(m_sftp);
        const QByteArray encoded = fullPath(path).toUtf8();
        sftp_attributes attr = sftp_lstat(sftp, encoded.constData());
        if (!attr) {
            if (!ssh_is_connected(static_cast<ssh_session>(m_session))) {
                disconnect();
                continue;
            }
            return true;  // 在线已经没有了
        }
        const bool dir = attr->type == SSH_FILEXFER_TYPE_DIRECTORY;
        sftp_attributes_free(attr);
        const bool ok = dir && isDir ? sftpRemoveTree(sftp, encoded) : sftp_unlink(sftp, encoded.constData()) == SSH_OK;
        if (!ok)
            *error = sftp_get_error(sftp) == SSH_FX_PERMISSION_DENIED ? tr("没有写入权限") : sftpError(fullPath(path));
        return ok;
    }
    return false;
}

bool SftpRemote::rename(const QString &path, const QString &newPath, QString *error)
{
    for (int attempt = 0; attempt < 2; ++attempt) {
        error->clear();
        if (!ensureConnected(error))
            return false;
        auto sftp = static_cast<sftp_session>(m_sftp);
        const QByteArray from = fullPath(path).toUtf8();
        const QByteArray to = fullPath(newPath).toUtf8();
        if (sftp_attributes existing = sftp_lstat(sftp, to.constData())) {
            sftp_attributes_free(existing);
            if (from.toLower() != to.toLower()) {
                *error = tr("在线位置中已有同名的文件或文件夹");
                return false;
            }
        }
        if (sftp_rename(sftp, from.constData(), to.constData()) == SSH_OK)
            return true;
        if (!ssh_is_connected(static_cast<ssh_session>(m_session))) {
            disconnect();
            continue;
        }
        *error = sftp_get_error(sftp) == SSH_FX_PERMISSION_DENIED ? tr("没有写入权限") : sftpError(fullPath(path));
        return false;
    }
    return false;
}
