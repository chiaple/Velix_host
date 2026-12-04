#include "ui/webviewhost.h"

#include <QLabel>
#include <QVBoxLayout>

#include "data/appplugin.h"

struct WebViewHost::Impl
{
    QLabel *notice = nullptr;
    QUrl url;
};

WebViewHost::WebViewHost(QWidget *parent, const QString &, bool)
    : QWidget(parent)
    , m_impl(new Impl)
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 12, 12, 12);
    m_impl->notice = new QLabel(
        tr("当前平台暂不支持网页控件(macOS、Windows 已支持)。"),
        this);
    m_impl->notice->setWordWrap(true);
    m_impl->notice->setAlignment(Qt::AlignCenter);
    m_impl->notice->setProperty("role", "note");
    layout->addWidget(m_impl->notice);
}

WebViewHost::~WebViewHost()
{
    delete m_impl;
    m_impl = nullptr;
}

bool WebViewHost::isSupported()
{
    return false;
}

bool WebViewHost::setNativeViewOpacity(QWidget *, double)
{
    return false;
}

void WebViewHost::setNetworkAllowed(bool allowed)
{
    m_networkAllowed = allowed;
}

void WebViewHost::setAllowedDomains(const QStringList &domains)
{
    m_allowedDomains = domains;
}

bool WebViewHost::isHostPermitted(const QString &host) const
{
    return AppPlugin::isHostAllowed(host, m_allowedDomains);
}

void WebViewHost::setCustomUserAgent(const QString &)
{
}

void WebViewHost::setLocalAssetRoot(const QString &rootDir, const QString &hostId)
{
    m_localAssetRoot = rootDir.trimmed();
    m_localHostId = hostId.trimmed();
}

void WebViewHost::setEntryHtmlOverride(const QString &entryRelPath, const QString &html)
{
    m_entryOverridePath = entryRelPath.trimmed();
    m_entryOverrideHtml = html;
}

void WebViewHost::loadLocalEntry(const QString &entryRelPath, const QString &)
{
    ++m_localLoadSeq;
    QUrl url;
    url.setScheme(QStringLiteral("velix-tile"));
    url.setHost(m_localHostId.isEmpty() ? QStringLiteral("local") : m_localHostId);
    url.setPath(QLatin1Char('/') + entryRelPath.trimmed());
    if (m_impl)
        m_impl->url = url;
}

bool WebViewHost::resolveLocalAsset(const QUrl &, QByteArray *, QString *, int *statusCode) const
{
    if (statusCode)
        *statusCode = 404;
    return false;
}

void WebViewHost::setStreamFileResolver(std::function<QString(const QString &)> resolver)
{
    m_streamFileResolver = std::move(resolver);
}

QString WebViewHost::resolveStreamFile(const QString &key) const
{
    return m_streamFileResolver ? m_streamFileResolver(key) : QString();
}

void WebViewHost::setHtml(const QString &, const QUrl &baseUrl, const QString &)
{
    if (m_impl)
        m_impl->url = baseUrl;
}

void WebViewHost::loadUrl(const QUrl &url, const QString &)
{
    if (m_impl)
        m_impl->url = url;
}

void WebViewHost::evaluateJavaScript(const QString &)
{
}

void WebViewHost::goBack()
{
}

void WebViewHost::goForward()
{
}

void WebViewHost::reload()
{
}

void WebViewHost::stopLoading()
{
}

void WebViewHost::clearSandboxData()
{
}

QUrl WebViewHost::currentUrl() const
{
    return m_impl ? m_impl->url : QUrl();
}
