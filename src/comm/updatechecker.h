#pragma once

#include <QList>
#include <QMetaType>
#include <QObject>
#include <QString>
#include <QUrl>

class QNetworkAccessManager;
class QNetworkReply;

// 检查更新：问发布的地方"最新版本是哪个"，跟自己的版本比。只负责查和比，不下载、不安装，
// 有新版本由界面提示；AppUpdater 负责下载和安装。
//
// 先查自己的下载网站(打包发布时传上去的 download/latest.json，国内也快)，
// 查不到再查 GitHub 上公开发布仓库的最新 Release
struct UpdateAsset
{
    QString name;
    QUrl url;
    qint64 size = 0;
    QByteArray sha256;
};

struct ReleaseInfo
{
    QString version;  // "v0.3.0"
    QString date;     // 发布时间，原样显示
    QString notes;    // 更新说明(Markdown 原文)，可能是空的
    QList<UpdateAsset> assets;
    QUrl page;        // 下载页面
};
// 让 Qt 认识这个类型：信号里传它、测试用 QSignalSpy 记下来都需要(QVariant 才装得下它)
Q_DECLARE_METATYPE(ReleaseInfo)

class UpdateChecker : public QObject
{
    Q_OBJECT

public:
    explicit UpdateChecker(QObject *parent = nullptr);

    // 比版本号："v0.10.0" 比 "0.9.3" 新。前面的 v 不管，按点分开逐段比数字，缺的段算 0。
    // a 新返回正数，一样返回 0，b 新返回负数
    static int compareVersions(const QString &a, const QString &b);
    // 解析下载网站的 latest.json / GitHub 的 Release 接口返回的 JSON。格式不对返回 false
    static bool parseLatestJson(const QByteArray &data, ReleaseInfo *out);
    static bool parseGitHubJson(const QByteArray &data, ReleaseInfo *out);

    // 按顺序试的地址：默认是下载网站的 latest.json、GitHub 的 Release 接口。两种格式都认(看有没有 tag_name)。
    // 测试时换成本机的假服务器
    void setSources(const QList<QUrl> &sources) { m_sources = sources; }

    // 官网地址：界面左上角的 VELIX 点开、查更新失败时提示用
    static QUrl website();
    static UpdateAsset packageFor(const ReleaseInfo &release, const QString &platform);

    // 开始查。结果用下面三个信号之一告诉你，查的时候界面不会卡
    void check(const QString &currentVersion);
    bool isChecking() const { return m_reply != nullptr; }

signals:
    void newVersion(const ReleaseInfo &release);
    void upToDate(const QString &latestVersion);
    void failed(const QString &error);

private:
    void fetch(int source);
    void finish(QNetworkReply *reply, int source);

    QNetworkAccessManager *m_network;
    QList<QUrl> m_sources;
    QNetworkReply *m_reply = nullptr;
    QString m_current;
    QString m_firstError;
};
