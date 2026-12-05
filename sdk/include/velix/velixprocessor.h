#pragma once

// Velix 上位机插件接口：信号处理插件。不依赖界面(QtCore 就够)，上位机的核心库也用这个头文件。
//
// 内置运算做不到的算法(多路卡尔曼、观测器、姿态解算……)用 C++ 写成处理器。
// 在 function 编辑窗口选类型「C++ 插件」，选这个插件、填参数(JSON，原样传给 create)、按顺序填输入通道：
// 每帧把输入按顺序交给 process，返回的第 1、2、3… 个数依次写入各路输出通道。
//
// 每个 function 用 create 建一个自己的处理器(各自记自己的状态)；重新运行时重新建。
// function 在后台线程算时处理器也在那个线程里建、在那里用，不用加锁。
//
//   class Kalman : public VelixProcessor { QList<double> process(const QList<double> &in) override { ... } };
//   class KalmanPlugin : public QObject, public VelixProcessorPlugin {
//       Q_OBJECT
//       Q_PLUGIN_METADATA(IID VelixProcessorPlugin_iid)
//       Q_INTERFACES(VelixProcessorPlugin)
//   public:
//       QString type() const override { return "acme-kalman"; }
//       QString name() const override { return "卡尔曼滤波"; }
//       VelixProcessor *create(const QJsonObject &params) const override { return new Kalman(params); }
//   };
// 完整例子见 examples/plugins/processor

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QtPlugin>

#define VELIX_PROCESSOR_API_VERSION 1

class VelixProcessor
{
public:
    virtual ~VelixProcessor() = default;
    // 一帧：输入几个数，输出几个数(个数由插件自己定，写在 description 里)
    virtual QList<double> process(const QList<double> &inputs) = 0;
    virtual void reset() {}
};

class VelixProcessorPlugin
{
public:
    virtual ~VelixProcessorPlugin() = default;
    virtual int apiVersion() const { return VELIX_PROCESSOR_API_VERSION; }

    virtual QString type() const = 0;  // 类型名，全局唯一(function 里按它找插件)
    virtual QString name() const = 0;
    virtual QString description() const { return {}; }  // 输入输出是什么、有哪些参数
    // 可能在后台线程里调：只读插件自己的常量，不碰别的全局状态
    virtual VelixProcessor *create(const QJsonObject &params) const = 0;
};

#define VelixProcessorPlugin_iid "xyz.chiaple.velix.ProcessorPlugin/1"
Q_DECLARE_INTERFACE(VelixProcessorPlugin, VelixProcessorPlugin_iid)
