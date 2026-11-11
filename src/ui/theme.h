#pragma once

#include <QColor>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPixmap>
#include <QRectF>
#include <QString>

class QApplication;
class QWidget;

// 全局外观：Fusion 风格 + 调色板 + style/theme.qss 样式表，夜间 / 白天两套配色。
//
// 颜色都登记在 style/colors.json 里：每个颜色一个名字(比如 accent)、一句中文说明、夜间和白天的默认值。
// theme.qss 里写 @accent，apply 时换成真正的颜色；波形图、仪表这些用 QPainter 自己画的地方调 Theme::color("accent")。
// 用户在「外观」里改过的颜色存在 Settings 里，盖住默认值。
//
// namespace 把相关的函数归到一组，调用时写 Theme::apply(...)
namespace Theme {

enum class Mode { Dark, Light, System };  // 夜间、白天、跟随系统

// colors.json 里登记的一个颜色
struct ColorInfo
{
    QString key;    // 名字，样式表里写 @key
    QString label;  // 中文说明，「外观」里显示
    QString group;  // 分组：背景、按钮、文字……
    QColor dark;    // 夜间默认值
    QColor light;   // 白天默认值
};

// 登记过的所有颜色，按 colors.json 里的顺序
const QList<ColorInfo> &colorInfos();

// 界面风格(「外观」→「风格」)，登记在 style/styles.json：默认风格什么都不改，
// 别的风格可以换掉圆角、叠一层样式表、开几样代码画的装饰，再给一套颜色的默认值
struct StyleInfo
{
    QString key;          // default、hud……
    QString label;        // 中文名，「外观」里显示
    QString description;
    QString qss;          // 叠在 theme.qss 后面的样式表(资源路径)，空 = 没有
    int radius = -1;      // 样式表里的圆角都换成这个(像素)，-1 = 不换
    bool cornerMarks = false;  // 工作台控件四角画 HUD 折角(颜色 hudCorner)
    bool backdrop = false;     // 工作台背景画扫描线和十字网格(颜色 hudGrid)
    bool opaque = false;       // 这个风格下不用毛玻璃和背景图：底色本身就是风格的一部分(HUD 的近黑底一透就成了灰)
    QHash<QString, QColor> dark;   // 这个风格下颜色的默认值，盖住 colors.json 的
    QHash<QString, QColor> light;
};
const QList<StyleInfo> &styles();
const StyleInfo &styleInfo(const QString &key);  // 不认识的名字当默认风格
const StyleInfo &currentStyle();

// 一套颜色(夜间或白天)里，key 这个颜色实际用哪个：用户改过就用改过的，
// 没改过用风格的默认值，风格也没写用 colors.json 的默认值。
// 有的颜色没改过时跟着另一个颜色走(顶部工具栏跟着「面板」)，也在这里处理
QColor resolvedColor(const QString &key, const QHash<QString, QColor> &overrides, bool dark,
                     const QString &style = QStringLiteral("default"));

// 有背景图或毛玻璃时，哪些颜色还要乘上「不透明度」滑条的值
enum class OpacityGroup {
    None,   // 不受影响(按钮、文字、边框……)
    Tile,   // 乘「控件不透明度」
    Panel,  // 乘「面板不透明度」
};
OpacityGroup opacityGroup(const QString &key);

// 用户的外观设置，存进 QSettings
struct Settings
{
    Mode mode = Mode::Dark;
    QString style = QStringLiteral("default");  // 界面风格，见 StyleInfo
    QHash<QString, QColor> dark;   // 现在这个风格下夜间改过的颜色(没改的不在里面，用默认值)
    QHash<QString, QColor> light;  // 白天改过的颜色
    // 别的风格下改过的颜色：{"default": {"dark": {...}, "light": {...}}}。每个风格各记各的，
    // 换到科幻风格再换回来，原来调好的颜色还在
    QJsonObject otherStyles;
    // 换风格：把现在的 dark / light 收进 otherStyles，再取出新风格的
    void setStyle(const QString &key);

    // 背景图(夜间、白天共用)。路径是复制到程序数据目录里的那一份，原图删了也不影响
    QString backgroundImage;  // 空 = 不用背景图
    int imageRotation = 0;    // 顺时针转了多少度：0、90、180、270(先转再裁剪)
    QRectF imageCrop;         // 用图片的哪一块(转过之后的图)(相对比例，(0,0,1,1) 是整张图)；空的 = 整张图居中铺满
    int imageDim = 50;        // 图片上盖一层窗口背景色，盖多少(0 ~ 90%)：越大图越暗(白天是越淡)，字越清楚
    int imageBlur = 0;        // 图片模糊多少(0 ~ 30)：0 不模糊，大一点透过半透明的卡片看像毛玻璃
    // 有背景图或毛玻璃时，卡片透出多少(0 ~ 100%)：越小越透，0 是完全透明。分两组各调各的，
    // 可以控件不透明、侧边栏透明。哪个颜色归哪组见 opacityGroup
    int tileOpacity = 85;     // 控件：工作台控件、波形图的绘图区
    int panelOpacity = 85;    // 面板：顶部工具栏、侧边栏和状态栏这些面板、输入框和命令行
    bool systemGlass = false; // 窗口毛玻璃：窗口底下垫一层系统的模糊效果，透出模糊后的桌面(macOS、Windows 11)

    QJsonObject toJson() const;
    static Settings fromJson(const QJsonObject &json);
};

// 程序里带的默认外观(assets/defaults/default.velix 的 appearance 部分)。用户还没改过外观时用它
QJsonObject defaultAppearance();

// 启动时调一次：读保存的外观设置，套上
void apply(QApplication &app);

Settings settings();
// 换一套设置并当场生效(样式表、调色板、所有自己画的控件重画)。save 为 false 时只预览不保存
void setSettings(const Settings &settings, bool save = true);

bool isDark();  // 现在用的是不是夜间配色(跟随系统时看系统)

// 窗口毛玻璃。窗口得在创建前就设成「可以透明」，所以分三层：
//   glassSupported：这个系统能不能做(macOS；Windows 11 22H2 以上)
//   glassReady：这次启动时开关是开着的，主窗口已经按可以透明的方式建好了(主窗口启动时调 setGlassReady)
//   glassActive：现在真的在显示毛玻璃 = 准备好了 + 开关开着 + 没用背景图(背景图会把毛玻璃整个盖住) + 风格不是 opaque
bool glassSupported();
void setGlassReady(bool ready);
bool glassReady();
bool glassActive();
// 现在用的背景图(没设、读不出来、或者风格是 opaque 时是空的)。主窗口自己把它画在最底下
const QPixmap &backgroundImage();
// 读一张图片并转好：先按照片里记录的拍摄方向摆正(手机竖着拍的照片)，再顺时针转 rotation 度
QPixmap loadImage(const QString &path, int rotation = 0);
// 把用户选的图片复制到程序数据目录，返回复制后的路径(失败返回空)。以后原图挪走、删掉也不影响
QString importBackgroundImage(const QString &sourcePath);
// 现在这套配色里某个颜色：用户改过用改过的，没改用默认值。名字写错会得到品红色，一眼看得出来
QColor color(const QString &key);

// 外观变了会发 changed 信号。用 QPainter 自己画、又不会被样式表触发重画的控件可以连它
class Notifier : public QObject
{
    Q_OBJECT

public:
    using QObject::QObject;

signals:
    void changed();
};
Notifier *notifier();

// 样式表里用到了控件属性(比如 [connected="true"])，代码改了属性之后
// 样式不会自动刷新，要调这个函数让它重新套一遍样式
void repolish(QWidget *widget);
// 跟上面一样，连里面所有子控件一起刷新。样式表写的是"某某属性为真时，它里面的文字变色"这种，
// 只刷新外层的话里面的子控件还是旧颜色
void repolishTree(QWidget *widget);

} // namespace Theme
