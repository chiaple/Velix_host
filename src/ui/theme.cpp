#include "ui/theme.h"
#include "data/configbundle.h"

#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QOperatingSystemVersion>
#include <QTransform>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPalette>
#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QDialogButtonBox>
#include <QLineEdit>
#include <QPushButton>
#include <QPointer>
#include <QProxyStyle>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QStyle>
#include <QStyleFactory>
#include <QStyleHints>
#include <QTimer>
#include <QWidget>
#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>
#include <cmath>
#include <array>

namespace Theme {

// 上过色的图标按「名字 + 颜色 + 大小」缓存：列表里几千行用同一个图标时只栅格化一次。换主题(颜色重算)时清空
static QHash<QString, QIcon> &iconCache()
{
    static QHash<QString, QIcon> cache;
    return cache;
}

static QIcon makeIcon(const QString &name, const QString &colorKey, int size, const QString &hoverColorKey);

namespace {

// 在 Fusion 风格上改一点点。QProxyStyle 是「包一层」的风格：没改的都交给里面那个风格(Fusion)去做。
// pixelMetric 是风格里的虚函数(virtual)：子类重写(override)以后，Qt 问尺寸时就调到我们这个版本，
// 跟 STM32 HAL 里重写 __weak 回调函数有点像
class VelixStyle : public QProxyStyle
{
public:
    using QProxyStyle::QProxyStyle;  // 构造函数直接用父类的

    int pixelMetric(PixelMetric metric, const QStyleOption *option, const QWidget *widget) const override
    {
        // 顶部工具栏放不下时，最右边会出现一个「»」按钮，点开显示放不下的控件。
        // Fusion 里它只有 12 像素宽，几乎看不见；样式表改不了这个宽度，只能在这里改
        if (metric == PM_ToolBarExtensionExtent)
            return 34;
        return QProxyStyle::pixelMetric(metric, option, widget);
    }

    void polish(QWidget *widget) override
    {
        QProxyStyle::polish(widget);
        // 数字框里的字是框里内嵌的输入框画的，样式表的 padding 管不到它，字会贴着左边框。
        // 给它左边留白，跟下拉框、输入框里的字对齐
        if (qobject_cast<QAbstractSpinBox *>(widget)) {
            if (auto *edit = widget->findChild<QLineEdit *>(QString(), Qt::FindDirectChildrenOnly))
                edit->setTextMargins(6, 0, 0, 0);
        }
        // 统一对话框主确认按钮的主色调（未单独指定 role 的确定/保存/打开按钮）
        if (auto *box = qobject_cast<QDialogButtonBox *>(widget)) {
            for (QAbstractButton *button : box->buttons()) {
                const auto standard = box->standardButton(button);
                if ((standard == QDialogButtonBox::Ok || standard == QDialogButtonBox::Save
                     || standard == QDialogButtonBox::Open)
                    && !button->property("role").isValid()) {
                    button->setProperty("role", QStringLiteral("primary"));
                    QTimer::singleShot(0, button, [button] { Theme::repolish(button); });
                }
            }
        }
    }
};

const QString kSettingsKey = QStringLiteral("appearance");

// 这几个变量只在这个文件里用，相当于 C 里的 static 全局变量
QApplication *g_app = nullptr;
Settings g_settings;
bool g_glassReady = false;  // 见 theme.h 里 glassReady 的说明
QHash<QString, QColor> g_current;  // 现在这套配色里每个颜色的最终值(默认值 + 用户改过的)
QString g_backgroundPath;          // 背景图是从哪读的、转了多少度，都没变就不重读
int g_backgroundRotation = 0;

// 背景图，读一次存着。QPixmap 必须在 QApplication 建好之后才能创建，
// 不能写成全局变量(全局变量在 main 之前就构造了，程序一启动就崩)，所以放在函数里，第一次用到时才创建
QPixmap &background()
{
    static QPixmap pixmap;
    return pixmap;
}

QString modeName(Mode mode)
{
    switch (mode) {
    case Mode::Light:
        return QStringLiteral("light");
    case Mode::System:
        return QStringLiteral("system");
    case Mode::Dark:
        break;
    }
    return QStringLiteral("dark");
}

// 颜色存进 JSON：不透明的写 #rrggbb，半透明的写 #aarrggbb
QString colorName(const QColor &color)
{
    return color.name(color.alpha() == 255 ? QColor::HexRgb : QColor::HexArgb);
}

// 颜色写进样式表：不透明的写 #rrggbb，半透明的写 rgba(r, g, b, 0.15)(样式表不认 #aarrggbb)
QString cssColor(const QColor &color)
{
    if (color.alpha() == 255)
        return color.name(QColor::HexRgb);
    return QStringLiteral("rgba(%1, %2, %3, %4)")
        .arg(color.red())
        .arg(color.green())
        .arg(color.blue())
        .arg(QString::number(color.alphaF(), 'g', 2));
}

QHash<QString, QColor> colorsFromJson(const QJsonObject &json)
{
    QHash<QString, QColor> colors;
    for (auto it = json.begin(); it != json.end(); ++it) {
        const QColor color = QColor::fromString(it.value().toString());
        if (color.isValid())
            colors.insert(it.key(), color);
    }
    return colors;
}

QJsonObject colorsToJson(const QHash<QString, QColor> &colors)
{
    QJsonObject json;
    for (auto it = colors.begin(); it != colors.end(); ++it)
        json.insert(it.key(), colorName(it.value()));
    return json;
}

// 让系统画的部分(macOS / Windows 的窗口标题栏)也跟着程序的白天 / 夜间走。
// 不设的话，程序选了夜间而系统是浅色模式时，标题栏还是白的，跟下面的深色界面接不上。
// 要 Qt 6.8 以上(setColorScheme 是 6.8 新加的)
void syncSystemColorScheme()
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    // 模式没变就不再告诉系统：Windows 上每设一次都会让所有窗口收到一次样式变化、全部控件重新套样式，
    // 拖「流动速度」这种跟配色无关的滑条时也会(tst_theme lightweightThemeChanges 在 Windows 上就是这样失败的)
    static int applied = -1;
    if (int(g_settings.mode) == applied)
        return;
    applied = int(g_settings.mode);
    QStyleHints *hints = QGuiApplication::styleHints();
    switch (g_settings.mode) {
    case Mode::Dark:
        hints->setColorScheme(Qt::ColorScheme::Dark);
        break;
    case Mode::Light:
        hints->setColorScheme(Qt::ColorScheme::Light);
        break;
    case Mode::System:
        hints->unsetColorScheme();  // 交还给系统，isDark() 读到的才是系统真正的设置
        break;
    }
#endif
}

// 按现在的设置算出每个颜色的最终值，套上调色板和样式表
void rebuild()
{
    iconCache().clear();
    // 先同步标题栏：切到「跟随系统」时要先交还给系统，下面 isDark() 才读得到系统的设置。
    // 同步时会发 colorSchemeChanged，apply() 里接了它会再调 rebuild，用 rebuilding 挡住重入
    static bool rebuilding = false;
    if (rebuilding)
        return;
    rebuilding = true;
    syncSystemColorScheme();
    rebuilding = false;

    const bool dark = isDark();
    const QHash<QString, QColor> &overrides = dark ? g_settings.dark : g_settings.light;
    g_current.clear();
    for (const ColorInfo &info : colorInfos())
        g_current.insert(info.key, resolvedColor(info.key, overrides, dark));

    // 背景图：路径变了才重新读
    if (g_backgroundPath != g_settings.backgroundImage || g_backgroundRotation != g_settings.imageRotation) {
        g_backgroundPath = g_settings.backgroundImage;
        g_backgroundRotation = g_settings.imageRotation;
        background() = g_backgroundPath.isEmpty() ? QPixmap() : loadImage(g_backgroundPath, g_backgroundRotation);
    }

    // 几个不让用户直接改、跟着别的颜色算出来的：
    //   popupBg：右键菜单、下拉列表的底色，跟面板一样但总是不透明(弹出窗口半透明会透出黑底)
    //   mainWindowBg：主窗口底色，有背景图或毛玻璃时透明(图由 MainWindow 自己画，毛玻璃由系统画在窗口底下)
    QColor popup = g_current.value(QStringLiteral("surfaceBg"));
    popup.setAlpha(255);
    g_current.insert(QStringLiteral("popupBg"), popup);
    //   inputSolidBg：表格里改名时弹出的输入框底色，跟输入框一样但总是不透明。
    //   输入框是直接盖在格子上面的，面板不透明度调低后它变透明，底下格子里原来的名字就透出来，跟输入的字叠在一起
    QColor inputSolid = g_current.value(QStringLiteral("inputBg"));
    inputSolid.setAlpha(255);
    g_current.insert(QStringLiteral("inputSolidBg"), inputSolid);
    const bool seeThrough = g_settings.ambientBackground || !background().isNull() || glassActive();
    g_current.insert(QStringLiteral("mainWindowBg"),
                     seeThrough ? QColor(Qt::transparent) : g_current.value(QStringLiteral("windowBg")));
    //   rowHoverBg：列表行悬停的极淡半透明微亮(夜间柔白、白天极浅灰)，在深色 / 流光 / 背景图上都不会发黑
    g_current.insert(QStringLiteral("rowHoverBg"),
                     dark ? QColor(255, 255, 255, 14) : QColor(15, 23, 42, 11));

    // 有背景图或毛玻璃时，控件和面板按各自的「不透明度」变成半透明，透出底下的图 / 毛玻璃。
    // 颜色本身的不透明度(取色时的 Alpha)再乘上滑条的值：两个都是 100% 才完全不透明
    if (seeThrough) {
        const double tile = qBound(0, g_settings.tileOpacity, 100) / 100.0;
        const double panel = qBound(0, g_settings.panelOpacity, 100) / 100.0;
        for (auto it = g_current.begin(); it != g_current.end(); ++it) {
            const OpacityGroup group = opacityGroup(it.key());
            if (group != OpacityGroup::None)
                it->setAlphaF(it->alphaF() * (group == OpacityGroup::Tile ? tile : panel));
        }
    }

    if (!g_app)
        return;

    // 调色板：样式表没覆盖到的地方(右键菜单、选中文字、禁用状态)用这里的颜色
    QPalette palette;
    palette.setColor(QPalette::Window, color(QStringLiteral("windowBg")));
    palette.setColor(QPalette::WindowText, color(QStringLiteral("text")));
    palette.setColor(QPalette::Base, color(QStringLiteral("inputBg")));
    palette.setColor(QPalette::AlternateBase, color(QStringLiteral("surfaceBg")));
    palette.setColor(QPalette::Text, color(QStringLiteral("text")));
    palette.setColor(QPalette::Button, color(QStringLiteral("buttonBg")));
    palette.setColor(QPalette::ButtonText, color(QStringLiteral("text")));
    palette.setColor(QPalette::Highlight, color(QStringLiteral("accent")));
    palette.setColor(QPalette::HighlightedText, color(QStringLiteral("onAccent")));
    palette.setColor(QPalette::ToolTipBase, color(QStringLiteral("buttonBg")));
    palette.setColor(QPalette::ToolTipText, color(QStringLiteral("text")));
    palette.setColor(QPalette::PlaceholderText, color(QStringLiteral("disabledText")));
    palette.setColor(QPalette::Link, color(QStringLiteral("accent")));

    const QColor disabled = color(QStringLiteral("disabledText"));
    palette.setColor(QPalette::Disabled, QPalette::WindowText, disabled);
    palette.setColor(QPalette::Disabled, QPalette::Text, disabled);
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, disabled);
    if (g_app->palette() != palette)
        g_app->setPalette(palette);

    // 样式表：把 @名字 换成颜色。":/" 开头的路径是编进程序里的资源文件(见 CMakeLists.txt 的 qt_add_resources)
    QFile file(QStringLiteral(":/style/theme.qss"));
    if (!file.open(QIODevice::ReadOnly))
        return;
    QString qss = QString::fromUtf8(file.readAll());
    // 正则表达式：@ 后面跟一串字母数字，比如 @accentHover。整串一起换，不会把 @accentHover 当成 @accent + Hover
    static const QRegularExpression token(QStringLiteral("@([A-Za-z0-9]+)"));
    QString result;
    qsizetype last = 0;
    for (const QRegularExpressionMatch &match : token.globalMatch(qss)) {
        result += QStringView(qss).mid(last, match.capturedStart() - last);
        result += cssColor(color(match.captured(1)));
        last = match.capturedEnd();
    }
    result += QStringView(qss).mid(last);
    // 重新设样式表时，Qt 会把所有控件重新套一遍样式、重画一遍
    if (g_app->styleSheet() != result)
        g_app->setStyleSheet(result);

    emit notifier()->changed();
}

} // namespace

const QList<ColorInfo> &colorInfos()
{
    // 函数里的 static 变量：第一次调用时读一次文件，以后直接用(像单片机里只初始化一次的查找表)
    static const QList<ColorInfo> infos = [] {
        QList<ColorInfo> list;
        QFile file(QStringLiteral(":/style/colors.json"));
        if (!file.open(QIODevice::ReadOnly))
            return list;
        const QJsonArray groups = QJsonDocument::fromJson(file.readAll()).object().value("groups").toArray();
        for (const QJsonValue &groupValue : groups) {
            const QJsonObject group = groupValue.toObject();
            const QString groupName = group.value("name").toString();
            for (const QJsonValue &colorValue : group.value("colors").toArray()) {
                const QJsonObject entry = colorValue.toObject();
                list.append({entry.value("key").toString(), entry.value("label").toString(), groupName,
                             QColor::fromString(entry.value("dark").toString()),
                             QColor::fromString(entry.value("light").toString())});
            }
        }
        return list;
    }();
    return infos;
}

QColor resolvedColor(const QString &key, const QHash<QString, QColor> &overrides, bool dark)
{
    if (overrides.contains(key))
        return overrides.value(key);
    // 顶部工具栏原来跟「面板」共用一个颜色，后来才单独拿出来：没单独改过它、但改过「面板」的，
    // 继续跟着「面板」，升级后顶部栏不会突然变色
    if (key == QLatin1String("toolbarBg") && overrides.contains(QStringLiteral("surfaceBg")))
        return overrides.value(QStringLiteral("surfaceBg"));
    for (const ColorInfo &info : colorInfos()) {
        if (info.key == key)
            return dark ? info.dark : info.light;
    }
    return {};
}

OpacityGroup opacityGroup(const QString &key)
{
    if (key == QLatin1String("tileBg") || key == QLatin1String("plotBg"))
        return OpacityGroup::Tile;
    if (key == QLatin1String("toolbarBg") || key == QLatin1String("surfaceBg")
        || key == QLatin1String("inputBg") || key == QLatin1String("aiCanvas"))
        return OpacityGroup::Panel;
    return OpacityGroup::None;
}

QJsonObject Settings::toJson() const
{
    return {{"mode", modeName(mode)},
            {"dark", colorsToJson(dark)},
            {"light", colorsToJson(light)},
            {"glass", systemGlass},
            {"background", QJsonObject{{"image", backgroundImage},
                                       {"ambient", ambientBackground},
                                       {"ambientMotion", ambientMotion},
                                       {"ambientSpeed", ambientSpeed},
                                       {"ambientStrength", ambientStrength},
                                       {"rotation", imageRotation},
                                       {"crop", QJsonArray{imageCrop.x(), imageCrop.y(), imageCrop.width(), imageCrop.height()}},
                                       {"dim", imageDim},
                                       {"blur", imageBlur},
                                       {"tileOpacity", tileOpacity},
                                       {"panelOpacity", panelOpacity},
                                       // 旧版本只认一个 cardOpacity：拿到新版本导出的文件时用面板的值
                                       {"cardOpacity", panelOpacity}}}};
}

Settings Settings::fromJson(const QJsonObject &json)
{
    Settings settings;
    const QString mode = json.value("mode").toString();
    if (mode == QLatin1String("light"))
        settings.mode = Mode::Light;
    else if (mode == QLatin1String("system"))
        settings.mode = Mode::System;
    // 2026-11 试过「风格」(科幻 HUD)又撤掉了。那时选了别的风格，默认风格下自己调的颜色存在
    // otherStyles.default 里，dark / light 是那个风格的：拿回默认风格的，用户调的颜色不丢
    QJsonObject colors = json;
    const QString style = json.value("style").toString();
    if (!style.isEmpty() && style != QLatin1String("default")) {
        const QJsonObject saved = json.value("otherStyles").toObject().value("default").toObject();
        colors = saved;  // 没存过(一直没调过颜色)就是空的 = 全用默认颜色
    }
    settings.dark = colorsFromJson(colors.value("dark").toObject());
    settings.light = colorsFromJson(colors.value("light").toObject());
    settings.systemGlass = json.value("glass").toBool(settings.systemGlass);
    // 背景日志(老设置没有这一项：关着)
    // 老版本存的 "backgroundLog"(背景日志，已删)不再读，留在文件里也不影响
    const QJsonObject background = json.value("background").toObject();
    settings.ambientBackground = background.value("ambient").toBool(false);
    settings.ambientMotion = background.value("ambientMotion").toBool(true);
    settings.ambientSpeed = qBound(10, background.value("ambientSpeed").toInt(50), 100);
    settings.ambientStrength = qBound(0, background.value("ambientStrength").toInt(65), 100);
    settings.backgroundImage = background.value("image").toString();
    settings.imageRotation = ((background.value("rotation").toInt() / 90) % 4 + 4) % 4 * 90;  // 只认 0 / 90 / 180 / 270
    const QJsonArray crop = background.value("crop").toArray();
    if (crop.size() == 4) {
        const QRectF rect(crop[0].toDouble(), crop[1].toDouble(), crop[2].toDouble(), crop[3].toDouble());
        // 只认落在整张图范围里的框，存坏了就当没裁剪
        if (!rect.isEmpty() && QRectF(0, 0, 1, 1).adjusted(-1e-6, -1e-6, 1e-6, 1e-6).contains(rect))
            settings.imageCrop = rect;
    }
    settings.imageDim = qBound(0, background.value("dim").toInt(settings.imageDim), 90);
    settings.imageBlur = qBound(0, background.value("blur").toInt(settings.imageBlur), 30);
    // 旧版本的文件只有一个 cardOpacity(控件和面板共用)：两个都用它，升级后外观不变
    const int legacy = background.value("cardOpacity").toInt(settings.tileOpacity);
    settings.tileOpacity = qBound(0, background.value("tileOpacity").toInt(legacy), 100);
    settings.panelOpacity = qBound(0, background.value("panelOpacity").toInt(legacy), 100);
    return settings;
}

QJsonObject defaultAppearance()
{
    // assets/defaults/default.velix：跟「配置 → 导出」同一个格式，取其中的 appearance 部分
    QFile file(QStringLiteral(":/defaults/default.velix"));
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return ConfigBundle::parts(QJsonDocument::fromJson(file.readAll()).object(), nullptr)
        .value(ConfigBundle::key(ConfigBundle::Part::Appearance))
        .toObject();
}

void apply(QApplication &app)
{
    g_app = &app;
    // Fusion 是 Qt 自带的跨平台风格，每个系统上画出来都一样，样式表在它上面效果最稳定。
    // macOS 原生风格会忽略一部分样式表规则，混着用反而难看
    app.setStyle(new VelixStyle(QStyleFactory::create(QStringLiteral("Fusion"))));

    // 用户改过外观就用保存的；还没改过(第一次打开)用程序里带的默认配置。
    // 默认配置不写进用户的设置里：以后换了默认值，没改过外观的用户也会跟着换
    const QByteArray saved = QSettings().value(kSettingsKey).toByteArray();
    g_settings = Settings::fromJson(saved.isEmpty() ? defaultAppearance() : QJsonDocument::fromJson(saved).object());
    rebuild();

#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    // 系统切换了深色 / 浅色(macOS 的「外观」设置，或者到点自动切换)：选了「跟随系统」就跟着重新套一遍
    QObject::connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, &app, [] {
        if (g_settings.mode == Mode::System)
            rebuild();
    });
#endif
}

Settings settings()
{
    return g_settings;
}

void setSettings(const Settings &settings, bool save)
{
    g_settings = settings;
    if (save)
        QSettings().setValue(kSettingsKey, QJsonDocument(settings.toJson()).toJson(QJsonDocument::Compact));
    rebuild();
}

bool glassSupported()
{
#ifdef Q_OS_MACOS
    return true;
#elif defined(Q_OS_WIN)
    // Windows 11 22H2 起才有亚克力的接口(见 WinWindow::backdropSupported，这里不 include 界面以外的头文件，直接比版本)
    return QOperatingSystemVersion::current() >= QOperatingSystemVersion(QOperatingSystemVersion::Windows, 10, 0, 22621);
#else
    return false;
#endif
}

void setGlassReady(bool ready)
{
    g_glassReady = ready;
    rebuild();  // 准备好了，毛玻璃要用的半透明颜色才能套上
}

bool glassReady()
{
    return g_glassReady;
}

bool glassActive()
{
    return g_glassReady && g_settings.systemGlass && !g_settings.ambientBackground && background().isNull();
}

bool isDark()
{
    if (g_settings.mode != Mode::System)
        return g_settings.mode == Mode::Dark;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    return QGuiApplication::styleHints()->colorScheme() != Qt::ColorScheme::Light;
#else
    return true;
#endif
}

QPixmap loadImage(const QString &path, int rotation)
{
    // QImageReader 比直接 QPixmap(path) 多一个本事：setAutoTransform 会按照片里记录的方向(EXIF)摆正，
    // 手机竖着拍的照片不会躺着
    QImageReader reader(path);
    reader.setAutoTransform(true);
    QImage image = reader.read();
    if (image.isNull())
        return {};
    if (rotation % 360 != 0)
        image = image.transformed(QTransform().rotate(rotation));
    return QPixmap::fromImage(image);
}

AmbientRequest ambientRequest(double seconds, const QSize &pixelSize)
{
    AmbientRequest request;
    request.pixelSize = pixelSize;
    request.background = color(QStringLiteral("windowBg"));
    const double speed = 0.04 + qBound(10, g_settings.ambientSpeed, 100) * 0.003;
    request.phase = g_settings.ambientMotion ? seconds * speed : 0;
    request.strength = g_settings.ambientStrength;
    for (const auto *key : {"ambientBlue", "ambientViolet", "ambientPink", "ambientTeal"})
        request.glows.append(color(QString::fromLatin1(key)));
    return request;
}
QImage renderAmbientFrame(const AmbientRequest &request)
{
    // 四层柔光始终在小图上用每通道 16 位合成，避免每混合一层就丢失小数精度。
    QImage frame(QSize(384, 240), QImage::Format_RGBA64_Premultiplied);
    frame.fill(request.background);
    QPainter painter(&frame);
    const double t = request.phase;
    for (int i = 0; i < qMin(4, int(request.glows.size())); ++i) {
        const double phase = i * 1.5707963267948966;
        const QPointF center(192 + 165 * std::cos(t + phase), 120 + 105 * std::sin(t * 0.83 + phase));
        QRadialGradient glow(center, 275);
        QColor tint = request.glows[i];
        tint.setAlphaF(tint.alphaF() * qBound(0, request.strength, 100) / 100.0);
        glow.setColorAt(0, tint);
        tint.setAlpha(0);
        glow.setColorAt(1, tint);
        painter.fillRect(frame.rect(), glow);
    }
    painter.end();
    QSize target = request.pixelSize.isEmpty() ? frame.size() : request.pixelSize;
    // 为高 DPI 窗口保留足够细的纹理，同时限制动画的内存和逐像素开销。
    if (target.width() > 1920 || target.height() > 1200)
        target.scale(QSize(1920, 1200), Qt::KeepAspectRatio);
    if (frame.size() != target) frame = frame.scaled(target, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    static const auto noise = [] {
        std::array<quint8, 128 * 128> values{};
        quint32 state = 0x9e3779b9u;
        for (auto &value : values) {
            state ^= state << 13; state ^= state >> 17; state ^= state << 5;
            value = quint8(state >> 24);
        }
        return values;
    }();
    QImage output(target, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < target.height(); ++y) {
        const auto *source = reinterpret_cast<const QRgba64 *>(frame.constScanLine(y));
        auto *out = reinterpret_cast<QRgb *>(output.scanLine(y));
        const auto *threshold = noise.data() + (y & 127) * 128;
        for (int x = 0; x < target.width(); ++x) {
            // 同一阈值用于 RGBA，保持预乘透明度关系，也不引入彩色颗粒。
            // 固定空间噪声仅分散最后一位量化误差；不随帧随机变化，静止时不会闪烁。
            const unsigned d = threshold[x & 127];
            const auto pixel = source[x];
            out[x] = qRgba((unsigned(pixel.red()) + d) / 257, (unsigned(pixel.green()) + d) / 257,
                           (unsigned(pixel.blue()) + d) / 257, (unsigned(pixel.alpha()) + d) / 257);
        }
    }
    return output;
}
QPixmap ambientFrame(double seconds, const QSize &pixelSize)
{
    return QPixmap::fromImage(renderAmbientFrame(ambientRequest(seconds, pixelSize)));
}

const QPixmap &backgroundImage()
{
    return background();
}

QString importBackgroundImage(const QString &sourcePath)
{
    // 存到 macOS 的 ~/Library/Application Support/Velix/VelixHost/ 下面，名字固定叫 background.扩展名
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (!QDir().mkpath(dir))
        return {};
    // 每次换图都用新名字(带时间)：名字不变的话 rebuild 会以为图没换，不重新读
    const QString target = QStringLiteral("%1/background-%2.%3")
                               .arg(dir)
                               .arg(QDateTime::currentMSecsSinceEpoch())
                               .arg(QFileInfo(sourcePath).suffix().toLower());
    if (loadImage(sourcePath).isNull() || !QFile::copy(sourcePath, target))
        return {};
    // 旧的背景图删掉，免得越攒越多
    for (const QFileInfo &old : QDir(dir).entryInfoList({QStringLiteral("background-*")}, QDir::Files)) {
        if (old.absoluteFilePath() != QFileInfo(target).absoluteFilePath()
            && old.absoluteFilePath() != QFileInfo(g_settings.backgroundImage).absoluteFilePath())
            QFile::remove(old.absoluteFilePath());
    }
    return target;
}

QColor color(const QString &key)
{
    if (g_current.isEmpty())
        rebuild();  // 还没 apply 就有人要颜色(比如单独测试某个控件)：先按默认值算一遍
    return g_current.value(key, QColor(Qt::magenta));
}

static QPainterPath sparkle(QPointF c, qreal r)
{
    QPainterPath path;
    const qreal k = r * 0.18;
    path.moveTo(c.x(), c.y() - r);
    path.quadTo(c.x() + k, c.y() - k, c.x() + r, c.y());
    path.quadTo(c.x() + k, c.y() + k, c.x(), c.y() + r);
    path.quadTo(c.x() - k, c.y() + k, c.x() - r, c.y());
    path.quadTo(c.x() - k, c.y() - k, c.x(), c.y() - r);
    return path;
}

QIcon aiIcon(int size)
{
    const qreal dpr = qMax<qreal>(2.0, qApp ? qApp->devicePixelRatio() : 1.0);
    QPixmap pixmap(QSize(size, size) * dpr);
    pixmap.setDevicePixelRatio(dpr);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.scale(size / 18.0, size / 18.0);
    painter.setRenderHint(QPainter::Antialiasing);
    // 气泡右上角留空，让小星在 18 像素下也能和描边分开。
    QPainterPath bubble;
    bubble.moveTo(10.2, 3.5);
    bubble.lineTo(5.0, 3.5);
    bubble.quadTo(1.8, 3.5, 1.8, 6.7);
    bubble.lineTo(1.8, 10.4);
    bubble.quadTo(1.8, 12.7, 3.3, 13.4);
    bubble.lineTo(2.9, 16.3);
    bubble.lineTo(6.5, 13.8);
    bubble.lineTo(11.4, 13.8);
    bubble.quadTo(14.6, 13.8, 14.6, 10.6);
    bubble.lineTo(14.6, 7.8);
    painter.setPen(QPen(Theme::color(QStringLiteral("iconText")), 1.45, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawPath(bubble);

    QLinearGradient gradient(QPointF(12.1, 2.0), QPointF(16.8, 5.8));
    gradient.setColorAt(0.0, Theme::color(QStringLiteral("logBlue")));
    gradient.setColorAt(1.0, Theme::color(QStringLiteral("logPurple")));
    painter.fillPath(sparkle(QPointF(14.5, 3.8), 2.8), gradient);
    return QIcon(pixmap);
}

QIcon icon(const QString &name, const QString &colorKey, int size, const QString &hoverColorKey)
{
    const QString cacheKey = name + QLatin1Char('|') + colorKey + QLatin1Char('|') + QString::number(size)
                             + QLatin1Char('|') + hoverColorKey;
    if (const auto cached = iconCache().constFind(cacheKey); cached != iconCache().cend())
        return *cached;
    const QIcon made = makeIcon(name, colorKey, size, hoverColorKey);
    if (!made.isNull())
        iconCache().insert(cacheKey, made);
    return made;
}

static QIcon makeIcon(const QString &name, const QString &colorKey, int size, const QString &hoverColorKey)
{
    const QIcon source(QStringLiteral(":/style/%1.svg").arg(name));
    // 直接按目标逻辑尺寸和 2× 像素比栅格化，避免在非 2× 屏上把 base 按更大逻辑尺寸绘制导致只裁出左上角
    const QPixmap base = source.pixmap(QSize(size, size), 2.0);
    if (base.isNull())
        return {};
    auto tint = [&base](const QColor &tintColor) {
        QPixmap colored(base.size());
        colored.setDevicePixelRatio(base.devicePixelRatio());
        colored.fill(Qt::transparent);
        QPainter painter(&colored);
        painter.drawPixmap(0, 0, base);
        painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
        painter.fillRect(QRectF(QPointF(0, 0), colored.deviceIndependentSize()), tintColor);
        return colored;
    };
    QIcon result;
    result.addPixmap(tint(color(colorKey)), QIcon::Normal);
    result.addPixmap(tint(color(hoverColorKey.isEmpty() ? QStringLiteral("text") : hoverColorKey)), QIcon::Active);
    result.addPixmap(tint(color(QStringLiteral("disabledText"))), QIcon::Disabled);
    return result;
}

void attachButtonIcon(QAbstractButton *button, const QString &name, const QString &colorKey, int size,
                      const QString &hoverColorKey)
{
    if (!button)
        return;
    button->setIconSize(QSize(size, size));
    button->setIcon(icon(name, colorKey, size, hoverColorKey));
    QPointer<QAbstractButton> guard(button);
    QObject::connect(notifier(), &Notifier::changed, button, [guard, name, colorKey, size, hoverColorKey] {
        if (guard)
            guard->setIcon(icon(name, colorKey, size, hoverColorKey));
    });
}

void setButtonIcon(QAbstractButton *button, const QString &name, const QString &colorKey, int size,
                   const QString &hoverColorKey)
{
    if (!button)
        return;
    button->setText(QString());
    attachButtonIcon(button, name, colorKey, size, hoverColorKey);
}

Notifier *notifier()
{
    static Notifier instance;
    return &instance;
}

void repolish(QWidget *widget)
{
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
}

void repolishTree(QWidget *widget)
{
    repolish(widget);
    for (QWidget *child : widget->findChildren<QWidget *>())
        repolish(child);
}

} // namespace Theme
