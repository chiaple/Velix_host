#pragma once

#include <QColor>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>

// function 模块的数据定义：一个脚本对应多个输出通道。
// 先只做数据和 JSON 往返，下一歩再接 FunctionManager / QJSEngine。
struct FunctionOutput
{
    QString key;   // 脚本返回对象的键，比如 "Ialpha"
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

    QString id;
    QString name;
    QString code;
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

    // 老版本的虚拟通道定义 -> 一个 function + 一个输出 "value"(脚本返回一个数，原样能跑)。
    // 读布局、录制文件里的 virtualChannels 时用；migrate 还带上保存时的通道位置(storeIndex、actualChannelCount)
    static FunctionDefinition fromLegacyVirtualChannel(const QJsonObject &legacy);
    static QJsonArray migrateLegacyVirtualChannels(const QJsonArray &legacy);
    // 去掉保存的通道位置(每个输出的 storeIndex、actualChannelCount)：恢复时输出排在现有通道后面，
    // 不按别的数据源的通道数补占位通道。CSV 文件的通道跟设备的不一样时用
    static QJsonArray withoutChannelSlots(const QJsonArray &functions);

    // 图形编辑生成、没被手改过的代码：返回图形里选的信号源("channel"、"sine"……)；手写的代码返回空
    static QString graphSource(const QString &code);
    // 老定义没存运行方式时怎么定：图形选的是实际通道 → 跟随输入；其他(图形生成的信号、手写代码) → 持续生成，
    // 跟以前虚拟通道 / function 一直会自己出数的行为一样
    static RunMode inferRunMode(const QString &code);
};
