#pragma once

#include <QString>

#include "comm/remotefs.h"

// SFTP(#10)：经 SSH 访问 Linux 板子、树莓派、服务器、NAS 上的文件。用 libssh(跟连接方式里的 SSH 同一个库)，
// 阻塞式，只在 ThreadedRemoteFs 的后台线程里用。
// 地址写 sftp://主机[:端口][/起始路径]。登录：先试 ssh-agent 和 ~/.ssh 里的默认私钥，不行再用密码；
// 服务器身份跟系统 ssh 命令共用 ~/.ssh/known_hosts：第一次连记下指纹，以后指纹变了不连
class SftpRemote : public BlockingRemote
{
public:
    SftpRemote(const QString &url, const QString &user, const QString &password);
    ~SftpRemote() override;

    bool list(const QString &path, QList<RemoteItem> *items, QString *error) override;
    bool download(const QString &path, QIODevice *out,
                  const std::function<bool(qint64, qint64)> &progress, QString *error) override;
    bool upload(const QString &path, QIODevice *in, qint64 size,
                const std::function<bool(qint64, qint64)> &progress, QString *error) override;
    // 在线播放：同一个文件开着不关，跳到要读的位置读
    bool read(const QString &path, qint64 offset, qint64 length, QByteArray *data, qint64 *total,
              QString *error) override;
    bool makeDir(const QString &path, QString *error) override;
    bool remove(const QString &path, bool isDir, QString *error) override;
    bool rename(const QString &path, const QString &newPath, QString *error) override;

private:
    QString m_host;
    quint16 m_port = 22;
    QString m_basePath;
    QString m_user;
    QString m_password;
    void *m_session = nullptr;  // ssh_session(头文件里不引 libssh)
    void *m_sftp = nullptr;     // sftp_session
    void *m_streamFile = nullptr;  // sftp_file：在线播放正在读的
    QString m_streamPath;
    qint64 m_streamTotal = -1;

    bool ensureConnected(QString *error);
    void disconnect();
    QString sftpError(const QString &path) const;
    QString fullPath(const QString &path) const { return remoteJoinPath(m_basePath, path); }
};
