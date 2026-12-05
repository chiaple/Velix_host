#pragma once

#include <QColor>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

// function 模块的数据定义。2026-12-05 起数据路径上只跑 C++，function 有两种：
//   内置运算(Graph)：信号源 → 处理步骤 → 条件分支，一路输出(见 data/functiongraph.h)
//   C++ 插件(Plugin)：已安装的信号处理插件(#5)，几个输入通道进、几路输出出
// 以前的 JavaScript、公式写的：图形编辑器生成的转成内置运算(算出来一样)；手写的转成 Retired，
// 原代码留在 code 里不丢，不能运行，等用户在编辑窗口改成内置运算或插件
struct FunctionOutput
{
    QString key;   // 输出的键(内置运算是 "value"；插件按顺序是 value、value2……)
    QString name;  // 显示名，比如 "Iα"
    QString unit;
    QColor color;
};

struct FunctionDefinition
{
    // 运行方式：
    //   FollowInput 跟随输入：只在收到设备帧时算；设备停发，这个 function 不出数，也不推动时间轴
    //   Generate    持续生成：没有设备数据时按 tick.sampleRate 自己出数。工作台上只要有一个持续生成的 function，
    //               共用的时间轴就一直往前走(这正是持续生成的意思)
    enum class RunMode { FollowInput, Generate };

    enum class Kind { Graph, Plugin, Retired };

    QString id;
    QString name;
    Kind kind = Kind::Graph;
    QJsonObject graph;            // 内置运算的图形
    QString pluginType;           // C++ 插件的类型名
    QJsonObject pluginParams;     // 插件参数(创建插件时传过去)
    QStringList pluginInputs;     // 插件的输入：每项是通道名、数字或 ${变量}
    QString code;                 // 已停用的：原来的 JavaScript / 公式代码(保留不丢)
    QList<FunctionOutput> outputs;
    bool enabled = true;
    int sampleRate = 1000;
    RunMode runMode = RunMode::FollowInput;  // 新建的默认跟随输入
    // 跟随输入时不一定每帧都算：everyMs > 0 时按帧的时间每隔这么多毫秒算一次；否则每 everyFrames 帧算一次(1 = 每帧)。
    // 没算的帧输出沿用上一次算出的值(波形连成台阶，不是一个个断开的点)。持续生成的不看这两项(按 tick.sampleRate)
    int everyFrames = 1;
    int everyMs = 0;
    static constexpr int kMaxEveryFrames = 1000000;
    static constexpr int kMaxEveryMs = 3600000;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &object, FunctionDefinition *out, QString *error = nullptr);

    // 老版本的虚拟通道定义 -> 一个 function + 一个输出 "value"(图形生成的转成内置运算，手写的停用)。
    // 读布局、录制文件里的 virtualChannels 时用；migrate 还带上保存时的通道位置(storeIndex、actualChannelCount)
    static FunctionDefinition fromLegacyVirtualChannel(const QJsonObject &legacy);
    static QJsonArray migrateLegacyVirtualChannels(const QJsonArray &legacy);
    // 去掉保存的通道位置(每个输出的 storeIndex、actualChannelCount)：恢复时输出排在现有通道后面，
    // 不按别的数据源的通道数补占位通道。CSV 文件的通道跟设备的不一样时用
    static QJsonArray withoutChannelSlots(const QJsonArray &functions);

    // 以前图形编辑器生成、没被手改过的代码里的图形(旧版 JavaScript 和公式两种都认)；不是返回空对象
    static QJsonObject graphOf(const QString &code);
    // 内置运算按信号源定运行方式：实际通道 → 跟随输入；其他(正弦、常数、时间……) → 持续生成
    static RunMode runModeFor(const QJsonObject &graph);
    // 输出的键：第 index 路(从 0 起)是 value、value2、value3……
    static QString outputKey(int index);

private:
    // 读以前的 code(没有 kind 的定义)：图形生成的转成内置运算，其余停用
    static void upgradeCode(FunctionDefinition *def);
};
