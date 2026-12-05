#pragma once

// Velix 上位机插件接口：信号处理插件。不依赖界面(QtCore 就够)，上位机的核心库也用这个头文件。
//
// 很重的算法(卡尔曼滤波、大点数 FFT、观测器……)用 C++ 写成处理器，在 function 脚本里调用：
//
//   function tick(ctx) {
//       if (!ctx.state.kf) ctx.state.kf = plugins.create("acme-kalman", {q: 0.01, r: 0.5});
//       const out = ctx.state.kf.process([ctx.value("角度"), ctx.value("角速度")]);
//       return out[0];
//   }
//
// plugins.create 每次新建一个处理器(各自记自己的状态)，放进 ctx.state 里就一直用同一个；
// plugins.list() 列出装了哪些。function 在后台线程算时处理器也在那个线程里建、在那里用，不用加锁。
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

    virtual QString type() const = 0;  // plugins.create("这个名字")，全局唯一
    virtual QString name() const = 0;
    virtual QString description() const { return {}; }  // 输入输出是什么、有哪些参数
    // 可能在后台线程里调：只读插件自己的常量，不碰别的全局状态
    virtual VelixProcessor *create(const QJsonObject &params) const = 0;
};

#define VelixProcessorPlugin_iid "xyz.chiaple.velix.ProcessorPlugin/1"
Q_DECLARE_INTERFACE(VelixProcessorPlugin, VelixProcessorPlugin_iid)
