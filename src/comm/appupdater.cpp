#include "comm/appupdater.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QStandardPaths>
#include <QSysInfo>
#include <QRegularExpression>

AppUpdater::AppUpdater(QObject *parent, QNetworkAccessManager *network)
    : QObject(parent), m_network(network ? network : new QNetworkAccessManager(this)) {}
AppUpdater::~AppUpdater() { cancel(); }

QString AppUpdater::platform()
{
    const QString type = QSysInfo::productType();
    return type == QLatin1String("osx") ? QStringLiteral("macos")
         : type == QLatin1String("windows") ? type : QString();
}

QString AppUpdater::installationTarget(QString *error)
{
    QDir dir(QCoreApplication::applicationDirPath());
    if (platform() == QLatin1String("macos")) {
        dir.cdUp();
        dir.cdUp();
        if (!dir.dirName().endsWith(QLatin1String(".app"))
            || !dir.exists(QStringLiteral("Contents/Frameworks"))) {
            *error = tr("请在已安装的发布版中更新；开发构建不支持自动替换。");
            return {};
        }
    } else if (platform() != QLatin1String("windows") || !dir.exists(QStringLiteral("Qt6Core.dll"))) {
        *error = tr("当前平台或开发构建不支持自动安装。");
        return {};
    }
    const QString target = dir.canonicalPath();
    if (target.isEmpty() || dir.isRoot() || !QFileInfo(target).isWritable() || !QFileInfo(dir.absoluteFilePath(QStringLiteral(".."))).isWritable()) {
        *error = tr("应用所在目录没有写入权限，请移动到有写入权限的位置或手动安装。");
        return {};
    }
    return target;
}

void AppUpdater::download(const UpdateAsset &asset)
{
    if (m_reply) return;
    m_ready = false;
    m_asset = asset;
    if (asset.url.scheme() != QLatin1String("https") || asset.size <= 0
        || asset.name != QFileInfo(asset.name).fileName()
        || !QRegularExpression(QStringLiteral("^[0-9a-fA-F]{64}$")).match(QString::fromLatin1(asset.sha256)).hasMatch()) {
        emit failed(tr("更新包信息不完整，不能自动更新。"));
        return;
    }
    const QString cache = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + QStringLiteral("/updates");
    QDir().mkpath(cache);
    m_file.reset();
    m_work.reset();
    m_work = std::make_unique<QTemporaryDir>(cache + QStringLiteral("/update-XXXXXX"));
    if (!m_work->isValid()) { emit failed(tr("无法创建更新缓存目录")); return; }
    m_package = m_work->filePath(asset.name);
    m_file = std::make_unique<QSaveFile>(m_package);
    if (!m_file->open(QIODevice::WriteOnly)) { emit failed(m_file->errorString()); return; }
    m_hash.reset();
    m_received = 0;
    m_writeError.clear();
    QNetworkRequest request(asset.url);
    request.setTransferTimeout(30000);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    m_reply = m_network->get(request);
    auto drain = [this] {
        const QByteArray bytes = m_reply->readAll();
        m_received += bytes.size();
        if (m_received > m_asset.size || m_file->write(bytes) != bytes.size()) {
            m_writeError = tr("下载大小不符或磁盘写入失败");
            if (!m_reply->isFinished()) m_reply->abort();
            return;
        }
        m_hash.addData(bytes);
    };
    connect(m_reply, &QNetworkReply::readyRead, this, drain);
    connect(m_reply, &QNetworkReply::downloadProgress, this, &AppUpdater::progress);
    connect(m_reply, &QNetworkReply::finished, this, [this, drain] {
        if (m_reply->error() == QNetworkReply::NoError) drain();
        auto *reply = m_reply;
        m_reply = nullptr;
        reply->deleteLater();
        QString error = m_writeError;
        if (error.isEmpty() && reply->error() != QNetworkReply::NoError) error = reply->errorString();
        if (error.isEmpty() && (m_received != m_asset.size || m_hash.result().toHex() != m_asset.sha256.toLower()))
            error = tr("更新包校验失败，请重试。");
        if (error.isEmpty() && !m_file->commit()) error = m_file->errorString();
        if (!error.isEmpty()) { m_file->cancelWriting(); emit failed(error); return; }
        m_ready = true;
        emit ready();
    });
}

void AppUpdater::cancel()
{
    if (!m_reply) return;
    auto *reply = m_reply;
    m_reply = nullptr;
    disconnect(reply, nullptr, this, nullptr);
    reply->abort();
    reply->deleteLater();
    if (m_file) m_file->cancelWriting();
}

bool AppUpdater::install(QString *error)
{
#if !QT_CONFIG(process)
    if (error) *error = tr("网页版不支持本地安装更新");
    return false;
#else
    if (!m_ready) { *error = tr("更新包尚未校验完成"); return false; }
    const QString target = installationTarget(error);
    if (target.isEmpty()) return false;
    const bool mac = platform() == QLatin1String("macos");
    const QString scriptName = mac ? QStringLiteral("install-macos.sh") : QStringLiteral("install-windows.ps1");
    const QString script = m_work->filePath(scriptName);
    if (!QFile::copy(QStringLiteral(":/updater/") + scriptName, script)) {
        *error = tr("无法准备安装助手"); return false;
    }
    QStringList arguments;
    if (mac) arguments << script;
    else arguments << QStringLiteral("-NoProfile") << QStringLiteral("-ExecutionPolicy") << QStringLiteral("Bypass")
                   << QStringLiteral("-File") << script;
    arguments << m_package << target << QString::number(QCoreApplication::applicationPid()) << m_work->path();
    QProcess helper;
    helper.setProgram(mac ? QStringLiteral("/bin/bash") : QStringLiteral("powershell.exe"));
    helper.setArguments(arguments);
    helper.setWorkingDirectory(m_work->path());
    if (!helper.startDetached()) { *error = tr("安装助手启动失败"); return false; }
    m_work->setAutoRemove(false);
    return true;
#endif
}
