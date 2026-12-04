#pragma once

// Velix 上位机插件接口(控件插件)。协议插件见 velixprotocol.h，信号处理插件见 velixprocessor.h(都包含在这里)。别的开发者照着这个头文件写插件，编译成动态库
// (Windows .dll、macOS .dylib、Linux .so)放进插件文件夹，上位机启动时用 QPluginLoader 加载，
// 控件出现在「＋ 添加」→「更多控件…」的「插件」分类里，跟内置的用法一样(拖动、设置、存进布局)。
//
// 这个头文件不依赖上位机的源码，也不用链接上位机：只用 Qt 的公开接口，函数都写在头文件里。
// 注意：插件必须用跟上位机相同的 Qt 版本(大版本 6、次版本也要一样)和同一种编译器编译，否则加载时会被拒绝或者崩溃。
// 插件能读通道数据、能给设备发命令：只装信任的插件。
//
// 最小的插件：
//   class MyPlugin : public QObject, public VelixTilePlugin {
//       Q_OBJECT
//       Q_PLUGIN_METADATA(IID VelixTilePlugin_iid)
//       Q_INTERFACES(VelixTilePlugin)
//   public:
//       QString type() const override { return "my-led"; }
//       QString name() const override { return "LED"; }
//       VelixTileWidget *createWidget(VelixHost *host, QWidget *parent) override { return new MyLed(host, parent); }
//   };
// 完整例子见 examples/plugins/led

#include <QByteArray>
#include <QJsonArray>
#include <QStringList>
#include <QColor>
#include <QJsonObject>
#include <QSize>
#include <QString>
#include <QWidget>
#include <QtPlugin>

#include "velix/velixprocessor.h"
#include "velix/velixprotocol.h"

// 接口版本。新版本只在各个类的最后追加函数，旧版本编的插件照样能加载(上位机不会调它没有的函数)；
// 有不兼容的改动时把 VELIX_PLUGIN_API_MIN_VERSION 也提上来
// 第 2 版：数据接口(历史数据、示波器显示的那一段、Δt、连接状态)和数据通知(新数据、清空、通道变了、收到文字 / 字节……)；
//         外观(名称默认怎么显示、改名、最小尺寸、长宽比、淡入淡出、主题切换、右键菜单)；标准设置表单
// 第 3 版：显示刷新节拍、变量、指令、流程、文件区、提示和日志、通道拖放
#define VELIX_PLUGIN_API_VERSION 3
#define VELIX_PLUGIN_API_MIN_VERSION 1

class QMenu;

// 标准设置表单的设置项(见 VelixTileWidget::settingsForm)。每项是一个 JSON 对象：
//   key      存进 saveSettings / loadSettings 的键
//   label    表单左边的名字
//   type     section(小标题，只有 label) / channel(选通道，存通道名) / number(小数) / integer(整数) /
//            text(一行文字) / toggle(勾选框，存 true / false) / choice(下拉选项) / color(颜色，存 "#rrggbb")
//   hint     写在这一项下面的灰色说明(可以不写)
//   default  设置里还没有这个键时用的值
//   number / integer：min、max、decimals(小数位数，number 默认 2)、unit(单位，显示在数字后面)
//   text：placeholder(没填时的灰色提示)
//   choice：options，[{"value": "fast", "label": "快速"}, …]，或者直接 ["快速", "精确"](值就是文字)；存的值是文字
// 下面的函数拼这些对象，少写几个引号，也可以直接写 JSON
namespace VelixForm {
inline QJsonObject withHint(QJsonObject field, const QString &hint)
{
    field.insert(QStringLiteral("hint"), hint);
    return field;
}
inline QJsonObject section(const QString &label)
{
    return {{QStringLiteral("type"), QStringLiteral("section")}, {QStringLiteral("label"), label}};
}
inline QJsonObject field(const QString &type, const QString &key, const QString &label)
{
    return {{QStringLiteral("type"), type}, {QStringLiteral("key"), key}, {QStringLiteral("label"), label}};
}
inline QJsonObject channel(const QString &key, const QString &label) { return field(QStringLiteral("channel"), key, label); }
inline QJsonObject number(const QString &key, const QString &label, double min, double max, int decimals = 2,
                          const QString &unit = QString())
{
    QJsonObject f = field(QStringLiteral("number"), key, label);
    f.insert(QStringLiteral("min"), min);
    f.insert(QStringLiteral("max"), max);
    f.insert(QStringLiteral("decimals"), decimals);
    f.insert(QStringLiteral("unit"), unit);
    return f;
}
inline QJsonObject integer(const QString &key, const QString &label, int min, int max, const QString &unit = QString())
{
    QJsonObject f = field(QStringLiteral("integer"), key, label);
    f.insert(QStringLiteral("min"), min);
    f.insert(QStringLiteral("max"), max);
    f.insert(QStringLiteral("unit"), unit);
    return f;
}
inline QJsonObject text(const QString &key, const QString &label, const QString &placeholder = QString())
{
    QJsonObject f = field(QStringLiteral("text"), key, label);
    f.insert(QStringLiteral("placeholder"), placeholder);
    return f;
}
inline QJsonObject toggle(const QString &key, const QString &label) { return field(QStringLiteral("toggle"), key, label); }
inline QJsonObject choice(const QString &key, const QString &label, const QJsonArray &options)
{
    QJsonObject f = field(QStringLiteral("choice"), key, label);
    f.insert(QStringLiteral("options"), options);
    return f;
}
inline QJsonObject color(const QString &key, const QString &label) { return field(QStringLiteral("color"), key, label); }
} // namespace VelixForm

// 控件的名称(左上角)平时怎么显示。用户在右键「显示」里改过的优先
enum class VelixTitleDisplay {
    Always = 0,  // 一直显示
    Hover = 1,   // 鼠标移到控件上才显示(画面类控件，名称不挡内容)
    Never = 2,   // 不显示(按钮、仪表这类自己就看得出是什么的)
};

// 一段帧：从编号 first 起 count 帧。帧编号从连接开始数(清空数据后从 0 重新数)
struct VelixFrameRange
{
    qint64 first = 0;
    qint64 count = 0;
};

// 上位机给插件用的：读通道、发命令、取主题颜色。由上位机实现，插件只调用
class VelixHost
{
public:
    virtual ~VelixHost() = default;

    virtual int channelCount() const = 0;
    virtual QString channelName(int channel) const = 0;
    virtual QString channelUnit(int channel) const = 0;
    virtual QColor channelColor(int channel) const = 0;
    // 这个通道最新的有效值；没有数据是 NaN
    virtual double latestValue(int channel) const = 0;
    // 按名字找通道(名字、设备给的名字、地址都认)；没有返回 -1
    virtual int findChannel(const QString &name) const = 0;
    // 给设备发一条命令(原样发，行尾自己加)。没连接时上位机会提示
    virtual void sendCommand(const QByteArray &data) = 0;
    // 主题颜色，名字跟上位机的 colors.json 一样("accent"、"text"、"danger"、"plotBg"……)，夜间 / 白天自动换
    virtual QColor themeColor(const QString &name) const = 0;

    // ---- 第 2 版 ----
    // 数据缓冲区：一帧里每个通道各一个值，这一帧没带到的通道是 NaN(画图时跳过)。
    // 缓冲区有大小(「设置」→「数据」)，太早的帧会被挤掉
    virtual qint64 totalFrames() const = 0;         // 一共收到多少帧，也就是下一帧的编号
    virtual qint64 firstBufferedFrame() const = 0;  // 缓冲区里最早还留着的那一帧的编号
    // 第 frame 帧这个通道的值；被挤掉了、还没收到、没有这个通道：NaN
    virtual double valueAt(int channel, qint64 frame) const = 0;
    // 读一段：第 firstFrame 帧起 count 帧写进 out(要有 count 个位置)，读不到的写 NaN。
    // 返回其中有几帧还在缓冲区里。画曲线、算统计用它，比一个一个 valueAt 快
    virtual int readSamples(int channel, qint64 firstFrame, int count, float *out) const = 0;

    // 示波器现在显示的那一段：所有示波器共用显示点数、暂停、往回翻，插件跟着它画就跟示波器对齐
    virtual VelixFrameRange visibleFrames() const = 0;
    virtual bool isPaused() const = 0;
    // 每帧间隔(微秒)，用户在工作台标题栏填的 Δt 或时间戳通道实测的。0 = 没设(横轴只能按帧号)
    virtual double frameIntervalUs() const = 0;
    // 第 frame 帧(可以带小数)是第几秒：有时间戳通道按时间戳，否则 frame × Δt；没设 Δt 是 0
    virtual double timeOfFrame(double frame) const = 0;

    // 连接状态：设备连上没有，以及连接的说明(「COM3 · 115200」这种)
    virtual bool isConnected() const = 0;
    virtual QString connectionDescription() const = 0;

    // ---- 第 2 版：外观 ----
    // 控件的名称(左上角那个)。用户双击可以改名，改了会通知 VelixTileWidget::titleChanged
    virtual QString title() const = 0;
    virtual void setTitle(const QString &title) = 0;
    // 锁定内容的长宽比(宽 / 高，比如视频 16 / 9.0)：马上把控件调到这个比例，之后拖动缩放也保持。0 = 不锁定
    virtual void setAspectRatio(double ratio) = 0;
    // 名称、✕、缩放把手现在的不透明度(0 ~ 1)：鼠标移上来淡入、移开淡出。
    // 插件自己画在内容上的浮层(控制栏这种)跟着它一起淡入淡出，见 VelixTileWidget::chromeOpacityChanged
    virtual double chromeOpacity() const = 0;
    // 鼠标停在控件上不动时，可以先把名称这些淡出(视频播放器放着片子时就是这样)；鼠标一动设回 false
    virtual void setChromeIdle(bool idle) = 0;

    // ---- 第 3 版 ----
    // 显示刷新：on 为 true 时，屏幕每刷新一次调一次 VelixTileWidget::displayFrame(跟示波器同一个节拍，
    // macOS 上按屏幕实际刷新率)。做动画、平滑滚动用，不用自己开定时器；不用了设回 false 省电。
    // 控件看不见(切到别的页面)时不调
    virtual void requestFrames(bool on) = 0;

    // 变量(侧边栏「自动化」里定义的，流程、规则共用)。值都是文字
    virtual QStringList variableNames() const = 0;
    virtual QString variable(const QString &name) const = 0;  // 没有这个变量返回空
    // 改变量的值：只能改已定义的(插件不能新建变量)。改了以后流程、规则、其他控件读到的都是新值，
    // 重启也在(跟滑条控件绑定变量一样)。没有这个变量、值不合规定(下拉选项、数字范围)返回 false
    virtual bool setVariable(const QString &name, const QString &value) = 0;

    // 侧边栏「指令」里存的指令：按名字发送(跟点指令一样，十六进制、行尾都按指令的设置)。
    // 跟手动发送一样遵守「流程运行期间手动发送」的设置。没有这个指令、格式有误返回 false
    virtual QStringList commandNames() const = 0;
    virtual bool sendStoredCommand(const QString &name) = 0;

    // 流程：按名字运行、停止正在运行的流程。runningFlow 是正在运行的流程名，没有运行时是空
    virtual QStringList flowNames() const = 0;
    virtual bool runFlow(const QString &name) = 0;
    virtual void stopFlow() = 0;
    virtual QString runningFlow() const = 0;

    // 文件区(侧边栏「文件」，属于这台电脑)
    virtual QStringList fileNames() const = 0;
    // 文件在本机的完整路径；没有这个文件、在线文件还没下载返回空
    virtual QString filePath(const QString &name) const = 0;
    // 把数据存成文件放进文件区(存在软件数据文件夹里，文件区里的名字是 fileName)；同名的覆盖。
    // 返回 false 时 error 写原因
    virtual bool saveFile(const QString &fileName, const QByteArray &data, QString *error = nullptr) = 0;

    // 提示和日志：showMessage 在窗口底部状态栏显示一会儿(error 为 true 时同时写进终端，红色)；
    // log 写进终端和运行日志，用来记录插件做了什么、排查问题
    virtual void showMessage(const QString &text, bool error = false) = 0;
    virtual void log(const QString &text) = 0;
};

// 插件做的控件本体：普通的 QWidget，上位机把它放进控件卡片里(标题栏、拖动、关闭由上位机管)。
// 设置要存进布局的话重写 saveSettings / loadSettings。
// 设置窗口(右键「设置…」)：第 2 版起推荐只重写 settingsForm 列出设置项，窗口由上位机按统一样式生成，
// 跟内置控件的设置窗口一样；用户点「保存」后上位机调 loadSettings 把新值交回来。
// 要特别的界面(画图选区域这种)才重写 hasSettings + openSettings 自己写窗口。
// 第 2 版起上位机会调下面的通知函数(都在界面线程)，要用哪个重写哪个，不用自己开定时器读数据。
//
// 外观：控件放在上位机的窗口里，按钮、输入框、下拉框这些子控件自动套用软件的样式(夜间 / 白天跟着变)，
// 不用自己设颜色。要特别的样式时设 role 属性(setProperty("role", "...")，跟软件里一样)：
//   按钮：primary(主要操作，蓝底)、dangerButton(危险操作，红色)；size 属性设 "small" 是小号按钮 / 下拉框
//   文字：sectionTitle(小标题)、note(一项设置下面的灰色说明)、hintError(红色的出错说明)、bigValue + unit(大号数值和单位)
// 自己用 QPainter 画的部分用 VelixHost::themeColor 取色，主题切换时 themeChanged 里重画。
// 不要给自己铺底色：控件的卡片(背景、边框、圆角、不透明度、毛玻璃)由上位机画，插件内容透明叠在上面，
// 用户调低「控件不透明度」时跟别的控件一样透出背景。Qt 的部件默认就是透明的，不自己填背景即可；
// 确实要实心的区域(画面外的黑边这种)用 themeColor 取主题里的颜色，不写死。
// 数据本身的颜色(曲线、状态灯的红黄绿、色阶)可以自己定；文字、边框这些界面颜色一律用主题色。
// 名称、✕、缩放把手由上位机画在控件上面，插件去不掉，也不用留位置
class VelixTileWidget : public QWidget
{
public:
    using QWidget::QWidget;
    ~VelixTileWidget() override = default;

    virtual QJsonObject saveSettings() const { return {}; }
    virtual void loadSettings(const QJsonObject &settings) { Q_UNUSED(settings) }
    virtual bool hasSettings() const { return false; }  // true：右键菜单里有「设置…」
    virtual void openSettings() {}

    // ---- 第 2 版：通知 ----
    // 来了新数据：第 firstFrame 帧起 count 帧(用 VelixHost::readSamples 读)。合并着发，最多每秒约 60 次，
    // 设备每秒上万帧也不会每帧调一次。一次来得太多、超出缓冲区的部分已经挤掉了，firstFrame 从还留着的算起
    virtual void framesAppended(qint64 firstFrame, qint64 count) { Q_UNUSED(firstFrame) Q_UNUSED(count) }
    virtual void dataCleared() {}      // 数据清空了，帧编号从 0 重新数
    virtual void channelsChanged() {}  // 通道的数量、名字、单位、颜色变了(按名字找的通道要重新找)
    virtual void timeWindowChanged() {}  // 示波器的显示点数、暂停、往回翻、Δt 变了
    virtual void connectionChanged(bool connected) { Q_UNUSED(connected) }
    // 设备发来一行文字(不含换行；数据行也算)
    virtual void textReceived(const QString &line) { Q_UNUSED(line) }
    // 设备发来的原始字节(连接收到多少给多少，不按帧、不按行切)。自己解析二进制应答用
    virtual void bytesReceived(const QByteArray &data) { Q_UNUSED(data) }

    // ---- 第 2 版：外观 ----
    // 名称这些在淡入淡出(见 VelixHost::chromeOpacity)。自己的浮层设成同样的不透明度就跟着一起
    virtual void chromeOpacityChanged(double opacity) { Q_UNUSED(opacity) }
    virtual void themeChanged() {}  // 夜间 / 白天或配色变了：自己画的部分用 themeColor 重新取色
    virtual void titleChanged(const QString &title) { Q_UNUSED(title) }  // 名称变了(用户改名、读布局)
    // 右键菜单：往里加自己的项(在「设置…」「显示」这些上面)
    virtual void fillContextMenu(QMenu *menu) { Q_UNUSED(menu) }

    // ---- 第 2 版：标准设置表单 ----
    // 设置项(格式见上面 VelixForm)。不是空的，右键菜单里就有「设置…」，打开上位机生成的设置窗口：
    // 各项的值从 saveSettings 里按 key 取，保存时改过的值合并进去交给 loadSettings
    virtual QJsonArray settingsForm() const { return {}; }
    // 用户点「保存」时检查填的值(saveSettings 的内容加上表单里改的)：不合理就返回一句说明，
    // 窗口不关、把这句话显示在下面(比如「最大值要比最小值大」)；没问题返回空
    virtual QString checkSettings(const QJsonObject &settings) const { Q_UNUSED(settings) return {}; }

    // ---- 第 3 版 ----
    virtual void displayFrame() {}  // 屏幕刷新了一次(先调 VelixHost::requestFrames(true))
    // 变量的值变了(流程、其他控件、用户改的都算；自己 setVariable 改的也通知)
    virtual void variableChanged(const QString &name, const QString &value) { Q_UNUSED(name) Q_UNUSED(value) }
    // 流程开始 / 结束：running 是正在运行的流程名，结束时是空
    virtual void flowStateChanged(const QString &running) { Q_UNUSED(running) }
    virtual void commandsChanged() {}  // 指令列表变了(新增、改名、删除)
    virtual void filesChanged() {}     // 文件区变了

    // 通道拖放：返回 true 时，用户可以从侧边栏「通道」把通道拖到控件上，放下时调 channelDropped
    virtual bool acceptsChannelDrop() const { return false; }
    virtual void channelDropped(int channel) { Q_UNUSED(channel) }
};

// 控件插件
class VelixTilePlugin
{
public:
    virtual ~VelixTilePlugin() = default;

    // 不用重写：编译时自动写进插件的版本，上位机对不上就不加载
    virtual int apiVersion() const { return VELIX_PLUGIN_API_VERSION; }

    virtual QString type() const = 0;  // 存进布局的类型名，全局唯一，比如 "acme-led"(只用小写字母、数字、-)
    virtual QString name() const = 0;  // 控件库里显示的名字
    virtual QString category() const { return QStringLiteral("插件"); }
    virtual QString description() const { return {}; }
    virtual QSize defaultGridSize() const { return {40, 30}; }  // 默认大小(横向 240 列一屏，一行 5 像素)

    // 新建一个控件。host 一直有效，直到控件删掉
    virtual VelixTileWidget *createWidget(VelixHost *host, QWidget *parent) = 0;

    // ---- 第 2 版：外观 ----
    virtual QSize minimumGridSize() const { return {20, 10}; }  // 最小能缩到多大
    // 名称平时怎么显示(用户可以在右键「显示」里改)
    virtual VelixTitleDisplay defaultTitleDisplay() const { return VelixTitleDisplay::Always; }
    // false：右键「显示」里不给改名称的显示方式(名称就是内容的一部分时)
    virtual bool titleDisplayConfigurable() const { return true; }
};

#define VelixTilePlugin_iid "xyz.chiaple.velix.TilePlugin/1"
Q_DECLARE_INTERFACE(VelixTilePlugin, VelixTilePlugin_iid)
