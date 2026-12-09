#pragma once

#include <QByteArray>
#include <QHostAddress>
#include <QList>
#include <QString>

#include <memory>

#include "comm/remotefs.h"

class QTcpSocket;

// FTP(#10)：Qt 没有 FTP，这里自己实现用到的几条命令。阻塞式，只在 ThreadedRemoteFs 的后台线程里用。
// 被动模式(EPSV，不行再 PASV)；列目录先用 MLSD(格式统一)，服务器不支持再用 LIST(按 Unix / Windows 两种格式解析)。
// 地址写 ftp://主机[:端口][/起始路径]；用户名留空就匿名登录。明文传输，只建议在局域网里用
class FtpRemote : public BlockingRemote
{
public:
    FtpRemote(const QString &url, const QString &user, const QString &password);
    ~FtpRemote() override;

    bool list(const QString &path, QList<RemoteItem> *items, QString *error) override;
    bool download(const QString &path, QIODevice *out,
                  const std::function<bool(qint64, qint64)> &progress, QString *error) override;
    bool upload(const QString &path, QIODevice *in, qint64 size,
                const std::function<bool(qint64, qint64)> &progress, QString *error) override;
    // 在线播放：RETR 开着不关，接着往后读就从数据连接里继续读；跳到别处用 REST 重新开始
    bool read(const QString &path, qint64 offset, qint64 length, QByteArray *data, qint64 *total,
              QString *error) override;
    bool makeDir(const QString &path, QString *error) override;
    bool remove(const QString &path, bool isDir, QString *error) override;
    bool rename(const QString &path, const QString &newPath, QString *error) override;

    // 下面几个解析函数是 static 的，单元测试直接调
    // MLSD 的一行："type=file;size=42;modify=20261202080000; app.bin"
    static bool parseMlsdLine(const QString &line, RemoteItem *item);
    // LIST 的一行：Unix 格式("-rw-r--r-- 1 u g 42 Dec  2 08:00 app.bin")或 Windows 格式("12-02-26 08:00AM 42 app.bin")
    static bool parseListLine(const QString &line, RemoteItem *item);
    // "227 Entering Passive Mode (192,168,1,2,19,137)" → 端口 5001；"229 Entering Extended Passive Mode (|||5001|)" → 5001
    static int parsePasvPort(const QString &reply, QHostAddress *host = nullptr);
    static int parseEpsvPort(const QString &reply);

private:
    QString m_host;
    quint16 m_port = 21;
    QString m_basePath;
    QString m_user;
    QString m_password;
    std::unique_ptr<QTcpSocket> m_control;
    // 在线播放正在读的
    std::unique_ptr<QTcpSocket> m_stream;
    QString m_streamPath;
    qint64 m_streamPos = 0;
    qint64 m_streamTotal = -1;
    void closeStream();

    bool ensureConnected(QString *error);
    // 发一条命令(空的就只读回复)，返回回复码；reply 是回复全文
    int command(const QByteArray &cmd, QString *reply, QString *error);
    int readReply(QString *reply, QString *error);
    std::unique_ptr<QTcpSocket> openData(QString *error);
    bool readAllData(QTcpSocket *data, QIODevice *out, qint64 total,
                     const std::function<bool(qint64, qint64)> &progress, QString *error);
    void disconnectControl();
    QString fullPath(const QString &path) const { return remoteJoinPath(m_basePath, path); }
};
