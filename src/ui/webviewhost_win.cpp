// Windows 上的网页容器：用系统自带的 WebView2(Edge 内核，Windows 10/11 都装好了，不用另打包浏览器)。
// 跟 macOS 的 WKWebView 版(webviewhost_mac.mm)对外一样：
// - 本地文件协议 velix-tile://<host>/<路径>：WebView2 的自定义协议要另写 COM 选项对象，这里改用一个不存在的
//   https 域名 <host>.velixtile.invalid，请求都在 WebResourceRequested 里拦下来自己回(跟 macOS 的协议处理一样)
// - JS 通信：页面里 window.chrome.webview.postMessage；也补一个 window.webkit.messageHandlers.velixBridge，
//   照着 macOS 写的页面不用改
// - 沙盒：每个 sandboxPartition 一个 WebView2 配置文件(Profile)，不持久的用无痕模式
// 不用 WRL(MinGW 没有)：COM 回调对象自己实现；WebView2Loader.dll 运行时加载(exe 旁边)，MSVC、MinGW 一样
#include "ui/webviewhost.h"
#include "ui/nativeclip.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QLabel>
#include <QPointer>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QVBoxLayout>
#include <QWindow>

#include <atomic>
#include <cstring>
#include <functional>
#include <vector>

#include "data/appplugin.h"
#include "data/tileextension.h"
#include "ui/theme.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>

#include "WebView2.h"


namespace {

// ───────────────────────── COM 小工具 ─────────────────────────

GUID makeGuid(const char *text)
{
    // "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx"
    auto hex = [](const char *s, int n) {
        unsigned long long v = 0;
        for (int i = 0; i < n; ++i) {
            const char c = s[i];
            v = v * 16 + unsigned((c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : c - 'A' + 10);
        }
        return v;
    };
    GUID g;
    g.Data1 = static_cast<unsigned long>(hex(text, 8));
    g.Data2 = static_cast<unsigned short>(hex(text + 9, 4));
    g.Data3 = static_cast<unsigned short>(hex(text + 14, 4));
    g.Data4[0] = static_cast<unsigned char>(hex(text + 19, 2));
    g.Data4[1] = static_cast<unsigned char>(hex(text + 21, 2));
    for (int i = 0; i < 6; ++i)
        g.Data4[2 + i] = static_cast<unsigned char>(hex(text + 24 + i * 2, 2));
    return g;
}

bool sameGuid(const GUID &a, const GUID &b)
{
    return memcmp(&a, &b, sizeof(GUID)) == 0;
}

// 接口编号(WebView2.h 里 MIDL_INTERFACE 写的)。不用 __uuidof / IID_xxx：MinGW 上没有
const GUID kIUnknown = makeGuid("00000000-0000-0000-c000-000000000046");
const GUID kEnvCompleted = makeGuid("4e8a3389-c9d8-4bd2-b6b5-124fee6cc14d");
const GUID kControllerCompleted = makeGuid("6c4819f3-c9b7-4260-8127-c9f5bde7f68c");
const GUID kWebMessageReceived = makeGuid("57213f19-00e6-49fa-8e07-898ea01ecbd2");
const GUID kNavigationStarting = makeGuid("9adbe429-f36d-432b-9ddc-f8881fbd76e3");
const GUID kNavigationCompleted = makeGuid("d33a35bf-1c49-4f98-93ab-006e0533fe1c");
const GUID kSourceChanged = makeGuid("3c067f9f-5388-4772-8b48-79f7ef1ab37c");
const GUID kTitleChanged = makeGuid("f5f2b923-953e-4042-9f95-f3a118e1afd4");
const GUID kNewWindowRequested = makeGuid("d4c185fe-c81c-4989-97af-2d3fa7ab5651");
const GUID kWebResourceRequested = makeGuid("ab00b74c-15f1-4646-80e8-e76341d25d71");
const GUID kAddScriptCompleted = makeGuid("b99369f3-9b11-47b5-bc6f-8e7895fcea17");
const GUID kExecuteScriptCompleted = makeGuid("49511172-cc67-4bca-9923-137112f4c4cc");
const GUID kClearDataCompleted = makeGuid("e9710a06-1d1d-49b2-8234-226f35846ae5");
const GUID kEnvironment10 = makeGuid("ee0eb9df-6f12-46ce-b53f-3f47b9c928e0");
const GUID kWebView13 = makeGuid("f75f09a8-667e-4983-88d6-c8773f315e84");
const GUID kProfile2 = makeGuid("fa740d4b-5eae-4344-a8ad-74be31925397");
const GUID kSettings2 = makeGuid("ee9a0f68-f46c-4e32-ac23-ef8cac224d2a");
const GUID kController2 = makeGuid("c979903e-d4ca-4228-92eb-47ee3fa96eab");

// COM 回调对象：Interface 只有一个 Invoke(Args...)
template <typename Interface, typename... Args>
class Callback final : public Interface
{
public:
    Callback(const GUID &iid, std::function<HRESULT(Args...)> fn) : m_iid(iid), m_fn(std::move(fn)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **object) override
    {
        if (!object)
            return E_POINTER;
        if (sameGuid(riid, kIUnknown) || sameGuid(riid, m_iid)) {
            *object = static_cast<Interface *>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG left = --m_refs;
        if (left == 0)
            delete this;
        return left;
    }
    HRESULT STDMETHODCALLTYPE Invoke(Args... args) override { return m_fn ? m_fn(args...) : S_OK; }

private:
    std::atomic<ULONG> m_refs{1};
    GUID m_iid;
    std::function<HRESULT(Args...)> m_fn;
};

// 造一个回调对象，交给 WebView2 之后自己的那份引用放掉
template <typename Interface, typename... Args>
class CallbackRef
{
public:
    CallbackRef(const GUID &iid, std::function<HRESULT(Args...)> fn)
        : m_ptr(new Callback<Interface, Args...>(iid, std::move(fn))) {}
    ~CallbackRef() { m_ptr->Release(); }
    CallbackRef(const CallbackRef &) = delete;
    CallbackRef &operator=(const CallbackRef &) = delete;
    Interface *get() const { return m_ptr; }

private:
    Callback<Interface, Args...> *m_ptr;
};

template <typename T>
void releaseCom(T *&p)
{
    if (p) {
        p->Release();
        p = nullptr;
    }
}

template <typename T, typename From>
T *queryCom(From *from, const GUID &iid)
{
    void *out = nullptr;
    if (from && SUCCEEDED(from->QueryInterface(iid, &out)))
        return static_cast<T *>(out);
    return nullptr;
}

// WebView2 返回的字符串(要 CoTaskMemFree)
QString takeString(LPWSTR text)
{
    if (!text)
        return {};
    const QString out = QString::fromWCharArray(text);
    CoTaskMemFree(text);
    return out;
}

std::wstring wide(const QString &text)
{
    return text.toStdWString();
}

// ───────────────────────── 本地页面(跟 macOS 版一样) ─────────────────────────

const char *kMobileUa =
    "Mozilla/5.0 (iPhone; CPU iPhone OS 17_5 like Mac OS X) AppleWebKit/605.1.15 "
    "(KHTML, like Gecko) Version/17.5 Mobile/15E148 Safari/604.1";

constexpr const char kVirtualDomain[] = ".velixtile.invalid";
constexpr const char kInlineHost[] = "velix-inline";  // setHtml 的页面挂在这个域名下

QString applyOfflineCsp(const QString &html)
{
    if (html.contains(QStringLiteral("Content-Security-Policy"), Qt::CaseInsensitive))
        return html;
    const QString meta = QStringLiteral(
        "<meta http-equiv=\"Content-Security-Policy\" "
        "content=\"default-src 'self' 'unsafe-inline' 'unsafe-eval' data: blob: file: velix-tile: http://127.0.0.1:*; "
        "media-src 'self' data: blob: file: velix-tile: http://127.0.0.1:*;\">\n");
    static const QRegularExpression headRe(QStringLiteral("<head[^>]*>"), QRegularExpression::CaseInsensitiveOption);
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
    static const QHash<QString, QString> types{
        {QStringLiteral("html"), QStringLiteral("text/html; charset=utf-8")},
        {QStringLiteral("htm"), QStringLiteral("text/html; charset=utf-8")},
        {QStringLiteral("js"), QStringLiteral("application/javascript; charset=utf-8")},
        {QStringLiteral("mjs"), QStringLiteral("application/javascript; charset=utf-8")},
        {QStringLiteral("css"), QStringLiteral("text/css; charset=utf-8")},
        {QStringLiteral("json"), QStringLiteral("application/json; charset=utf-8")},
        {QStringLiteral("map"), QStringLiteral("application/json; charset=utf-8")},
        {QStringLiteral("svg"), QStringLiteral("image/svg+xml")},
        {QStringLiteral("png"), QStringLiteral("image/png")},
        {QStringLiteral("jpg"), QStringLiteral("image/jpeg")},
        {QStringLiteral("jpeg"), QStringLiteral("image/jpeg")},
        {QStringLiteral("gif"), QStringLiteral("image/gif")},
        {QStringLiteral("webp"), QStringLiteral("image/webp")},
        {QStringLiteral("ico"), QStringLiteral("image/x-icon")},
        {QStringLiteral("wasm"), QStringLiteral("application/wasm")},
        {QStringLiteral("woff"), QStringLiteral("font/woff")},
        {QStringLiteral("woff2"), QStringLiteral("font/woff2")},
        {QStringLiteral("ttf"), QStringLiteral("font/ttf")},
        {QStringLiteral("otf"), QStringLiteral("font/otf")},
        {QStringLiteral("mp4"), QStringLiteral("video/mp4")},
        {QStringLiteral("m4v"), QStringLiteral("video/x-m4v")},
        {QStringLiteral("mov"), QStringLiteral("video/quicktime")},
        {QStringLiteral("webm"), QStringLiteral("video/webm")},
        {QStringLiteral("mkv"), QStringLiteral("video/x-matroska")},
        {QStringLiteral("avi"), QStringLiteral("video/x-msvideo")},
        {QStringLiteral("ogv"), QStringLiteral("video/ogg")},
        {QStringLiteral("m3u8"), QStringLiteral("application/vnd.apple.mpegurl")},
        {QStringLiteral("mp3"), QStringLiteral("audio/mpeg")},
        {QStringLiteral("wav"), QStringLiteral("audio/wav")},
        {QStringLiteral("ogg"), QStringLiteral("audio/ogg")},
        {QStringLiteral("m4a"), QStringLiteral("audio/mp4")},
        {QStringLiteral("txt"), QStringLiteral("text/plain; charset=utf-8")},
        {QStringLiteral("csv"), QStringLiteral("text/plain; charset=utf-8")},
    };
    return types.value(QFileInfo(relPath).suffix().toLower(), QStringLiteral("application/octet-stream"));
}

// velix-tile 的 host(扩展编号等)变成合法的域名标签
QString virtualLabel(const QString &host)
{
    QString out;
    for (const QChar c : host.toLower()) {
        if ((c >= QLatin1Char('a') && c <= QLatin1Char('z')) || (c >= QLatin1Char('0') && c <= QLatin1Char('9')))
            out += c;
        else
            out += QLatin1Char('-');
    }
    while (out.startsWith(QLatin1Char('-')))
        out.remove(0, 1);
    while (out.endsWith(QLatin1Char('-')))
        out.chop(1);
    if (out.size() > 63)
        out = QString::fromLatin1(QCryptographicHash::hash(host.toUtf8(), QCryptographicHash::Sha1).toHex().left(40));
    return out.isEmpty() ? QStringLiteral("local") : out;
}

// ───────────────────────── 共用的 WebView2 环境 ─────────────────────────

using CreateEnvironmentFn = HRESULT(STDAPICALLTYPE *)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions *,
                                                      ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *);
using EnvironmentWaiter = std::function<void(ICoreWebView2Environment *, const QString &error)>;

struct SharedEnvironment
{
    ICoreWebView2Environment *env = nullptr;
    QString error;
    bool creating = false;
    std::vector<EnvironmentWaiter> waiters;
};

SharedEnvironment &sharedEnvironment()
{
    static SharedEnvironment s;
    return s;
}

void finishEnvironment(ICoreWebView2Environment *env, const QString &error)
{
    SharedEnvironment &s = sharedEnvironment();
    s.creating = false;
    s.error = error;
    if (env) {
        env->AddRef();
        s.env = env;
    }
    const std::vector<EnvironmentWaiter> waiters = std::move(s.waiters);
    s.waiters.clear();
    for (const EnvironmentWaiter &w : waiters)
        w(s.env, s.error);
}

// 整个程序共用一个 WebView2 环境(一个用户数据目录；各个沙盒用不同的 Profile 隔开)
void withEnvironment(const EnvironmentWaiter &waiter)
{
    SharedEnvironment &s = sharedEnvironment();
    if (s.env || !s.error.isEmpty()) {
        waiter(s.env, s.error);
        return;
    }
    s.waiters.push_back(waiter);
    if (s.creating)
        return;
    s.creating = true;

    HMODULE loader = LoadLibraryW(wide(QDir::toNativeSeparators(QCoreApplication::applicationDirPath()
                                                                + QStringLiteral("/WebView2Loader.dll"))).c_str());
    if (!loader)
        loader = LoadLibraryW(L"WebView2Loader.dll");
    auto create = loader ? reinterpret_cast<CreateEnvironmentFn>(
                               reinterpret_cast<void *>(GetProcAddress(loader, "CreateCoreWebView2EnvironmentWithOptions")))
                         : nullptr;
    if (!create) {
        finishEnvironment(nullptr, WebViewHost::tr("缺少 WebView2Loader.dll，请重新安装 Velix"));
        return;
    }
    // 视频、提示音不用先点一下页面就能自动播放(跟 macOS 版一样)
    if (qEnvironmentVariableIsEmpty("WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS"))
        // 在线视频走本机的 http://127.0.0.1(LocalMediaServer)：关掉 Chromium 的「本地网络访问」检查，不然会被拦或弹授权
        qputenv("WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS",
                "--autoplay-policy=no-user-gesture-required "
                "--disable-features=LocalNetworkAccessChecks,PrivateNetworkAccessSendPreflights,"
                "PrivateNetworkAccessRespectPreflightResults");
    const QString dataDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + QStringLiteral("/WebView2");
    QDir().mkpath(dataDir);
    CallbackRef<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, HRESULT, ICoreWebView2Environment *> done(
        kEnvCompleted, [](HRESULT result, ICoreWebView2Environment *env) -> HRESULT {
            if (FAILED(result) || !env)
                finishEnvironment(nullptr, WebViewHost::tr("无法启动 Microsoft Edge WebView2 运行时(错误 0x%1)。"
                                                           "请从微软官网安装「WebView2 运行时」后重新打开 Velix")
                                               .arg(quint32(result), 8, 16, QLatin1Char('0')));
            else
                finishEnvironment(env, QString());
            return S_OK;
        });
    const HRESULT hr = create(nullptr, wide(QDir::toNativeSeparators(dataDir)).c_str(), nullptr, done.get());
    if (FAILED(hr) && sharedEnvironment().creating)
        finishEnvironment(nullptr, WebViewHost::tr("无法启动 Microsoft Edge WebView2 运行时(错误 0x%1)。"
                                                   "请从微软官网安装「WebView2 运行时」后重新打开 Velix")
                                       .arg(quint32(hr), 8, 16, QLatin1Char('0')));
}

// 放 WebView2 的原生子窗口：Qt 不在上面画东西，大小变了、显示隐藏了告诉 WebView2
class NativeHost : public QWidget
{
public:
    explicit NativeHost(QWidget *parent) : QWidget(parent)
    {
        setAttribute(Qt::WA_NativeWindow);
        setAttribute(Qt::WA_DontCreateNativeAncestors);  // 只有自己是原生窗口，不连累外层(毛玻璃、圆角)
        setAttribute(Qt::WA_PaintOnScreen);
        setAttribute(Qt::WA_NoSystemBackground);
        setFocusPolicy(Qt::StrongFocus);
        // 外层不是原生窗口，系统不会按外层裁剪这个窗口：工作台滚动后网页会盖到标签栏、状态栏上。
        // 按外层的可见范围设窗口区域(WebView2 的窗口是它的子窗口，一起被裁)
        new NativeClipWatcher(this, [this](const QRect &visible) {
            if (visible == rect())
                clearMask();
            else if (visible.isEmpty())
                setMask(QRegion(-2, -2, 1, 1));  // 完全看不见(空遮罩等于不遮)
            else
                setMask(visible);
        });
    }
    QPaintEngine *paintEngine() const override { return nullptr; }

    std::function<void()> onGeometry;
    std::function<void(bool)> onVisible;
    std::function<void()> onFocus;
    std::function<void()> onWindowChanged;

protected:
    bool event(QEvent *event) override
    {
        // 控件换了父窗口时 Qt 会重建原生窗口(HWND 变了)：WebView2 要跟着挂到新窗口上
        if (event->type() == QEvent::WinIdChange && onWindowChanged)
            onWindowChanged();
        return QWidget::event(event);
    }
    void resizeEvent(QResizeEvent *event) override
    {
        QWidget::resizeEvent(event);
        if (onGeometry)
            onGeometry();
    }
    void moveEvent(QMoveEvent *event) override
    {
        QWidget::moveEvent(event);
        if (onGeometry)
            onGeometry();
    }
    void showEvent(QShowEvent *event) override
    {
        QWidget::showEvent(event);
        if (onVisible)
            onVisible(true);
    }
    void hideEvent(QHideEvent *event) override
    {
        QWidget::hideEvent(event);
        if (onVisible)
            onVisible(false);
    }
    void focusInEvent(QFocusEvent *event) override
    {
        QWidget::focusInEvent(event);
        if (onFocus)
            onFocus();
    }
};

} // namespace

// ───────────────────────── WebViewHost ─────────────────────────

struct WebViewHost::Impl
{
    NativeHost *native = nullptr;
    QLabel *notice = nullptr;
    ICoreWebView2Controller *controller = nullptr;
    ICoreWebView2 *webview = nullptr;
    QString partition;
    bool persistent = false;
    bool closed = false;
    QString defaultUserAgent;
    QString pendingUserAgent;
    std::wstring shimScriptId;
    std::wstring bootstrapScriptId;
    // 还没准备好时要加载的：准备好了再加载(只留最后一次)
    std::function<void()> pendingLoad;
    QHash<QString, QString> hostLabels;  // 域名标签 → velix-tile 的 host
    QString inlineHtml;                  // setHtml 的页面
    quint64 inlineSeq = 0;
    QUrl lastUrl;

    bool ready() const { return webview && controller && !closed; }
};

namespace {

// 页面开始时注入：照着 macOS 写的页面用 window.webkit.messageHandlers.velixBridge 发消息，转给 WebView2
const wchar_t kBridgeShim[] =
    L"(function(){try{var wv=window.chrome&&window.chrome.webview;if(!wv)return;"
    L"window.webkit=window.webkit||{};window.webkit.messageHandlers=window.webkit.messageHandlers||{};"
    L"if(!window.webkit.messageHandlers.velixBridge){window.webkit.messageHandlers.velixBridge="
    L"{postMessage:function(m){wv.postMessage(m);}};}}catch(e){}})();";

} // namespace

WebViewHost::WebViewHost(QWidget *parent, const QString &sandboxPartition, bool persistentSession)
    : QWidget(parent)
    , m_impl(new Impl)
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    m_impl->partition = sandboxPartition;
    m_impl->persistent = sandboxPartition.isEmpty() || persistentSession;
    m_impl->native = new NativeHost(this);
    layout->addWidget(m_impl->native);

    QPointer<WebViewHost> self(this);
    Impl *impl = m_impl;
    impl->native->onGeometry = [impl] {
        if (!impl->controller)
            return;
        RECT rc;
        GetClientRect(reinterpret_cast<HWND>(impl->native->winId()), &rc);
        impl->controller->put_Bounds(rc);
        impl->controller->NotifyParentWindowPositionChanged();
    };
    impl->native->onVisible = [impl](bool visible) {
        if (impl->controller)
            impl->controller->put_IsVisible(visible ? TRUE : FALSE);
    };
    impl->native->onWindowChanged = [impl] {
        if (!impl->controller)
            return;
        impl->controller->put_ParentWindow(reinterpret_cast<HWND>(impl->native->winId()));
        impl->native->onGeometry();
    };
    impl->native->onFocus = [impl] {
        if (impl->controller)
            impl->controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
    };

    withEnvironment([self](ICoreWebView2Environment *env, const QString &error) {
        if (!self || !self->m_impl || self->m_impl->closed)
            return;
        Impl *impl = self->m_impl;
        if (!env) {
            self->showFailure(error);
            return;
        }
        auto created = [self](HRESULT result, ICoreWebView2Controller *controller) -> HRESULT {
            if (!self || !self->m_impl || self->m_impl->closed) {
                if (controller)
                    controller->Close();
                return S_OK;
            }
            if (FAILED(result) || !controller) {
                self->showFailure(tr("无法创建网页视图(错误 0x%1)").arg(quint32(result), 8, 16, QLatin1Char('0')));
                return S_OK;
            }
            self->setupWebView(controller);
            return S_OK;
        };
        // 控件刚建好时常常马上换父窗口(放进工作台)，原生窗口会重建：用现在的
        const HWND parentWindow = reinterpret_cast<HWND>(impl->native->winId());
        CallbackRef<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, HRESULT, ICoreWebView2Controller *> handler(
            kControllerCompleted, created);
        // 新一点的运行时：每个沙盒一个 Profile，不持久的用无痕模式
        if (auto *env10 = queryCom<ICoreWebView2Environment10>(env, kEnvironment10)) {
            ICoreWebView2ControllerOptions *options = nullptr;
            if (SUCCEEDED(env10->CreateCoreWebView2ControllerOptions(&options)) && options) {
                const QString profile = impl->partition.isEmpty()
                                            ? QStringLiteral("velix")
                                            : QStringLiteral("p") + QString::fromLatin1(QCryptographicHash::hash(
                                                  impl->partition.toUtf8(), QCryptographicHash::Sha1).toHex().left(32));
                options->put_ProfileName(wide(profile).c_str());
                options->put_IsInPrivateModeEnabled(impl->persistent ? FALSE : TRUE);
                const HRESULT hr = env10->CreateCoreWebView2ControllerWithOptions(parentWindow, options, handler.get());
                options->Release();
                env10->Release();
                if (SUCCEEDED(hr))
                    return;
            } else {
                env10->Release();
            }
        }
        env->CreateCoreWebView2Controller(parentWindow, handler.get());
    });
}

void WebViewHost::showFailure(const QString &message)
{
    if (!m_impl || m_impl->notice)
        return;
    m_impl->native->hide();
    m_impl->notice = new QLabel(message, this);
    m_impl->notice->setWordWrap(true);
    m_impl->notice->setAlignment(Qt::AlignCenter);
    m_impl->notice->setProperty("role", "note");
    layout()->addWidget(m_impl->notice);
}

void WebViewHost::setupWebView(void *controllerPtr)
{
    auto *controller = static_cast<ICoreWebView2Controller *>(controllerPtr);
    Impl *impl = m_impl;
    controller->AddRef();
    impl->controller = controller;
    if (FAILED(controller->get_CoreWebView2(&impl->webview)) || !impl->webview) {
        releaseCom(impl->controller);
        return;
    }
    // 页面加载出来之前的底色跟控件一样，不闪白
    if (auto *controller2 = queryCom<ICoreWebView2Controller2>(controller, kController2)) {
        const QColor bg = Theme::color(QStringLiteral("tileBg"));
        COREWEBVIEW2_COLOR color{255, BYTE(bg.red()), BYTE(bg.green()), BYTE(bg.blue())};
        controller2->put_DefaultBackgroundColor(color);
        controller2->Release();
    }
    ICoreWebView2Settings *settings = nullptr;
    if (SUCCEEDED(impl->webview->get_Settings(&settings)) && settings) {
        settings->put_IsStatusBarEnabled(FALSE);
        settings->put_AreDevToolsEnabled(TRUE);
        settings->put_IsWebMessageEnabled(TRUE);
        settings->put_IsScriptEnabled(TRUE);
        if (auto *settings2 = queryCom<ICoreWebView2Settings2>(settings, kSettings2)) {
            LPWSTR ua = nullptr;
            if (SUCCEEDED(settings2->get_UserAgent(&ua)))
                impl->defaultUserAgent = takeString(ua);
            settings2->Release();
        }
        settings->Release();
    }

    QPointer<WebViewHost> self(this);
    EventRegistrationToken token;

    CallbackRef<ICoreWebView2WebMessageReceivedEventHandler, ICoreWebView2 *, ICoreWebView2WebMessageReceivedEventArgs *> message(
        kWebMessageReceived, [self](ICoreWebView2 *, ICoreWebView2WebMessageReceivedEventArgs *args) -> HRESULT {
            if (!self || !args)
                return S_OK;
            // 页面发的是字符串(JSON 文本)或对象
            LPWSTR text = nullptr;
            QByteArray json;
            if (SUCCEEDED(args->TryGetWebMessageAsString(&text)) && text)
                json = takeString(text).toUtf8();
            else if (SUCCEEDED(args->get_WebMessageAsJson(&text)) && text)
                json = takeString(text).toUtf8();
            QJsonParseError error;
            const QJsonDocument doc = QJsonDocument::fromJson(json, &error);
            if (error.error == QJsonParseError::NoError && doc.isObject()) {
                const QJsonObject payload = doc.object();
                QMetaObject::invokeMethod(self, [self, payload] {
                    if (self)
                        emit self->bridgeMessageReceived(payload);
                }, Qt::QueuedConnection);
            }
            return S_OK;
        });
    impl->webview->add_WebMessageReceived(message.get(), &token);

    // 外部网址：没开网络权限的一律不让进；开了的主页面只进白名单里的域名(跟 macOS 版一样)
    auto checkNavigation = [self](bool mainFrame, ICoreWebView2NavigationStartingEventArgs *args) -> HRESULT {
        if (!self || !args)
            return S_OK;
        LPWSTR uri = nullptr;
        if (FAILED(args->get_Uri(&uri)))
            return S_OK;
        const QUrl url(takeString(uri));
        const QString scheme = url.scheme().toLower();
        const QString host = url.host().toLower();
        const bool isVirtual = host.endsWith(QLatin1String(kVirtualDomain));
        const bool isLoopback = scheme == QLatin1String("http") && (host == QLatin1String("127.0.0.1") || host == QLatin1String("localhost"));
        const bool external = !isVirtual && !isLoopback && (scheme == QLatin1String("http") || scheme == QLatin1String("https"));
        if (external && (!self->m_networkAllowed || (mainFrame && !self->isHostPermitted(url.host()))))
            args->put_Cancel(TRUE);
        return S_OK;
    };
    CallbackRef<ICoreWebView2NavigationStartingEventHandler, ICoreWebView2 *, ICoreWebView2NavigationStartingEventArgs *> navigation(
        kNavigationStarting, [checkNavigation](ICoreWebView2 *, ICoreWebView2NavigationStartingEventArgs *args) {
            return checkNavigation(true, args);
        });
    impl->webview->add_NavigationStarting(navigation.get(), &token);
    CallbackRef<ICoreWebView2NavigationStartingEventHandler, ICoreWebView2 *, ICoreWebView2NavigationStartingEventArgs *> frameNavigation(
        kNavigationStarting, [checkNavigation](ICoreWebView2 *, ICoreWebView2NavigationStartingEventArgs *args) {
            return checkNavigation(false, args);
        });
    impl->webview->add_FrameNavigationStarting(frameNavigation.get(), &token);

    // target="_blank" / 新窗口：在同一个视图里打开，不弹空白窗口
    CallbackRef<ICoreWebView2NewWindowRequestedEventHandler, ICoreWebView2 *, ICoreWebView2NewWindowRequestedEventArgs *> newWindow(
        kNewWindowRequested, [self](ICoreWebView2 *, ICoreWebView2NewWindowRequestedEventArgs *args) -> HRESULT {
            if (!self || !args || !self->m_impl->webview)
                return S_OK;
            args->put_Handled(TRUE);
            LPWSTR uri = nullptr;
            if (SUCCEEDED(args->get_Uri(&uri)) && uri) {
                const std::wstring target = wide(takeString(uri));
                self->m_impl->webview->Navigate(target.c_str());
            }
            return S_OK;
        });
    impl->webview->add_NewWindowRequested(newWindow.get(), &token);

    CallbackRef<ICoreWebView2SourceChangedEventHandler, ICoreWebView2 *, ICoreWebView2SourceChangedEventArgs *> source(
        kSourceChanged, [self](ICoreWebView2 *, ICoreWebView2SourceChangedEventArgs *) -> HRESULT {
            if (self) {
                const QUrl url = self->currentUrl();
                QMetaObject::invokeMethod(self, [self, url] {
                    if (self)
                        emit self->urlChanged(url);
                }, Qt::QueuedConnection);
            }
            return S_OK;
        });
    impl->webview->add_SourceChanged(source.get(), &token);

    CallbackRef<ICoreWebView2DocumentTitleChangedEventHandler, ICoreWebView2 *, IUnknown *> title(
        kTitleChanged, [self](ICoreWebView2 *view, IUnknown *) -> HRESULT {
            LPWSTR text = nullptr;
            if (self && view && SUCCEEDED(view->get_DocumentTitle(&text))) {
                const QString t = takeString(text);
                if (!t.isEmpty())
                    QMetaObject::invokeMethod(self, [self, t] {
                        if (self)
                            emit self->titleChanged(t);
                    }, Qt::QueuedConnection);
            }
            return S_OK;
        });
    impl->webview->add_DocumentTitleChanged(title.get(), &token);

    CallbackRef<ICoreWebView2NavigationCompletedEventHandler, ICoreWebView2 *, ICoreWebView2NavigationCompletedEventArgs *> completed(
        kNavigationCompleted, [self](ICoreWebView2 *, ICoreWebView2NavigationCompletedEventArgs *) -> HRESULT {
            if (self) {
                const QUrl url = self->currentUrl();
                QMetaObject::invokeMethod(self, [self, url] {
                    if (!self)
                        return;
                    emit self->urlChanged(url);
                    emit self->pageLoaded();
                }, Qt::QueuedConnection);
            }
            return S_OK;
        });
    impl->webview->add_NavigationCompleted(completed.get(), &token);

    // 本地页面：<host>.velixtile.invalid 的请求全部在这里回
    impl->webview->AddWebResourceRequestedFilter(L"https://*.velixtile.invalid/*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
    CallbackRef<ICoreWebView2WebResourceRequestedEventHandler, ICoreWebView2 *, ICoreWebView2WebResourceRequestedEventArgs *> resources(
        kWebResourceRequested, [self](ICoreWebView2 *, ICoreWebView2WebResourceRequestedEventArgs *args) -> HRESULT {
            if (self && args)
                self->serveVirtualRequest(args);
            return S_OK;
        });
    impl->webview->add_WebResourceRequested(resources.get(), &token);

    CallbackRef<ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler, HRESULT, LPCWSTR> shimAdded(
        kAddScriptCompleted, [self](HRESULT result, LPCWSTR id) -> HRESULT {
            if (self && SUCCEEDED(result) && id)
                self->m_impl->shimScriptId = id;
            return S_OK;
        });
    impl->webview->AddScriptToExecuteOnDocumentCreated(kBridgeShim, shimAdded.get());

    if (!impl->pendingUserAgent.isNull())
        setCustomUserAgent(impl->pendingUserAgent);
    // 创建期间原生窗口可能重建过
    impl->controller->put_ParentWindow(reinterpret_cast<HWND>(impl->native->winId()));
    impl->native->onGeometry();
    impl->controller->put_IsVisible(impl->native->isVisible() ? TRUE : FALSE);
    if (impl->pendingLoad) {
        const auto load = std::move(impl->pendingLoad);
        impl->pendingLoad = nullptr;
        load();
    }
}

void WebViewHost::serveVirtualRequest(void *argsPtr)
{
    auto *args = static_cast<ICoreWebView2WebResourceRequestedEventArgs *>(argsPtr);
    ICoreWebView2WebResourceRequest *request = nullptr;
    if (FAILED(args->get_Request(&request)) || !request)
        return;
    LPWSTR uriText = nullptr;
    request->get_Uri(&uriText);
    const QUrl url(takeString(uriText));
    LPWSTR methodText = nullptr;
    request->get_Method(&methodText);
    const bool isHead = takeString(methodText).compare(QLatin1String("HEAD"), Qt::CaseInsensitive) == 0;
    QString rangeHeader;
    ICoreWebView2HttpRequestHeaders *headers = nullptr;
    if (SUCCEEDED(request->get_Headers(&headers)) && headers) {
        LPWSTR value = nullptr;
        if (SUCCEEDED(headers->GetHeader(L"Range", &value)))
            rangeHeader = takeString(value);
        headers->Release();
    }
    request->Release();

    QByteArray body;
    QString mime = QStringLiteral("text/plain; charset=utf-8");
    int status = 404;
    QStringList extraHeaders;
    const QString label = url.host().toLower().chopped(int(sizeof(kVirtualDomain) - 1));
    static constexpr const char kStreamPrefix[] = "/__velix_stream__/";

    if (url.path().startsWith(QLatin1String(kStreamPrefix))) {
        // 大文件按段读(跟 macOS 版一样每次最多 4 MB)
        const QString key = QUrl::fromPercentEncoding(url.path().mid(int(sizeof(kStreamPrefix) - 1)).toUtf8());
        const QString diskPath = resolveStreamFile(key);
        QFile f(diskPath);
        if (!diskPath.isEmpty() && f.open(QIODevice::ReadOnly)) {
            const qint64 total = f.size();
            constexpr qint64 kMaxChunk = 4LL * 1024 * 1024;
            qint64 start = 0;
            qint64 end = total - 1;
            bool hasRange = false;
            if (rangeHeader.startsWith(QLatin1String("bytes="), Qt::CaseInsensitive)) {
                const QString spec = rangeHeader.mid(6).section(QLatin1Char(','), 0, 0).trimmed();
                const int dash = spec.indexOf(QLatin1Char('-'));
                bool okLeft = false;
                bool okRight = false;
                const qint64 left = spec.left(dash).trimmed().toLongLong(&okLeft);
                const qint64 right = spec.mid(dash + 1).trimmed().toLongLong(&okRight);
                if (dash >= 0 && okLeft) {
                    start = left;
                    end = okRight ? right : qMin(total - 1, start + kMaxChunk - 1);
                    hasRange = true;
                } else if (dash == 0 && okRight && right > 0) {
                    start = qMax<qint64>(0, total - right);
                    hasRange = true;
                }
            }
            mime = mimeTypeForRelativePath(diskPath);
            extraHeaders << QStringLiteral("Accept-Ranges: bytes");
            if (total == 0) {
                status = 200;
            } else if (hasRange && (start < 0 || start >= total || end < start)) {
                status = 416;
                extraHeaders << QStringLiteral("Content-Range: bytes */%1").arg(total);
            } else {
                end = qMin(total - 1, end);
                if (hasRange)
                    end = qMin(end, start + kMaxChunk - 1);
                status = hasRange ? 206 : 200;
                if (hasRange)
                    extraHeaders << QStringLiteral("Content-Range: bytes %1-%2/%3").arg(start).arg(end).arg(total);
                if (!isHead && f.seek(start))
                    body = f.read(end - start + 1);
            }
        }
    } else if (label == QLatin1String(kInlineHost)) {
        // setHtml 的页面
        if (url.path() == QLatin1String("/index.html")) {
            body = (m_networkAllowed ? m_impl->inlineHtml : applyOfflineCsp(m_impl->inlineHtml)).toUtf8();
            mime = QStringLiteral("text/html; charset=utf-8");
            status = 200;
        }
    } else {
        const QUrl local(QStringLiteral("velix-tile://%1%2").arg(m_impl->hostLabels.value(label, label), url.path()));
        resolveLocalAsset(local, &body, &mime, &status);
    }

    ICoreWebView2Environment *env = sharedEnvironment().env;
    if (!env)
        return;
    IStream *stream = nullptr;
    if (!body.isEmpty()) {
        HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, SIZE_T(body.size()));
        if (memory) {
            memcpy(GlobalLock(memory), body.constData(), size_t(body.size()));
            GlobalUnlock(memory);
            if (FAILED(CreateStreamOnHGlobal(memory, TRUE, &stream)))
                GlobalFree(memory);
        }
    }
    QStringList headerLines{QStringLiteral("Content-Type: %1").arg(mime), QStringLiteral("Cache-Control: no-store"),
                            QStringLiteral("Access-Control-Allow-Origin: *")};
    headerLines += extraHeaders;
    const char *reason = status == 200 ? "OK" : status == 206 ? "Partial Content" : status == 403 ? "Forbidden"
                       : status == 416 ? "Range Not Satisfiable" : "Not Found";
    ICoreWebView2WebResourceResponse *response = nullptr;
    if (SUCCEEDED(env->CreateWebResourceResponse(stream, status, wide(QString::fromLatin1(reason)).c_str(),
                                                 wide(headerLines.join(QStringLiteral("\r\n"))).c_str(), &response))
        && response) {
        args->put_Response(response);
        response->Release();
    }
    releaseCom(stream);
}

WebViewHost::~WebViewHost()
{
    if (!m_impl)
        return;
    m_impl->closed = true;
    if (m_impl->webview) {
        m_impl->webview->ExecuteScript(L"document.querySelectorAll('video,audio').forEach(function(m){try{m.pause();}catch(e){}});",
                                       nullptr);
        m_impl->webview->Stop();
    }
    if (m_impl->controller)
        m_impl->controller->Close();
    releaseCom(m_impl->webview);
    releaseCom(m_impl->controller);
    m_impl->native->onGeometry = nullptr;
    m_impl->native->onVisible = nullptr;
    m_impl->native->onFocus = nullptr;
    m_impl->native->onWindowChanged = nullptr;
    delete m_impl;
    m_impl = nullptr;
}

bool WebViewHost::isSupported()
{
    return true;
}

bool WebViewHost::setNativeViewOpacity(QWidget *widget, double opacity)
{
    if (!widget || !widget->testAttribute(Qt::WA_NativeWindow))
        return false;
    const HWND hwnd = reinterpret_cast<HWND>(widget->winId());
    if (!hwnd)
        return false;
    // 子窗口也能分层(Windows 8 起)：第一次用时加上 WS_EX_LAYERED，之后只改透明度
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (!(style & WS_EX_LAYERED))
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style | WS_EX_LAYERED);
    const BYTE alpha = BYTE(qRound(qBound(0.0, opacity, 1.0) * 255));
    return SetLayeredWindowAttributes(hwnd, 0, alpha, LWA_ALPHA) != FALSE;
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

void WebViewHost::setCustomUserAgent(const QString &ua)
{
    if (!m_impl)
        return;
    if (!m_impl->ready()) {
        m_impl->pendingUserAgent = ua.isNull() ? QString(QLatin1String("")) : ua;
        return;
    }
    const QString trimmed = ua.trimmed();
    // desktop：Windows 上就是 WebView2 自己的(Edge)
    const QString value = trimmed == QLatin1String("mobile") ? QString::fromLatin1(kMobileUa)
                        : trimmed.isEmpty() || trimmed == QLatin1String("desktop") ? m_impl->defaultUserAgent
                                                                                   : trimmed;
    ICoreWebView2Settings *settings = nullptr;
    if (SUCCEEDED(m_impl->webview->get_Settings(&settings)) && settings) {
        if (auto *settings2 = queryCom<ICoreWebView2Settings2>(settings, kSettings2)) {
            settings2->put_UserAgent(wide(value).c_str());
            settings2->Release();
        }
        settings->Release();
    }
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
    if (!m_impl)
        return;
    // 有外部网址当基准的，直接把内容当这个网址的页面不行(WebView2 没有这个接口)：都挂在本地域名下
    Q_UNUSED(baseUrl);
    m_impl->inlineHtml = html;
    ++m_impl->inlineSeq;
    QUrl url(QStringLiteral("https://%1%2/index.html").arg(QLatin1String(kInlineHost), QLatin1String(kVirtualDomain)));
    url.setQuery(QStringLiteral("_v=%1").arg(m_impl->inlineSeq));
    loadUrl(url, bootstrapScript);
}

void WebViewHost::loadUrl(const QUrl &url, const QString &bootstrapScript)
{
    if (!m_impl || !url.isValid())
        return;
    QUrl target = url;
    if (url.scheme() == QLatin1String("velix-tile")) {
        const QString label = virtualLabel(url.host());
        m_impl->hostLabels.insert(label, url.host());
        target = QUrl();
        target.setScheme(QStringLiteral("https"));
        target.setHost(label + QLatin1String(kVirtualDomain));
        target.setPath(url.path().isEmpty() ? QStringLiteral("/") : url.path());
        target.setQuery(url.query());
        target.setFragment(url.fragment());
    }
    m_impl->lastUrl = url;
    QPointer<WebViewHost> self(this);
    auto load = [self, target, bootstrapScript] {
        if (!self || !self->m_impl->ready())
            return;
        Impl *impl = self->m_impl;
        if (!impl->bootstrapScriptId.empty()) {
            impl->webview->RemoveScriptToExecuteOnDocumentCreated(impl->bootstrapScriptId.c_str());
            impl->bootstrapScriptId.clear();
        }
        const std::wstring address = wide(target.toString(QUrl::FullyEncoded));
        if (bootstrapScript.isEmpty()) {
            impl->webview->Navigate(address.c_str());
            return;
        }
        // 先装好启动脚本再打开页面(装脚本是异步的)
        CallbackRef<ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler, HRESULT, LPCWSTR> added(
            kAddScriptCompleted, [self, address](HRESULT result, LPCWSTR id) -> HRESULT {
                if (!self || !self->m_impl->ready())
                    return S_OK;
                if (SUCCEEDED(result) && id)
                    self->m_impl->bootstrapScriptId = id;
                self->m_impl->webview->Navigate(address.c_str());
                return S_OK;
            });
        impl->webview->AddScriptToExecuteOnDocumentCreated(wide(bootstrapScript).c_str(), added.get());
    };
    if (m_impl->ready())
        load();
    else
        m_impl->pendingLoad = load;
}

void WebViewHost::evaluateJavaScript(const QString &script)
{
    if (!m_impl || !m_impl->ready() || script.isEmpty())
        return;
    m_impl->webview->ExecuteScript(wide(script).c_str(), nullptr);
}

void WebViewHost::goBack()
{
    if (m_impl && m_impl->ready())
        m_impl->webview->GoBack();
}

void WebViewHost::goForward()
{
    if (m_impl && m_impl->ready())
        m_impl->webview->GoForward();
}

void WebViewHost::reload()
{
    if (m_impl && m_impl->ready())
        m_impl->webview->Reload();
}

void WebViewHost::stopLoading()
{
    if (m_impl && m_impl->ready())
        m_impl->webview->Stop();
}

void WebViewHost::clearSandboxData()
{
    if (!m_impl || !m_impl->ready())
        return;
    auto *view13 = queryCom<ICoreWebView2_13>(m_impl->webview, kWebView13);
    if (!view13)
        return;
    ICoreWebView2Profile *profile = nullptr;
    if (SUCCEEDED(view13->get_Profile(&profile)) && profile) {
        if (auto *profile2 = queryCom<ICoreWebView2Profile2>(profile, kProfile2)) {
            CallbackRef<ICoreWebView2ClearBrowsingDataCompletedHandler, HRESULT> done(
                kClearDataCompleted, [](HRESULT) -> HRESULT { return S_OK; });
            profile2->ClearBrowsingDataAll(done.get());
            profile2->Release();
        }
        profile->Release();
    }
    view13->Release();
}

QUrl WebViewHost::currentUrl() const
{
    if (!m_impl)
        return {};
    if (!m_impl->ready())
        return m_impl->lastUrl;
    LPWSTR source = nullptr;
    if (FAILED(m_impl->webview->get_Source(&source)))
        return m_impl->lastUrl;
    QUrl url(takeString(source));
    // 本地页面换回 velix-tile:// 的样子(跟 macOS 版一样)
    const QString host = url.host().toLower();
    if (host.endsWith(QLatin1String(kVirtualDomain))) {
        const QString label = host.chopped(int(sizeof(kVirtualDomain) - 1));
        if (label == QLatin1String(kInlineHost))
            return m_impl->lastUrl;
        url.setScheme(QStringLiteral("velix-tile"));
        url.setHost(m_impl->hostLabels.value(label, label));
    }
    return url;
}
