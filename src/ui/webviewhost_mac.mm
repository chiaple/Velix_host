#include "ui/webviewhost.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QPointer>
#include <QRegularExpression>
#include <QVBoxLayout>
#include <QWindow>

#include "data/appplugin.h"
#include "ui/nativeclip.h"
#include "data/tileextension.h"

#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#import <WebKit/WebKit.h>

// 网页外面包两层自己的视图：外层交给 Qt 摆放(跟控件一样大)，里层只露出看得见的那块，
// 网页按外层的位置画在里层里。外层不是原生视图时系统不会帮忙裁剪，工作台滚动后网页会盖到标签栏、状态栏上
@interface VelixFlippedView : NSView
@end

@implementation VelixFlippedView
- (BOOL)isFlipped { return YES; }  // 跟 Qt 一样左上角为原点
- (NSView *)hitTest:(NSPoint)point
{
    NSView *hit = [super hitTest:point];
    return hit == self ? nil : hit;  // 空白处(被裁掉的部分)不接鼠标，让下面的界面收到
}
@end

@interface VelixClipRootView : VelixFlippedView {
@public
    VelixFlippedView *clip;
    WKWebView *web;
    NSRect visiblePart;
    BOOL limited;
}
- (void)relayoutWeb;
@end

@implementation VelixClipRootView
- (void)setFrameSize:(NSSize)size
{
    [super setFrameSize:size];
    [self relayoutWeb];
}
- (void)relayoutWeb
{
    const NSRect bounds = self.bounds;
    const NSRect shown = limited ? NSIntersectionRect(visiblePart, bounds) : bounds;
    clip.frame = shown;
    web.frame = NSMakeRect(-shown.origin.x, -shown.origin.y, bounds.size.width, bounds.size.height);
}
@end

@interface VelixWebBridgeDelegate : NSObject <WKScriptMessageHandler, WKNavigationDelegate, WKUIDelegate>
@property (nonatomic, assign) WebViewHost *owner;
@property (nonatomic, assign) BOOL networkAllowed;
@end

@interface VelixTileSchemeHandler : NSObject <WKURLSchemeHandler>
@property (nonatomic, assign) WebViewHost *owner;
@end

struct WebViewHost::Impl
{
    WKWebView *webView = nil;
    WKUserContentController *controller = nil;
    WKWebsiteDataStore *dataStore = nil;
    VelixWebBridgeDelegate *delegate = nil;
    VelixTileSchemeHandler *schemeHandler = nil;
    QWidget *container = nullptr;
    VelixClipRootView *root = nil;
    NativeClipWatcher *clipWatcher = nullptr;
};

namespace {

const char *kMobileUa =
    "Mozilla/5.0 (iPhone; CPU iPhone OS 17_5 like Mac OS X) AppleWebKit/605.1.15 "
    "(KHTML, like Gecko) Version/17.5 Mobile/15E148 Safari/604.1";
const char *kDesktopUa =
    "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 "
    "(KHTML, like Gecko) Version/17.5 Safari/605.1.15";

QString applyOfflineCsp(const QString &html)
{
    if (html.contains(QStringLiteral("Content-Security-Policy"), Qt::CaseInsensitive))
        return html;
    const QString meta = QStringLiteral(
        "<meta http-equiv=\"Content-Security-Policy\" "
        "content=\"default-src 'self' 'unsafe-inline' 'unsafe-eval' data: blob: file: velix-tile: http://127.0.0.1:*; "
        "media-src 'self' data: blob: file: velix-tile: http://127.0.0.1:*;\">\n");
    static const QRegularExpression headRe(QStringLiteral("<head[^>]*>"),
                                           QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = headRe.match(html);
    if (m.hasMatch()) {
        QString patched = html;
        patched.insert(m.capturedEnd(), QLatin1Char('\n') + meta);
        return patched;
    }
    return meta + html;
}

QString mimeTypeForRelativePath(const QString &relPath)
{
    const QString ext = QFileInfo(relPath).suffix().toLower();
    if (ext == QLatin1String("html") || ext == QLatin1String("htm"))
        return QStringLiteral("text/html; charset=utf-8");
    if (ext == QLatin1String("js") || ext == QLatin1String("mjs"))
        return QStringLiteral("application/javascript; charset=utf-8");
    if (ext == QLatin1String("css"))
        return QStringLiteral("text/css; charset=utf-8");
    if (ext == QLatin1String("json") || ext == QLatin1String("map"))
        return QStringLiteral("application/json; charset=utf-8");
    if (ext == QLatin1String("svg"))
        return QStringLiteral("image/svg+xml");
    if (ext == QLatin1String("png"))
        return QStringLiteral("image/png");
    if (ext == QLatin1String("jpg") || ext == QLatin1String("jpeg"))
        return QStringLiteral("image/jpeg");
    if (ext == QLatin1String("gif"))
        return QStringLiteral("image/gif");
    if (ext == QLatin1String("webp"))
        return QStringLiteral("image/webp");
    if (ext == QLatin1String("ico"))
        return QStringLiteral("image/x-icon");
    if (ext == QLatin1String("wasm"))
        return QStringLiteral("application/wasm");
    if (ext == QLatin1String("woff"))
        return QStringLiteral("font/woff");
    if (ext == QLatin1String("woff2"))
        return QStringLiteral("font/woff2");
    if (ext == QLatin1String("ttf"))
        return QStringLiteral("font/ttf");
    if (ext == QLatin1String("otf"))
        return QStringLiteral("font/otf");
    if (ext == QLatin1String("mp4"))
        return QStringLiteral("video/mp4");
    if (ext == QLatin1String("m4v"))
        return QStringLiteral("video/x-m4v");
    if (ext == QLatin1String("mov"))
        return QStringLiteral("video/quicktime");
    if (ext == QLatin1String("webm"))
        return QStringLiteral("video/webm");
    if (ext == QLatin1String("mkv"))
        return QStringLiteral("video/x-matroska");
    if (ext == QLatin1String("avi"))
        return QStringLiteral("video/x-msvideo");
    if (ext == QLatin1String("ogv"))
        return QStringLiteral("video/ogg");
    if (ext == QLatin1String("m3u8"))
        return QStringLiteral("application/vnd.apple.mpegurl");
    if (ext == QLatin1String("mp3"))
        return QStringLiteral("audio/mpeg");
    if (ext == QLatin1String("wav"))
        return QStringLiteral("audio/wav");
    if (ext == QLatin1String("ogg"))
        return QStringLiteral("audio/ogg");
    if (ext == QLatin1String("m4a"))
        return QStringLiteral("audio/mp4");
    if (ext == QLatin1String("txt") || ext == QLatin1String("csv"))
        return QStringLiteral("text/plain; charset=utf-8");
    return QStringLiteral("application/octet-stream");
}

void installBootstrapScript(WKUserContentController *controller, const QString &bootstrapScript)
{
    if (!controller)
        return;
    [controller removeAllUserScripts];
    if (bootstrapScript.isEmpty())
        return;
    const QByteArray scriptUtf8 = bootstrapScript.toUtf8();
    NSString *nsScript = [NSString stringWithUTF8String:scriptUtf8.constData()];
    if (!nsScript)
        return;
    WKUserScript *userScript = [[WKUserScript alloc] initWithSource:nsScript
                                                      injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                                                   forMainFrameOnly:YES];
    [controller addUserScript:userScript];
    [userScript release];
}

QUrl toQUrl(NSURL *url)
{
    if (!url || !url.absoluteString)
        return {};
    return QUrl(QString::fromUtf8([url.absoluteString UTF8String]));
}

} // namespace

@implementation VelixWebBridgeDelegate

- (void)userContentController:(WKUserContentController *)userContentController
      didReceiveScriptMessage:(WKScriptMessage *)message
{
    (void)userContentController;
    WebViewHost *host = self.owner;
    if (!host)
        return;

    QByteArray jsonBytes;
    if ([message.body isKindOfClass:[NSString class]]) {
        NSString *str = (NSString *)message.body;
        const char *utf8 = [str UTF8String];
        if (utf8)
            jsonBytes = QByteArray(utf8);
    } else if ([NSJSONSerialization isValidJSONObject:message.body]) {
        NSError *err = nil;
        NSData *data = [NSJSONSerialization dataWithJSONObject:message.body options:0 error:&err];
        if (data && !err)
            jsonBytes = QByteArray(static_cast<const char *>(data.bytes), int(data.length));
    }
    if (jsonBytes.isEmpty())
        return;

    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &pe);
    if (pe.error == QJsonParseError::NoError && doc.isObject()) {
        QPointer<WebViewHost> guarded(host);
        const QJsonObject payload = doc.object();
        QMetaObject::invokeMethod(host, [guarded, payload] {
            if (guarded)
                emit guarded->bridgeMessageReceived(payload);
        }, Qt::QueuedConnection);
    }
}

- (void)webView:(WKWebView *)webView
    decidePolicyForNavigationAction:(WKNavigationAction *)navigationAction
                    decisionHandler:(void (^)(WKNavigationActionPolicy))decisionHandler
{
    (void)webView;
    NSURL *url = navigationAction.request.URL;
    NSString *scheme = url.scheme.lowercaseString;
    NSString *hostStr = url.host.lowercaseString;
    const BOOL isLoopback = ([scheme isEqualToString:@"http"] && [hostStr isEqualToString:@"127.0.0.1"]);
    const BOOL isExternalHttp = !isLoopback && ([scheme isEqualToString:@"http"] || [scheme isEqualToString:@"https"]);
    if (isExternalHttp) {
        if (!self.networkAllowed) {
            decisionHandler(WKNavigationActionPolicyCancel);
            return;
        }
        if (self.owner && navigationAction.targetFrame.mainFrame) {
            const QString host = url.host ? QString::fromUtf8([url.host UTF8String]) : QString();
            if (!self.owner->isHostPermitted(host)) {
                decisionHandler(WKNavigationActionPolicyCancel);
                return;
            }
        }
    }
    decisionHandler(WKNavigationActionPolicyAllow);
}

- (WKWebView *)webView:(WKWebView *)webView
    createWebViewWithConfiguration:(WKWebViewConfiguration *)configuration
               forNavigationAction:(WKNavigationAction *)navigationAction
                    windowFeatures:(WKWindowFeatures *)windowFeatures
{
    (void)configuration;
    (void)windowFeatures;
    // target="_blank" / 新标签页链接在同一沙盒窗口内打开，不弹出空白窗口
    if (!navigationAction.targetFrame)
        [webView loadRequest:navigationAction.request];
    return nil;
}

- (void)webView:(WKWebView *)webView didCommitNavigation:(WKNavigation *)navigation
{
    (void)navigation;
    WebViewHost *host = self.owner;
    if (!host)
        return;
    const QUrl cur = toQUrl(webView.URL);
    QPointer<WebViewHost> guarded(host);
    QMetaObject::invokeMethod(host, [guarded, cur] {
        if (guarded)
            emit guarded->urlChanged(cur);
    }, Qt::QueuedConnection);
}

- (void)webView:(WKWebView *)webView didFinishNavigation:(WKNavigation *)navigation
{
    (void)navigation;
    WebViewHost *host = self.owner;
    if (!host)
        return;
    const QUrl cur = toQUrl(webView.URL);
    const QString title = webView.title ? QString::fromUtf8([webView.title UTF8String]) : QString();
    QPointer<WebViewHost> guarded(host);
    QMetaObject::invokeMethod(host, [guarded, cur, title] {
        if (!guarded)
            return;
        emit guarded->urlChanged(cur);
        if (!title.isEmpty())
            emit guarded->titleChanged(title);
        emit guarded->pageLoaded();
    }, Qt::QueuedConnection);
}

- (void)webView:(WKWebView *)webView
    runOpenPanelWithParameters:(WKOpenPanelParameters *)parameters
              initiatedByFrame:(WKFrameInfo *)frame
             completionHandler:(void (^)(NSArray<NSURL *> * _Nullable))completionHandler
{
    (void)webView;
    (void)frame;
    if (!completionHandler)
        return;
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.allowsMultipleSelection = parameters.allowsMultipleSelection;
    panel.canChooseDirectories = parameters.allowsDirectories;
    panel.canChooseFiles = YES;
    [panel beginWithCompletionHandler:^(NSModalResponse result) {
        completionHandler(result == NSModalResponseOK ? panel.URLs : nil);
    }];
}

@end

@implementation VelixTileSchemeHandler

- (void)webView:(WKWebView *)webView startURLSchemeTask:(id<WKURLSchemeTask>)urlSchemeTask
{
    (void)webView;
    NSURL *nsUrl = urlSchemeTask.request.URL;
    const QUrl qUrl = toQUrl(nsUrl);
    const QString urlPath = qUrl.path();
    static constexpr const char kStreamPrefix[] = "/__velix_stream__/";

    if (self.owner && urlPath.startsWith(QLatin1String(kStreamPrefix))) {
        const QString key = QUrl::fromPercentEncoding(urlPath.mid(int(sizeof(kStreamPrefix) - 1)).toUtf8());
        const QString diskPath = self.owner->resolveStreamFile(key);
        QFile f(diskPath);
        if (diskPath.isEmpty() || !f.open(QIODevice::ReadOnly)) {
            NSHTTPURLResponse *resp = [[NSHTTPURLResponse alloc] initWithURL:nsUrl
                                                                  statusCode:404
                                                                 HTTPVersion:@"HTTP/1.1"
                                                                headerFields:@{
                                                                    @"Content-Type": @"text/plain; charset=utf-8",
                                                                    @"Access-Control-Allow-Origin": @"*",
                                                                }];
            [urlSchemeTask didReceiveResponse:resp];
            [resp release];
            [urlSchemeTask didFinish];
            return;
        }

        const qint64 totalSize = f.size();
        const QString mime = mimeTypeForRelativePath(diskPath);
        const QByteArray mimeUtf8 = mime.toUtf8();
        NSString *nsMime = [NSString stringWithUTF8String:mimeUtf8.constData()];
        if (!nsMime)
            nsMime = @"application/octet-stream";

        QString rangeHeader;
        NSDictionary<NSString *, NSString *> *reqHeaders = urlSchemeTask.request.allHTTPHeaderFields;
        for (NSString *hk in reqHeaders) {
            if ([hk caseInsensitiveCompare:@"Range"] == NSOrderedSame) {
                NSString *hv = reqHeaders[hk];
                if (hv)
                    rangeHeader = QString::fromUtf8([hv UTF8String]);
                break;
            }
        }

        const bool isHead = (urlSchemeTask.request.HTTPMethod
                             && [urlSchemeTask.request.HTTPMethod caseInsensitiveCompare:@"HEAD"] == NSOrderedSame);
        constexpr qint64 kMaxChunkBytes = 4LL * 1024 * 1024;

        bool hasRange = false;
        qint64 start = 0;
        qint64 end = qMax<qint64>(0, totalSize - 1);
        if (rangeHeader.startsWith(QLatin1String("bytes="), Qt::CaseInsensitive)) {
            const QString spec = rangeHeader.mid(6).section(QLatin1Char(','), 0, 0).trimmed();
            const int dash = spec.indexOf(QLatin1Char('-'));
            if (dash >= 0) {
                const QString left = spec.left(dash).trimmed();
                const QString right = spec.mid(dash + 1).trimmed();
                bool okLeft = false;
                bool okRight = false;
                if (!left.isEmpty()) {
                    start = left.toLongLong(&okLeft);
                    end = right.isEmpty() ? qMin(totalSize - 1, start + kMaxChunkBytes - 1) : right.toLongLong(&okRight);
                    hasRange = okLeft && (right.isEmpty() || okRight);
                } else if (!right.isEmpty()) {
                    const qint64 suffix = right.toLongLong(&okRight);
                    if (okRight && suffix > 0) {
                        start = qMax<qint64>(0, totalSize - suffix);
                        end = qMax<qint64>(0, totalSize - 1);
                        hasRange = true;
                    }
                }
            }
        }

        if (totalSize == 0) {
            NSHTTPURLResponse *resp = [[NSHTTPURLResponse alloc] initWithURL:nsUrl
                                                                  statusCode:200
                                                                 HTTPVersion:@"HTTP/1.1"
                                                                headerFields:@{
                                                                    @"Content-Type": nsMime,
                                                                    @"Accept-Ranges": @"bytes",
                                                                    @"Content-Length": @"0",
                                                                    @"Access-Control-Allow-Origin": @"*",
                                                                }];
            [urlSchemeTask didReceiveResponse:resp];
            [resp release];
            [urlSchemeTask didFinish];
            return;
        }

        if (hasRange && (start < 0 || start >= totalSize || end < start)) {
            NSString *cr = [NSString stringWithFormat:@"bytes */%lld", (long long)totalSize];
            NSHTTPURLResponse *resp = [[NSHTTPURLResponse alloc] initWithURL:nsUrl
                                                                  statusCode:416
                                                                 HTTPVersion:@"HTTP/1.1"
                                                                headerFields:@{
                                                                    @"Content-Range": cr,
                                                                    @"Access-Control-Allow-Origin": @"*",
                                                                }];
            [urlSchemeTask didReceiveResponse:resp];
            [resp release];
            [urlSchemeTask didFinish];
            return;
        }

        end = qMin(totalSize - 1, end);
        if (hasRange)
            end = qMin(end, start + kMaxChunkBytes - 1);
        const qint64 length = end - start + 1;

        NSMutableDictionary *headers = [NSMutableDictionary dictionaryWithDictionary:@{
            @"Content-Type": nsMime,
            @"Accept-Ranges": @"bytes",
            @"Content-Length": [NSString stringWithFormat:@"%lld", (long long)length],
            @"Cache-Control": @"no-store",
            @"Access-Control-Allow-Origin": @"*",
        }];
        if (hasRange) {
            headers[@"Content-Range"] = [NSString stringWithFormat:@"bytes %lld-%lld/%lld",
                                                                   (long long)start,
                                                                   (long long)end,
                                                                   (long long)totalSize];
        }

        NSHTTPURLResponse *resp = [[NSHTTPURLResponse alloc] initWithURL:nsUrl
                                                              statusCode:(hasRange ? 206 : 200)
                                                             HTTPVersion:@"HTTP/1.1"
                                                            headerFields:headers];
        [urlSchemeTask didReceiveResponse:resp];
        [resp release];

        if (!isHead && f.seek(start)) {
            qint64 remaining = length;
            while (remaining > 0) {
                const QByteArray chunk = f.read(qMin<qint64>(remaining, 1024LL * 1024));
                if (chunk.isEmpty())
                    break;
                NSData *nsChunk = [NSData dataWithBytes:chunk.constData() length:NSUInteger(chunk.size())];
                [urlSchemeTask didReceiveData:nsChunk];
                remaining -= chunk.size();
            }
        }
        [urlSchemeTask didFinish];
        return;
    }

    QByteArray body;
    QString mimeType = QStringLiteral("text/plain; charset=utf-8");
    int statusCode = 404;

    if (self.owner)
        self.owner->resolveLocalAsset(qUrl, &body, &mimeType, &statusCode);

    const QByteArray mimeUtf8 = mimeType.toUtf8();
    NSString *nsMime = [NSString stringWithUTF8String:mimeUtf8.constData()];
    if (!nsMime)
        nsMime = @"application/octet-stream";

    NSDictionary *headers = @{
        @"Content-Type": nsMime,
        @"Cache-Control": @"no-store",
        @"Access-Control-Allow-Origin": @"*",
    };
    NSHTTPURLResponse *resp = [[NSHTTPURLResponse alloc] initWithURL:nsUrl
                                                          statusCode:statusCode
                                                         HTTPVersion:@"HTTP/1.1"
                                                        headerFields:headers];
    [urlSchemeTask didReceiveResponse:resp];
    [resp release];

    if (!body.isEmpty()) {
        NSData *nsData = [NSData dataWithBytes:body.constData() length:NSUInteger(body.size())];
        [urlSchemeTask didReceiveData:nsData];
    }
    [urlSchemeTask didFinish];
}

- (void)webView:(WKWebView *)webView stopURLSchemeTask:(id<WKURLSchemeTask>)urlSchemeTask
{
    (void)webView;
    (void)urlSchemeTask;
}

@end

WebViewHost::WebViewHost(QWidget *parent, const QString &sandboxPartition, bool persistentSession)
    : QWidget(parent)
    , m_impl(new Impl)
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    m_impl->delegate = [[VelixWebBridgeDelegate alloc] init];
    m_impl->delegate.owner = this;
    m_impl->delegate.networkAllowed = NO;

    m_impl->controller = [[WKUserContentController alloc] init];
    [m_impl->controller addScriptMessageHandler:m_impl->delegate name:@"velixBridge"];

    WKWebViewConfiguration *config = [[WKWebViewConfiguration alloc] init];
    config.userContentController = m_impl->controller;
    config.mediaTypesRequiringUserActionForPlayback = WKAudiovisualMediaTypeNone;
    m_impl->schemeHandler = [[VelixTileSchemeHandler alloc] init];
    m_impl->schemeHandler.owner = this;
    [config setURLSchemeHandler:m_impl->schemeHandler forURLScheme:@"velix-tile"];
    if (!sandboxPartition.isEmpty()) {
        if (persistentSession) {
            if (@available(macOS 14.0, *)) {
                QByteArray digest = QCryptographicHash::hash(sandboxPartition.toUtf8(), QCryptographicHash::Sha256);
                unsigned char uuidBytes[16] = {};
                memcpy(uuidBytes, digest.constData(), 16);
                uuidBytes[6] = static_cast<unsigned char>((uuidBytes[6] & 0x0F) | 0x40);
                uuidBytes[8] = static_cast<unsigned char>((uuidBytes[8] & 0x3F) | 0x80);
                NSUUID *uuid = [[NSUUID alloc] initWithUUIDBytes:uuidBytes];
                config.websiteDataStore = [WKWebsiteDataStore dataStoreForIdentifier:uuid];
                [uuid release];
            } else {
                config.websiteDataStore = [WKWebsiteDataStore defaultDataStore];
            }
        } else {
            config.websiteDataStore = [WKWebsiteDataStore nonPersistentDataStore];
        }
    }
    m_impl->dataStore = [config.websiteDataStore retain];

    if ([config.preferences respondsToSelector:@selector(setValue:forKey:)])
        [config.preferences setValue:@YES forKey:@"developerExtrasEnabled"];

    m_impl->webView = [[WKWebView alloc] initWithFrame:NSMakeRect(0, 0, 200, 200) configuration:config];
    [config release];

    m_impl->webView.navigationDelegate = m_impl->delegate;
    m_impl->webView.UIDelegate = m_impl->delegate;
    if ([m_impl->webView respondsToSelector:@selector(setValue:forKey:)])
        [m_impl->webView setValue:@NO forKey:@"drawsBackground"];
    if (@available(macOS 12.0, *))
        m_impl->webView.underPageBackgroundColor = [NSColor clearColor];

    setAttribute(Qt::WA_TranslucentBackground);
    m_impl->root = [[VelixClipRootView alloc] initWithFrame:NSMakeRect(0, 0, 200, 200)];
    VelixFlippedView *clip = [[VelixFlippedView alloc] initWithFrame:NSMakeRect(0, 0, 200, 200)];
    clip.wantsLayer = YES;
    clip.layer.masksToBounds = YES;
    if ([clip respondsToSelector:@selector(setClipsToBounds:)])
        [clip setValue:@YES forKey:@"clipsToBounds"];
    [clip addSubview:m_impl->webView];
    [m_impl->root addSubview:clip];
    m_impl->root->clip = clip;  // 由 root 的子视图持有
    [clip release];
    m_impl->root->web = m_impl->webView;
    [m_impl->root relayoutWeb];

    QWindow *win = QWindow::fromWinId(reinterpret_cast<WId>(m_impl->root));
    if (win) {
        m_impl->container = QWidget::createWindowContainer(win, this);
        // 只有网页自己是原生视图：容器在滚动区里时 Qt 会给它建原生视图，不设这个会把外层
        // (控件、工作台、滚动区)也都变成原生视图，示波器等每帧都要走子视图的慢速复制，帧率减半
        m_impl->container->setAttribute(Qt::WA_DontCreateNativeAncestors);
        setAttribute(Qt::WA_DontCreateNativeAncestors);
        // 原生视图默认不透明，没画东西的地方是黑底：网页透明时要透出控件底色，这两层都设成透明
        m_impl->container->setAttribute(Qt::WA_TranslucentBackground);
        layout->addWidget(m_impl->container);
        VelixClipRootView *root = m_impl->root;
        QWidget *container = m_impl->container;
        m_impl->clipWatcher = new NativeClipWatcher(container, [root, container](const QRect &visible) {
            root->limited = visible != container->rect();
            root->visiblePart = NSMakeRect(visible.x(), visible.y(), qMax(0, visible.width()), qMax(0, visible.height()));
            [root relayoutWeb];
        });
    }
}

WebViewHost::~WebViewHost()
{
    if (m_impl) {
        delete m_impl->clipWatcher;  // 先停掉：回调里用着 root
        m_impl->clipWatcher = nullptr;
        if (m_impl->delegate) {
            m_impl->delegate.owner = nullptr;
        }
        if (m_impl->schemeHandler) {
            m_impl->schemeHandler.owner = nullptr;
        }
        if (m_impl->controller) {
            [m_impl->controller removeScriptMessageHandlerForName:@"velixBridge"];
            [m_impl->controller removeAllUserScripts];
            [m_impl->controller release];
            m_impl->controller = nil;
        }
        if (m_impl->webView) {
            m_impl->webView.navigationDelegate = nil;
            m_impl->webView.UIDelegate = nil;
            // 视图可能还被外层窗口持有，没立即释放：先停掉音视频、换成空页面，再从窗口上拿下来
            [m_impl->webView evaluateJavaScript:@"document.querySelectorAll('video,audio').forEach(function(m){try{m.pause();}catch(e){}});"
                              completionHandler:nil];
            [m_impl->webView stopLoading];
            [m_impl->webView loadHTMLString:@"" baseURL:nil];
            [m_impl->webView removeFromSuperview];
            [m_impl->webView release];
            m_impl->webView = nil;
        }
        if (m_impl->root) {
            m_impl->root->web = nil;
            m_impl->root->clip = nil;
            [m_impl->root release];
            m_impl->root = nil;
        }
        if (m_impl->dataStore) {
            [m_impl->dataStore release];
            m_impl->dataStore = nil;
        }
        if (m_impl->schemeHandler) {
            [m_impl->schemeHandler release];
            m_impl->schemeHandler = nil;
        }
        if (m_impl->delegate) {
            [m_impl->delegate release];
            m_impl->delegate = nil;
        }
        delete m_impl;
        m_impl = nullptr;
    }
}

bool WebViewHost::isSupported()
{
    return true;
}

bool WebViewHost::setNativeViewOpacity(QWidget *widget, double opacity)
{
    if (!widget || !widget->testAttribute(Qt::WA_NativeWindow))
        return false;
    NSView *view = reinterpret_cast<NSView *>(widget->winId());
    if (!view)
        return false;
    view.alphaValue = CGFloat(qBound(0.0, opacity, 1.0));
    return true;
}

void WebViewHost::setNetworkAllowed(bool allowed)
{
    m_networkAllowed = allowed;
    if (m_impl && m_impl->delegate)
        m_impl->delegate.networkAllowed = allowed ? YES : NO;
}

void WebViewHost::setAllowedDomains(const QStringList &domains)
{
    m_allowedDomains = domains;
}

bool WebViewHost::isHostPermitted(const QString &host) const
{
    return AppPlugin::isHostAllowed(host, m_allowedDomains);
}

void WebViewHost::setCustomUserAgent(const QString &ua)
{
    if (!m_impl || !m_impl->webView)
        return;
    const QString trimmed = ua.trimmed();
    if (trimmed.isEmpty()) {
        m_impl->webView.customUserAgent = nil;
        return;
    }
    QByteArray utf8;
    if (trimmed == QLatin1String("mobile"))
        utf8 = QByteArray(kMobileUa);
    else if (trimmed == QLatin1String("desktop"))
        utf8 = QByteArray(kDesktopUa);
    else
        utf8 = trimmed.toUtf8();
    NSString *nsUa = [NSString stringWithUTF8String:utf8.constData()];
    m_impl->webView.customUserAgent = nsUa;
}

void WebViewHost::setLocalAssetRoot(const QString &rootDir, const QString &hostId)
{
    m_localAssetRoot = rootDir.trimmed();
    m_localHostId = hostId.trimmed();
}

void WebViewHost::setEntryHtmlOverride(const QString &entryRelPath, const QString &html)
{
    QString clean = entryRelPath.trimmed();
    while (clean.startsWith(QLatin1Char('/')))
        clean.remove(0, 1);
    m_entryOverridePath = clean;
    m_entryOverrideHtml = html;
}

void WebViewHost::loadLocalEntry(const QString &entryRelPath, const QString &bootstrapScript)
{
    QString clean = entryRelPath.trimmed();
    while (clean.startsWith(QLatin1Char('/')))
        clean.remove(0, 1);
    if (clean.isEmpty())
        clean = QStringLiteral("index.html");

    ++m_localLoadSeq;
    QUrl url;
    url.setScheme(QStringLiteral("velix-tile"));
    url.setHost(m_localHostId.isEmpty() ? QStringLiteral("local") : m_localHostId);
    url.setPath(QLatin1Char('/') + clean);
    url.setQuery(QStringLiteral("_v=%1").arg(m_localLoadSeq));
    loadUrl(url, bootstrapScript);
}

bool WebViewHost::resolveLocalAsset(const QUrl &url, QByteArray *body, QString *mimeType, int *statusCode) const
{
    if (body)
        body->clear();
    if (mimeType)
        *mimeType = QStringLiteral("text/plain; charset=utf-8");
    if (statusCode)
        *statusCode = 404;

    QString relPath = url.path();
    while (relPath.startsWith(QLatin1Char('/')))
        relPath.remove(0, 1);
    if (relPath.isEmpty())
        relPath = QStringLiteral("index.html");

    if (!TileExtension::isValidRelativePath(relPath)) {
        if (statusCode)
            *statusCode = 403;
        return false;
    }

    if (!m_entryOverrideHtml.isEmpty() && relPath == m_entryOverridePath) {
        const QString finalHtml = m_networkAllowed ? m_entryOverrideHtml : applyOfflineCsp(m_entryOverrideHtml);
        if (body)
            *body = finalHtml.toUtf8();
        if (mimeType)
            *mimeType = QStringLiteral("text/html; charset=utf-8");
        if (statusCode)
            *statusCode = 200;
        return true;
    }

    if (m_localAssetRoot.isEmpty())
        return false;

    QString targetPath;
    if (m_localAssetRoot.startsWith(QStringLiteral(":/"))) {
        const QString cleanRoot = QDir::cleanPath(m_localAssetRoot);
        const QString cleanTarget = QDir::cleanPath(QDir(cleanRoot).filePath(relPath));
        if (!cleanTarget.startsWith(cleanRoot + QLatin1Char('/'))) {
            if (statusCode)
                *statusCode = 403;
            return false;
        }
        if (!QFileInfo::exists(cleanTarget))
            return false;
        targetPath = cleanTarget;
    } else {
        const QString absPath = QDir(m_localAssetRoot).filePath(relPath);
        const QString canonRoot = QFileInfo(m_localAssetRoot).canonicalFilePath();
        const QFileInfo targetInfo(absPath);
        if (!targetInfo.exists() || !targetInfo.isFile())
            return false;

        const QString canonFile = targetInfo.canonicalFilePath();
        if (canonRoot.isEmpty() || canonFile.isEmpty() || !canonFile.startsWith(canonRoot + QLatin1Char('/'))) {
            if (statusCode)
                *statusCode = 403;
            return false;
        }
        targetPath = canonFile;
    }

    QFile file(targetPath);
    if (!file.open(QIODevice::ReadOnly))
        return false;

    QByteArray data = file.readAll();
    const QString mime = mimeTypeForRelativePath(relPath);
    if (mime.startsWith(QLatin1String("text/html")) && !m_networkAllowed)
        data = applyOfflineCsp(QString::fromUtf8(data)).toUtf8();

    if (body)
        *body = data;
    if (mimeType)
        *mimeType = mime;
    if (statusCode)
        *statusCode = 200;
    return true;
}

void WebViewHost::setStreamFileResolver(std::function<QString(const QString &)> resolver)
{
    m_streamFileResolver = std::move(resolver);
}

QString WebViewHost::resolveStreamFile(const QString &key) const
{
    return m_streamFileResolver ? m_streamFileResolver(key) : QString();
}

void WebViewHost::setHtml(const QString &html, const QUrl &baseUrl, const QString &bootstrapScript)
{
    if (!m_impl || !m_impl->webView)
        return;

    installBootstrapScript(m_impl->controller, bootstrapScript);

    const QString finalHtml = m_networkAllowed ? html : applyOfflineCsp(html);
    const QByteArray htmlUtf8 = finalHtml.toUtf8();
    NSString *nsHtml = [NSString stringWithUTF8String:htmlUtf8.constData()];
    if (!nsHtml)
        nsHtml = @"";

    NSURL *nsBase = nil;
    if (baseUrl.isValid() && !baseUrl.isEmpty()) {
        const QByteArray urlUtf8 = baseUrl.toString(QUrl::FullyEncoded).toUtf8();
        NSString *nsUrlStr = [NSString stringWithUTF8String:urlUtf8.constData()];
        if (nsUrlStr)
            nsBase = [NSURL URLWithString:nsUrlStr];
    }

    [m_impl->webView loadHTMLString:nsHtml baseURL:nsBase];
}

void WebViewHost::loadUrl(const QUrl &url, const QString &bootstrapScript)
{
    if (!m_impl || !m_impl->webView || !url.isValid())
        return;
    installBootstrapScript(m_impl->controller, bootstrapScript);
    const QByteArray urlUtf8 = url.toString(QUrl::FullyEncoded).toUtf8();
    NSString *nsUrlStr = [NSString stringWithUTF8String:urlUtf8.constData()];
    if (!nsUrlStr)
        return;
    NSURL *nsUrl = [NSURL URLWithString:nsUrlStr];
    if (!nsUrl)
        return;
    [m_impl->webView loadRequest:[NSURLRequest requestWithURL:nsUrl]];
}

void WebViewHost::evaluateJavaScript(const QString &script)
{
    if (!m_impl || !m_impl->webView || script.isEmpty())
        return;
    const QByteArray utf8 = script.toUtf8();
    NSString *nsScript = [NSString stringWithUTF8String:utf8.constData()];
    if (nsScript)
        [m_impl->webView evaluateJavaScript:nsScript completionHandler:nil];
}

void WebViewHost::goBack()
{
    if (m_impl && m_impl->webView && [m_impl->webView canGoBack])
        [m_impl->webView goBack];
}

void WebViewHost::goForward()
{
    if (m_impl && m_impl->webView && [m_impl->webView canGoForward])
        [m_impl->webView goForward];
}

void WebViewHost::reload()
{
    if (m_impl && m_impl->webView)
        [m_impl->webView reload];
}

void WebViewHost::stopLoading()
{
    if (m_impl && m_impl->webView)
        [m_impl->webView stopLoading];
}

void WebViewHost::clearSandboxData()
{
    if (!m_impl || !m_impl->dataStore)
        return;
    [m_impl->dataStore removeDataOfTypes:[WKWebsiteDataStore allWebsiteDataTypes]
                           modifiedSince:[NSDate distantPast]
                       completionHandler:^{}];
}

QUrl WebViewHost::currentUrl() const
{
    if (!m_impl || !m_impl->webView)
        return {};
    return toQUrl(m_impl->webView.URL);
}
