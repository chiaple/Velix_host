#pragma once

#include <QDialog>
#include <QList>
#include <QPointer>
#include <QString>

#include <functional>

#include "data/remoteconnections.h"

class FileStore;
class RemoteFolderSync;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QStackedWidget;
class OAuthLogin;
class QFormLayout;
class RemoteFs;
struct RemoteItem;

// 添加 / 编辑一个在线位置连接(#10)。新建时先选种类(云存储 / 网络连接 / 其他三组，暂不支持的灰掉)，
// 再填服务器地址和账号；编辑时直接到表单。可以先「测试连接」
class RemoteConnectionDialog : public QDialog
{
    Q_OBJECT

public:
    // connection.id 为空是新建
    RemoteConnectionDialog(RemoteConnectionStore *store, const RemoteConnection &connection, QWidget *parent = nullptr);
    QString savedId() const { return m_savedId; }

    // 种类在界面上的名字，比如 webdav → WebDAV 服务器
    static QString kindLabel(const QString &kind);

private:
    void showForm(const QString &kind);
    void testConnection();
    void save();
    void login();
    RemoteConnection formConnection() const;
    bool isCloud() const;
    // 云存储要用的凭据：这次新登录的，或者原来存的(应用 ID、密钥没改时)
    QString cloudSecret(QString *error) const;

    RemoteConnectionStore *m_store;
    RemoteConnection m_connection;
    QString m_savedId;
    QStackedWidget *m_pages;
    QLineEdit *m_name;
    QLineEdit *m_url;
    QLineEdit *m_user;
    QLineEdit *m_password;
    QLineEdit *m_clientId;
    QLineEdit *m_clientSecret;
    QPushButton *m_login;
    QFormLayout *m_form = nullptr;
    QString m_newCredentials;  // 这次登录拿到的(OAuthCredentials::toString)
    QPointer<OAuthLogin> m_oauth;
    QLabel *m_kindTitle;
    QLabel *m_kindHint;
    QLabel *m_result;
    QPushButton *m_test;
    QPushButton *m_back;
    QPointer<RemoteFs> m_testFs;
};

// 文件区的「在线位置」窗口：左边是连接，右边浏览所选连接的文件夹；
// 选中文件「添加到文件区」：下载到本机缓存，文件区里记下在线来源，以后可以「从在线位置更新」
class RemoteBrowserDialog : public QDialog
{
    Q_OBJECT

public:
    // folder：添加的文件放进文件区的哪个文件夹(空的是未分类)
    RemoteBrowserDialog(RemoteConnectionStore *connections, FileStore *files, const QString &folder,
                        QWidget *parent = nullptr);

    // 「添加文件夹」交给谁读：文件区给一个在后台读的(关掉窗口也接着读)；没给就由窗口自己读
    void setFolderSyncStarter(std::function<RemoteFolderSync *(const QString &folder)> starter)
    {
        m_folderSyncStarter = std::move(starter);
    }

    // 把本机文件上传到当前浏览的在线文件夹(「上传文件…」按钮选好文件后调用)
    void uploadFiles(const QStringList &files);

private:
    void uploadNext();
    void finishUpload();
    void reloadConnections(const QString &select = QString());
    void openConnection(const QString &id);
    void navigate(const QString &path);
    void showItems(const QString &path, const QList<RemoteItem> &items, const QString &error);
    void addConnection();
    void editConnection();
    void removeConnection();
    void addSelected();
    void addOnline();
    void addFolder();
    void downloadNext();
    void updateButtons();

    RemoteConnectionStore *m_connections;
    FileStore *m_files;
    QString m_folder;
    QListWidget *m_connectionList;
    QPushButton *m_editConnection;
    QPushButton *m_removeConnection;
    QPushButton *m_up;
    QPushButton *m_refresh;
    QLabel *m_path;
    QListWidget *m_items;
    QLabel *m_status;
    QPushButton *m_add;
    QPushButton *m_upload;
    QPushButton *m_addOnline;
    QPushButton *m_addFolder = nullptr;
    QPointer<RemoteFolderSync> m_folderSync;  // 「添加文件夹」读取中
    std::function<RemoteFolderSync *(const QString &folder)> m_folderSyncStarter;
    QPointer<RemoteFs> m_fs;
    QPointer<RemoteFs> m_downloader;  // 「添加到文件区」下载中
    QString m_connectionId;
    QString m_cwd;
    bool m_listed = false;  // 当前文件夹列出来了(列不出来就不能往里上传)
    // 「添加到文件区」排队下载：一个接一个
    QList<RemoteRef> m_queue;
    int m_queueTotal = 0;
    int m_added = 0;
    QStringList m_failed;
    // 上传排队
    QPointer<RemoteFs> m_uploader;
    QStringList m_uploadQueue;
    QString m_uploadDir;
    int m_uploadTotal = 0;
    int m_uploaded = 0;
    QStringList m_uploadFailed;
};
