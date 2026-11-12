#pragma once
#include <QObject>
#include <QCryptographicHash>
#include <QSaveFile>
#include <QTemporaryDir>
#include <memory>
#include "comm/updatechecker.h"
class QNetworkAccessManager;
class QNetworkReply;

// 下载过程可取消；校验通过后才允许启动安装助手。
class AppUpdater : public QObject
{
    Q_OBJECT
public:
    explicit AppUpdater(QObject *parent = nullptr, QNetworkAccessManager *network = nullptr);
    ~AppUpdater() override;
    static QString platform();
    static QString installationTarget(QString *error);
    void download(const UpdateAsset &asset);
    void cancel();
    bool install(QString *error);
signals:
    void progress(qint64 received, qint64 total);
    void ready();
    void failed(const QString &error);
private:
    QNetworkAccessManager *m_network;
    QNetworkReply *m_reply = nullptr;
    std::unique_ptr<QTemporaryDir> m_work;
    std::unique_ptr<QSaveFile> m_file;
    QCryptographicHash m_hash{QCryptographicHash::Sha256};
    UpdateAsset m_asset;
    qint64 m_received = 0;
    QString m_writeError;
    QString m_package;
    bool m_ready = false;
};
