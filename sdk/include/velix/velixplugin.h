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
#include <QColor>
#include <QJsonObject>
#include <QSize>
#include <QString>
#include <QWidget>
#include <QtPlugin>

#include "velix/velixprocessor.h"
#include "velix/velixprotocol.h"

// 接口版本：上位机只加载版本一样的插件。接口有不兼容的改动时加一
#define VELIX_PLUGIN_API_VERSION 1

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
};

// 插件做的控件本体：普通的 QWidget，上位机把它放进控件卡片里(标题栏、拖动、关闭由上位机管)。
// 设置要存进布局的话重写 saveSettings / loadSettings；有设置窗口的话重写 openSettings(右键「设置…」)
class VelixTileWidget : public QWidget
{
public:
    using QWidget::QWidget;
    ~VelixTileWidget() override = default;

    virtual QJsonObject saveSettings() const { return {}; }
    virtual void loadSettings(const QJsonObject &settings) { Q_UNUSED(settings) }
    virtual bool hasSettings() const { return false; }  // true：右键菜单里有「设置…」
    virtual void openSettings() {}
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
};

#define VelixTilePlugin_iid "xyz.chiaple.velix.TilePlugin/1"
Q_DECLARE_INTERFACE(VelixTilePlugin, VelixTilePlugin_iid)
