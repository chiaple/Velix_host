#include "ui/apppluginhost.h"

#include "data/extensionpages.h"

#include <QDesktopServices>
#include <QDir>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include <cmath>

#include "data/channelstore.h"
#include "data/tileextension.h"
#include "ui/customtile.h"
#include "ui/theme.h"
#include "ui/webviewhost.h"

AppPluginHostWidget::AppPluginHostWidget(const AppPlugin &plugin,
                                         AppPluginStore *store,
                                         ChannelStore *channels,
                                         QWidget *parent)
    : QWidget(parent)
    , m_plugin(plugin)
    , m_store(store)
    , m_channels(channels)
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // ---- 网页应用极简导航栏 ----
    m_navBar = new QWidget(this);
    auto *navLayout = new QHBoxLayout(m_navBar);
    navLayout->setContentsMargins(6, 4, 6, 4);
    navLayout->setSpacing(4);

    auto makeNavBtn = [&](const QString &text, const QString &tip) {
        auto *btn = new QToolButton(m_navBar);
        btn->setAutoRaise(true);
        btn->setText(text);
        btn->setToolTip(tip);
        return btn;
    };

    auto *backBtn = makeNavBtn(QStringLiteral("←"), tr("后退"));
    auto *fwdBtn = makeNavBtn(QStringLiteral("→"), tr("前进"));
    auto *reloadBtn = makeNavBtn(QStringLiteral("↻"), tr("刷新"));

    m_urlEdit = new QLineEdit(m_navBar);
    m_urlEdit->setPlaceholderText(tr("输入网址并按 Enter 访问…"));
    m_urlEdit->setClearButtonEnabled(true);

    m_uaBtn = makeNavBtn(QString(), QString());
    updateUaButtonUi();

    auto *moreBtn = makeNavBtn(QStringLiteral("⋯"), tr("沙盒与插件选项"));
    moreBtn->setPopupMode(QToolButton::InstantPopup);
    auto *moreMenu = new QMenu(moreBtn);
    moreMenu->addAction(tr("在系统浏览器中打开"), this, [this] {
        const QUrl cur = m_web ? m_web->currentUrl() : QUrl();
        const QUrl target = cur.isValid() && !cur.isEmpty() ? cur : QUrl(m_plugin.url);
        if (target.isValid())
            QDesktopServices::openUrl(target);
    });
    moreMenu->addAction(tr("清除沙盒 Cookie 与缓存"), this, [this] {
        if (!m_web)
            return;
        m_web->clearSandboxData();
        m_web->reload();
        QMessageBox::information(this, tr("已清理"),
                                 tr("已清除「%1」的独立沙盒登录态与缓存。").arg(m_plugin.name));
    });
    moreMenu->addSeparator();
    moreMenu->addAction(tr("打开插件市场 / 管理插件…"), this, &AppPluginHostWidget::openMarketplaceRequested);
    moreBtn->setMenu(moreMenu);

    navLayout->addWidget(backBtn);
    navLayout->addWidget(fwdBtn);
    navLayout->addWidget(reloadBtn);
    navLayout->addWidget(m_urlEdit, 1);
    navLayout->addWidget(m_uaBtn);
    navLayout->addWidget(moreBtn);

    const bool persist = m_plugin.persistentSession && hasPermission(QStringLiteral("session:persist"));
    m_web = new WebViewHost(this, QStringLiteral("app-plugin:") + m_plugin.id, persist);

    root->addWidget(m_navBar);
    root->addWidget(m_web, 1);

    m_navBar->setVisible(m_plugin.showNavBar);

    connect(backBtn, &QToolButton::clicked, m_web, &WebViewHost::goBack);
    connect(fwdBtn, &QToolButton::clicked, m_web, &WebViewHost::goForward);
    connect(reloadBtn, &QToolButton::clicked, m_web, &WebViewHost::reload);

    connect(m_urlEdit, &QLineEdit::returnPressed, this, [this] {
        if (!hasPermission(QStringLiteral("network"))) {
            QMessageBox::warning(this, tr("无联网权限"), tr("该插件未声明 network 权限，无法打开外部网址。"));
            return;
        }
        const QUrl target = QUrl::fromUserInput(m_urlEdit->text().trimmed());
        if (target.isValid())
            m_web->loadUrl(target);
    });

    connect(m_uaBtn, &QToolButton::clicked, this, [this] {
        m_plugin.userAgent = (m_plugin.userAgent == QLatin1String("desktop"))
                                 ? QStringLiteral("mobile")
                                 : QStringLiteral("desktop");
        updateUaButtonUi();
        m_web->setCustomUserAgent(m_plugin.userAgent);
        m_web->reload();
        if (m_store && m_store->isInstalled(m_plugin.id))
            m_store->installOrUpdate(m_plugin);
    });

    connect(m_web, &WebViewHost::urlChanged, this, [this](const QUrl &url) {
        if (m_urlEdit && !m_urlEdit->hasFocus() && url.isValid())
            m_urlEdit->setText(url.toString());
    });
    connect(m_web, &WebViewHost::bridgeMessageReceived, this, &AppPluginHostWidget::onBridgeMessage);
    connect(m_web, &WebViewHost::pageLoaded, this, [this] {
        m_pageLoaded = true;
        if (!m_plugin.isWebApp()) {
            pushTheme();
            pushChannelsIfChanged(true);
        }
    });
    connect(Theme::notifier(), &Theme::Notifier::changed, this, &AppPluginHostWidget::pushTheme);
    connect(ExtensionPages::hub(), &ExtensionPages::Hub::messageToPage, this,
            [this](const QString &id, const QJsonValue &data) {
                if (id == m_plugin.id && m_pageLoaded)
                    m_web->evaluateJavaScript(CustomTile::buildDispatchScript(QStringLiteral("extension.message"), data));
            });

    m_channelTimer = new QTimer(this);
    m_channelTimer->setInterval(50);
    connect(m_channelTimer, &QTimer::timeout, this, [this] { pushChannelsIfChanged(false); });

    loadCurrentPlugin();
}

bool AppPluginHostWidget::hasPermission(const QString &perm) const
{
    return m_plugin.permissions.contains(perm);
}

void AppPluginHostWidget::updateUaButtonUi()
{
    if (!m_uaBtn)
        return;
    const bool isDesktop = (m_plugin.userAgent == QLatin1String("desktop"));
    m_uaBtn->setText(isDesktop ? QStringLiteral("🖥") : QStringLiteral("📱"));
    m_uaBtn->setToolTip(isDesktop ? tr("当前：桌面端视图（点击切换移动端）") : tr("当前：移动端视图（点击切换桌面端）"));
}

void AppPluginHostWidget::reloadPlugin(const AppPlugin &plugin)
{
    m_plugin = plugin;
    m_navBar->setVisible(m_plugin.showNavBar);
    updateUaButtonUi();
    loadCurrentPlugin();
}

QString AppPluginHostWidget::buildLocalBootstrap() const
{
    TileExtension bridgeExt;
    bridgeExt.id = m_plugin.id;
    bridgeExt.name = m_plugin.name;
    bridgeExt.permissions = m_plugin.permissions;

    const QJsonObject colors = CustomTile::snapshotThemeColors();
    const QJsonArray channels = hasPermission(QStringLiteral("channels:read"))
                                    ? CustomTile::snapshotChannels(m_channels)
                                    : QJsonArray();
    const QJsonObject state = hasPermission(QStringLiteral("storage")) ? m_state : QJsonObject();
    return CustomTile::buildBootstrapScript(bridgeExt, colors, Theme::isDark(), state, channels);
}

void AppPluginHostWidget::loadCurrentPlugin()
{
    m_pageLoaded = false;
    if (m_store && hasPermission(QStringLiteral("storage")))
        m_state = m_store->loadPluginState(m_plugin.id);
    else
        m_state = QJsonObject();

    m_web->setNetworkAllowed(hasPermission(QStringLiteral("network")));
    m_web->setAllowedDomains(m_plugin.allowedDomains);
    m_web->setCustomUserAgent(m_plugin.userAgent);

    if (m_plugin.isWebApp()) {
        m_channelTimer->stop();
        const QUrl url(m_plugin.url);
        if (m_urlEdit)
            m_urlEdit->setText(url.toString());
        // 第三方网页默认彻底隔离硬件桥接；仅在显式授予硬件权限时才注入受限 SDK
        const QString bootstrap = (hasPermission(QStringLiteral("channels:read"))
                                   || hasPermission(QStringLiteral("device:send")))
                                      ? buildLocalBootstrap()
                                      : QString();
        m_web->loadUrl(url, bootstrap);
    } else {
        if (hasPermission(QStringLiteral("channels:read")))
            m_channelTimer->start();
        else
            m_channelTimer->stop();
        if (!m_plugin.dirPath.isEmpty()) {
            m_web->setLocalAssetRoot(m_plugin.dirPath, m_plugin.id);
            m_web->setEntryHtmlOverride(m_plugin.entry, m_plugin.html);
            m_web->loadLocalEntry(m_plugin.entry, buildLocalBootstrap());
        } else {
            m_web->setLocalAssetRoot(QString(), QString());
            m_web->setEntryHtmlOverride(QString(), QString());
            m_web->setHtml(m_plugin.html, QUrl(), buildLocalBootstrap());
        }
    }
    emit ExtensionPages::hub()->pageOpened(m_plugin.id);  // 扩展提供的面板：启动扩展
}

void AppPluginHostWidget::pushChannelsIfChanged(bool force)
{
    if (!m_pageLoaded || !m_channels || !hasPermission(QStringLiteral("channels:read")))
        return;
    const int n = m_channels->count();
    bool changed = force || (n != m_lastChannelCount);
    if (!changed) {
        for (int i = 0; i < n; ++i) {
            const double v = double(m_channels->latestValue(i));
            const double prev = m_lastValues.at(i);
            if ((std::isnan(v) != std::isnan(prev)) || (std::isfinite(v) && v != prev)) {
                changed = true;
                break;
            }
        }
    }
    if (!changed)
        return;

    m_lastChannelCount = n;
    m_lastValues.resize(n);
    for (int i = 0; i < n; ++i)
        m_lastValues[i] = double(m_channels->latestValue(i));

    m_web->evaluateJavaScript(
        CustomTile::buildDispatchScript(QStringLiteral("channels"), CustomTile::snapshotChannels(m_channels)));
}

void AppPluginHostWidget::pushTheme()
{
    if (!m_pageLoaded || m_plugin.isWebApp())
        return;
    const QJsonObject colors = CustomTile::snapshotThemeColors();
    const bool dark = Theme::isDark();
    m_web->evaluateJavaScript(CustomTile::buildCssVarsScript(colors, dark));
    const QJsonObject payload{
        {QStringLiteral("dark"), dark},
        {QStringLiteral("colors"), hasPermission(QStringLiteral("theme:read")) ? colors : QJsonObject()},
    };
    m_web->evaluateJavaScript(CustomTile::buildDispatchScript(QStringLiteral("theme"), payload));
}

void AppPluginHostWidget::onBridgeMessage(const QJsonObject &message)
{
    const QString type = message.value(QStringLiteral("type")).toString();
    const QString reqId = message.value(QStringLiteral("reqId")).toString();

    if (type == QLatin1String("extension.postMessage")) {
        emit ExtensionPages::hub()->messageFromPage(m_plugin.id, message.value(QStringLiteral("data")));
        return;
    }
    if (type == QLatin1String("channels.history")) {
        if (!hasPermission(QStringLiteral("channels:read"))) {
            if (!reqId.isEmpty())
                m_web->evaluateJavaScript(CustomTile::buildResolveScript(reqId, {}, QStringLiteral("missing channels:read")));
            return;
        }
        int idx = -1;
        QString chName, chUnit;
        const QJsonArray vals = CustomTile::snapshotChannelHistory(
            m_channels,
            message.value(QStringLiteral("channel")),
            message.value(QStringLiteral("maxPoints")).toInt(200),
            &idx, &chName, &chUnit);
        if (!reqId.isEmpty()) {
            m_web->evaluateJavaScript(CustomTile::buildResolveScript(reqId, QJsonObject{
                {QStringLiteral("index"), idx},
                {QStringLiteral("name"), chName},
                {QStringLiteral("unit"), chUnit},
                {QStringLiteral("values"), vals},
            }));
        }
    } else if (type == QLatin1String("device.send")) {
        if (!hasPermission(QStringLiteral("device:send")))
            return;
        const QString data = message.value(QStringLiteral("data")).toString();
        const bool isHex = message.value(QStringLiteral("hex")).toBool(false);
        const QByteArray bytes = isHex ? QByteArray::fromHex(data.toLatin1()) : data.toUtf8();
        if (!bytes.isEmpty())
            emit commandRequested(bytes);
    } else if (type == QLatin1String("storage.set")) {
        if (!hasPermission(QStringLiteral("storage")) || !m_store)
            return;
        const QString key = message.value(QStringLiteral("key")).toString();
        if (!key.isEmpty()) {
            m_state.insert(key, message.value(QStringLiteral("value")));
            m_store->savePluginState(m_plugin.id, m_state);
        }
    } else if (type == QLatin1String("storage.setAll")) {
        if (!hasPermission(QStringLiteral("storage")) || !m_store)
            return;
        m_state = message.value(QStringLiteral("settings")).toObject();
        m_store->savePluginState(m_plugin.id, m_state);
    }
}
