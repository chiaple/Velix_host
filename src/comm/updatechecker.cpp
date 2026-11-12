#include "comm/updatechecker.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QRegularExpression>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QStringList>

namespace {

const QUrl kWebsite(QStringLiteral("https://velixhost.chiaple.xyz/"));
constexpr int kTimeoutMs = 8000;  // 网不好时最多等这么久，再换下一个地方

} // namespace

UpdateChecker::UpdateChecker(QObject *parent)
    : QObject(parent)
    , m_network(new QNetworkAccessManager(this))
    , m_sources({QUrl(QStringLiteral("https://velixhost.chiaple.xyz/download/latest.json")),   // 自己的下载网站
                 QUrl(QStringLiteral("https://api.github.com/repos/chiaple/Velix-releases/releases/latest"))})  // GitHub
{
}

QUrl UpdateChecker::website()
{
    return kWebsite;
}

int UpdateChecker::compareVersions(const QString &a, const QString &b)
{
    auto parts = [](QString text) {
        if (text.startsWith(QLatin1Char('v'), Qt::CaseInsensitive))
            text.remove(0, 1);
        QList<int> numbers;
        for (const QString &part : text.split(QLatin1Char('.')))
            numbers.append(part.toInt());  // "0-beta" 这种转不成数字的算 0
        return numbers;
    };
    const QList<int> left = parts(a);
    const QList<int> right = parts(b);
    for (qsizetype i = 0; i < qMax(left.size(), right.size()); ++i) {
        const int l = left.value(i, 0);
        const int r = right.value(i, 0);
        if (l != r)
            return l < r ? -1 : 1;
    }
    return 0;
}

bool UpdateChecker::parseLatestJson(const QByteArray &data, ReleaseInfo *out)
{
    // 打包发布时生成的：{"version": "v0.2.0", "date": "...", "notes": "...", "github": "..."}
    const QJsonObject json = QJsonDocument::fromJson(data).object();
    const QString version = json.value("version").toString();
    if (!version.startsWith(QLatin1Char('v')))
        return false;
    *out = {};
    out->version = version;
    out->date = json.value("date").toString().left(10);  // 只要日期，不要几点几分
    out->notes = json.value("notes").toString();
    out->page = kWebsite;
    const QString path = json.value("path").toString();
    if (path == version + QLatin1Char('/')) {
        for (const auto &entry : json.value("files").toArray()) {
            const auto file = entry.toObject();
            const QString name = file.value("name").toString();
            if (!QRegularExpression(QStringLiteral("^Velix-[A-Za-z0-9._-]+\\.(dmg|zip)$")).match(name).hasMatch()) continue;
            out->assets.append({name, QUrl(QStringLiteral("https://velixhost.chiaple.xyz/download/") + path + name),
                                file.value("size").toInteger(), file.value("sha256").toString().toLatin1()});
        }
    }
    return true;
}

bool UpdateChecker::parseGitHubJson(const QByteArray &data, ReleaseInfo *out)
{
    // GitHub 的接口：{"tag_name": "v0.2.0", "published_at": "...", "body": "更新说明", "html_url": "..."}
    const QJsonObject json = QJsonDocument::fromJson(data).object();
    const QString version = json.value("tag_name").toString();
    if (!version.startsWith(QLatin1Char('v')))
        return false;
    *out = {};
    out->version = version;
    out->date = json.value("published_at").toString().left(10);
    out->notes = json.value("body").toString();
    out->page = QUrl(json.value("html_url").toString());
    for (const auto &entry : json.value("assets").toArray()) {
        const auto file = entry.toObject();
        QString digest = file.value("digest").toString();
        if (digest.startsWith(QLatin1String("sha256:"))) digest.remove(0, 7);
        else digest.clear();
        out->assets.append({file.value("name").toString(), QUrl(file.value("browser_download_url").toString()),
                            file.value("size").toInteger(), digest.toLatin1()});
    }
    return true;
}

void UpdateChecker::check(const QString &currentVersion)
{
    if (m_reply)
        return;  // 正在查，不重复查
    m_current = currentVersion;
    m_firstError.clear();
    fetch(0);
}

void UpdateChecker::fetch(int source)
{
    QNetworkRequest request(m_sources.at(source));
    request.setTransferTimeout(kTimeoutMs);
    // GitHub 的接口要求带 User-Agent；不要缓存，拿到的一定是最新的
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Velix/%1").arg(m_current));
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    m_reply = m_network->get(request);
    // 网络请求是异步的：get() 马上返回，数据到了 finished 才发。等的时候界面照常响应
    connect(m_reply, &QNetworkReply::finished, this, [this, source, reply = m_reply] { finish(reply, source); });
}

void UpdateChecker::finish(QNetworkReply *reply, int source)
{
    reply->deleteLater();
    m_reply = nullptr;

    ReleaseInfo release;
    bool ok = false;
    if (reply->error() == QNetworkReply::NoError) {
        const QByteArray data = reply->readAll();
        ok = data.contains("\"tag_name\"") ? parseGitHubJson(data, &release) : parseLatestJson(data, &release);
    }
    if (!ok) {
        const QString error = reply->error() != QNetworkReply::NoError ? reply->errorString()
                                                                       : tr("返回的内容看不懂");
        if (m_firstError.isEmpty())
            m_firstError = error;
        if (source + 1 < m_sources.size()) {
            fetch(source + 1);  // 这个地方不行，换下一个
            return;
        }
        emit failed(tr("连不上更新服务器(%1)").arg(m_firstError));
        return;
    }
    if (compareVersions(release.version, m_current) > 0)
        emit newVersion(release);
    else
        emit upToDate(release.version);
}

UpdateAsset UpdateChecker::packageFor(const ReleaseInfo &release, const QString &platform)
{
    const QString suffix = platform == QLatin1String("macos") ? QStringLiteral("-macOS.dmg")
                         : platform == QLatin1String("windows") ? QStringLiteral("-Windows.zip") : QString();
    if (suffix.isEmpty()) return {};
    for (const auto &asset : release.assets) {
        if (asset.name == QStringLiteral("Velix-") + release.version.mid(1) + suffix
            && asset.url.scheme() == QLatin1String("https") && asset.size > 0
            && QRegularExpression(QStringLiteral("^[0-9a-fA-F]{64}$")).match(QString::fromLatin1(asset.sha256)).hasMatch())
            return asset;
    }
    return {};
}
