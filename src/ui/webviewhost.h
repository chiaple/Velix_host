#pragma once

#include <QJsonObject>
#include <QStringList>
#include <QUrl>
#include <QWidget>

#include <functional>

// 轻量原生 WebView 宿主控件：
// - macOS 上直接内嵌系统 WKWebView（免捆绑 Chromium，极轻且启动迅速）
// - 支持传入 sandboxPartition 与 persistentSession 构造完全隔离的插件沙盒数据仓
// - 支持通过 window.webkit.messageHandlers.velixBridge 与 JS 双向通信
// - 按扩展权限开关与域名白名单决定是否放行外部网络导航
class WebViewHost : public QWidget
{
    Q_OBJECT

public:
    explicit WebViewHost(QWidget *parent = nullptr,
                         const QString &sandboxPartition = QString(),
                         bool persistentSession = false);
    ~WebViewHost() override;

    void setNetworkAllowed(bool allowed);
    void setAllowedDomains(const QStringList &domains);
    bool isHostPermitted(const QString &host) const;
    void setCustomUserAgent(const QString &ua);

    // 自定义多文件本地协议 velix-tile://<host>/<relPath>（支持 ES Module、相对 JS/CSS/WASM/图片资源加载）
    void setLocalAssetRoot(const QString &rootDir, const QString &hostId = QString());
    void setEntryHtmlOverride(const QString &entryRelPath, const QString &html);
    void loadLocalEntry(const QString &entryRelPath, const QString &bootstrapScript = QString());
    bool resolveLocalAsset(const QUrl &url, QByteArray *body, QString *mimeType, int *statusCode) const;
    void setStreamFileResolver(std::function<QString(const QString &key)> resolver);
    QString resolveStreamFile(const QString &key) const;

    void setHtml(const QString &html, const QUrl &baseUrl = QUrl(), const QString &bootstrapScript = QString());
    void loadUrl(const QUrl &url, const QString &bootstrapScript = QString());
    void evaluateJavaScript(const QString &script);

    void goBack();
    void goForward();
    void reload();
    void stopLoading();
    void clearSandboxData();
    QUrl currentUrl() const;

    static bool isSupported();
    // 叠在网页上的原生小部件(控件的名称、✕、缩放把手)的整体透明度 0 ~ 1，淡入淡出用。
    // Qt 的透明度效果对原生视图不起作用，直接设系统视图的：macOS 是 NSView 的 alphaValue，
    // Windows 是分层子窗口的透明度。做不到的平台什么都不做，返回 false
    static bool setNativeViewOpacity(QWidget *widget, double opacity);

signals:
    void bridgeMessageReceived(const QJsonObject &message);
    void pageLoaded();
    void urlChanged(const QUrl &url);
    void titleChanged(const QString &title);

private:
    struct Impl;
    Impl *m_impl = nullptr;
    bool m_networkAllowed = false;
    QStringList m_allowedDomains;
    QString m_localAssetRoot;
    QString m_localHostId;
    QString m_entryOverridePath;
    QString m_entryOverrideHtml;
    std::function<QString(const QString &)> m_streamFileResolver;
    quint64 m_localLoadSeq = 0;

    // Windows(WebView2)版内部用：参数是 COM 对象指针，头文件里不引 WebView2.h
    void setupWebView(void *controller);
    void serveVirtualRequest(void *args);
    void showFailure(const QString &message);
};
