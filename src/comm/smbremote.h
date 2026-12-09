#pragma once

#include <QString>

#include "comm/remotefs.h"

// 本机能直接访问的文件夹当作在线位置(列目录、复制)。SMB 挂载好之后就用它
class LocalDirRemote : public BlockingRemote
{
public:
    explicit LocalDirRemote(const QString &root = QString()) : m_root(root) {}

    bool list(const QString &path, QList<RemoteItem> *items, QString *error) override;
    bool download(const QString &path, QIODevice *out,
                  const std::function<bool(qint64, qint64)> &progress, QString *error) override;
    bool upload(const QString &path, QIODevice *in, qint64 size,
                const std::function<bool(qint64, qint64)> &progress, QString *error) override;
    bool read(const QString &path, qint64 offset, qint64 length, QByteArray *data, qint64 *total,
              QString *error) override;
    bool makeDir(const QString &path, QString *error) override;
    bool remove(const QString &path, bool isDir, QString *error) override;
    bool rename(const QString &path, const QString &newPath, QString *error) override;

protected:
    // 子类在这里把共享挂载好、确定 m_root；失败返回 false
    virtual bool prepare(QString *) { return !m_root.isEmpty(); }
    QString localPath(const QString &path) const;
    QString m_root;
};

// Windows 共享(SMB，#10)：不自己实现 SMB 协议，用系统的：
//   Windows：直接访问 \\服务器\共享，需要登录时用 WNetAddConnection2 交给系统登录
//   macOS：  跟访达「连接服务器」一样挂载到 /Volumes(已经挂载的直接用)
//   Linux：  gio mount 挂载到 gvfs
// 地址写 smb://服务器/共享[/路径]，也可以写 \\服务器\共享\路径
class SmbRemote : public LocalDirRemote
{
public:
    SmbRemote(const QString &url, const QString &user, const QString &password);

    // smb://host/share/a/b、\\host\share\a\b、//host/share 都认；share 为空返回 false
    static bool parseUrl(const QString &url, QString *host, QString *share, QString *path);
    // gvfs 挂载的位置：<运行目录>/gvfs/smb-share:server=host,share=share
    static QString gvfsPath(const QString &runtimeDir, const QString &host, const QString &share);
    // macOS 挂载列表里设备名是 //user@host/share(可能带百分号编码)：对得上 host 和 share 就是它
    static bool deviceMatches(const QString &device, const QString &host, const QString &share);
    // 放进 AppleScript 字符串里：转义反斜杠和引号
    static QString appleScriptQuote(const QString &text);
    // 挂载失败的提示：系统给的原因(macOS 共享名不对时只说「用户已取消 (-128)」，看不懂)换成能看懂的，
    // 地址里共享名后面还有一段时，提醒第一段要写共享名(\\电脑名\共享 里的电脑名常被当成共享名)
    static QString mountErrorText(const QString &host, const QString &share, const QString &subPath, const QString &detail);

protected:
    bool prepare(QString *error) override;

private:
    QString m_host;
    QString m_share;
    QString m_subPath;
    QString m_user;
    QString m_password;
    bool m_valid = false;

    QString findMounted() const;
};
