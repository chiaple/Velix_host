#pragma once

#include <QColor>
#include <limits>
#include <QJsonArray>
#include <QHash>
#include <QObject>
#include <QString>
#include <QStringList>

#include <vector>

#include "comm/protocolparser.h"
#include "data/ringbuffer.h"

// 通道数据中心：所有通道的名称、单位、颜色，以及每个通道最近的数据。
// 波形、通道列表，以及以后的数值、仪表盘等控件，都从这里读数据。
// 哪个图显示哪些通道不归这里管，由各个波形图自己记住。
//
// 所有通道的缓冲区始终一样长：一帧数据给每个通道各存一个值，
// 这一帧没带到的通道存 NaN(画波形时跳过)，这样同一个下标在各通道里就是同一时刻
class ChannelStore : public QObject
{
    Q_OBJECT

public:
    static constexpr int kMaxChannels = 64;
    static constexpr int kMaxStaticChannels = 64;  // 静态通道最多几个(按名字区分，新名字就新建一个)

    // 通道名字有三个来源，按这个顺序用：用户在通道列表里改的名字 → 设备发的 #CH → 默认的 CH0、CH1……
    // 用户改的名字按通道编号记着，设备重新发 #CH、换了数据源都不会盖掉它
    struct Channel
    {
        QString name;        // 显示的名字(用户改过就是改的，没改过就是 deviceName)
        QString deviceName;  // 设备给的名字(#CH 里的)，没给就是 CH0 这种
        QString unit;        // 显示的单位(用户改过就是改的，没改过就是 deviceUnit)
        QString deviceUnit;  // 设备/协议给的原始单位
        // 地址：这一路数据在设备里的位置，跟名字分开，改名不影响它。
        // Modbus 是寄存器地址(40001)，别的连接方式是第几路(CH0、CH1)。function 的输出是空的
        QString address;
        QString addressLabel;
        QString generatedName;
        QString displayAddress() const { return addressLabel.isEmpty() ? address : addressLabel; }
        // 还没起名：名字就是地址(Modbus 按地址范围添加的点；设备没发 #CH 时的 CH0)。界面上名字那一格显示「未命名」
        bool unnamed() const { return !address.isEmpty() && name == address; }
        bool virtualChannel = false;  // true：function 的输出通道，不是设备发来的
        // 静态通道(设备发「#VAL 模式=2」)：不在每帧里，变了才发一次，上位机记住这个值，每来一帧都补上。
        // 也算 virtualChannel(不占设备帧里的位置)
        bool staticChannel = false;
        float lastDisplayValue = std::numeric_limits<float>::quiet_NaN();  // 仅设备通道实时显示，不写回采样
        float heldValue = std::numeric_limits<float>::quiet_NaN();
        bool stale = false;  // 上次连接 / 上次运行留下的值，这次设备还没发过
        qint64 updatedMs = 0;  // 设备最后一次发这个值的时刻(QDateTime 毫秒)；0 = 这次还没发过
        qint64 changedMs = 0;  // 值最后一次变的时刻(静态通道控件按它闪一下)
        QColor color;
        RingBuffer<float> samples;
    };

    explicit ChannelStore(qsizetype capacity = kDefaultCapacity, QObject *parent = nullptr);

    int count() const { return int(m_channels.size()); }
    // 设备帧里的第 n 路不一定是存储槽 n：虚拟通道可能先于设备通道创建。
    // 已有槽位不挪动，图表保存的绑定编号就不会因设备增加通道而变。
    int actualChannelCount() const { return int(m_actualIndices.size()); }
    int actualChannelIndex(int number) const { return m_actualIndices.at(size_t(number)); }
    void ensureActualChannels(int count);

    // 静态通道：按名字更新(没有就在最后建一个)，返回新建了哪几个的名字
    QStringList setStaticValues(const QList<ChannelMeta> &names, const QList<float> &values);
    int staticChannelCount() const;
    void beginStaticSession(const QString &endpoint);
    void endStaticSession();
    void identifyStaticDevice(const QString &id);
    // 存进布局 / 重连前记下：[{"name", "unit", "value", "slot"}]；恢复时按 slot 放回原位(值标成「上次的」)。
    // 要在 function 恢复之前调，通道编号才都对得上
    QJsonArray staticChannelsJson() const;
    void restoreStaticChannels(const QJsonArray &channels);
    // 设备第 n 路的地址(连接方式事先知道的，比如 Modbus 寄存器表)。没给的用 CHn。
    // 还没出来的通道出来时补上；reset 时清掉
    // 按设备帧中的通道顺序记录读取错误，不影响静态通道和计算通道。
    void setReadErrors(const QStringList &errors) { m_readErrors = errors; }
    QString readError(int channel) const;
    void setAddressLabels(const QHash<QString, QString> &labels, const QStringList &generatedNames = {});
    void setAddresses(const QStringList &addresses);
    void beginLiveSession(const QStringList &addresses);
    void appendGap(qint64 frames);
    qint64 sampledFrames() const { return m_totalFrames - m_gapCount; }
    qint64 sessionStart() const { return m_sessionStart; }
    // 这次连接给了自己的地址(Modbus)：参数表的提示文字用
    bool hasAddresses() const { return !m_addresses.isEmpty(); }
    static QString defaultAddress(int number) { return QStringLiteral("CH%1").arg(number); }
    // 设备说自己只有 keep 路(#CH)：第 keep 路以后、一个数都没收到过的设备通道删掉。
    // 这些是占位用的空通道(恢复 function 位置时按上次的设备补出来的)，换了个路数少的设备就该去掉。
    // 收到过数据的不删。每删一个发一次 virtualChannelRemoved，后面的 function、控件跟着往前挪。返回删了几个
    // recentFrames > 0：只看最近这么多帧有没有数据(很早以前错拆出来的零星乱值不算)；默认看整个缓冲区
    int trimEmptyActualChannels(int keep, qsizetype recentFrames = -1);
    const Channel &channel(int index) const { return m_channels[size_t(index)]; }

    // 缓冲区最多存多少帧，以及现在存了多少帧(不超过容量)
    qsizetype capacity() const { return m_capacity; }
    // 改缓冲区大小(「设置」→「数据」)：已经收到的数据留着，改小了放不下时留最新的。
    // 限制在 kMinCapacity ~ kMaxCapacity。每个通道每帧 4 字节：100 万帧 × 10 个通道 = 40 MB
    static constexpr qsizetype kMinCapacity = 1000;
    static constexpr qsizetype kMaxCapacity = 10000000;
    static constexpr qsizetype kDefaultCapacity = 200000;
    void setCapacity(qsizetype capacity);
    qsizetype bufferedFrames() const;
    // 从开始到现在一共收到多少帧，波形横轴的编号用它
    qint64 totalFrames() const { return m_totalFrames; }
    // 第 frameNumber 帧(跟 totalFrames 一样从连接开始数)第 index 个通道的值。
    // 这一帧已经被新数据挤出缓冲区、还没收到，或者没有这个通道：返回 NaN。波形图的游标读数用
    float valueAt(int index, qint64 frameNumber) const;
    // 第 index 个通道最近一个有效值(往回最多找 lookback 帧)，都是空的返回 NaN。
    // 持续生成的 function 会在两帧设备数据之间自己补帧，设备通道在这些帧里是空的，只看最后一帧大多数时候是空值。
    float latestValue(int index, qsizetype lookback = 20000) const { return valueBefore(index, 0, lookback); }
    // 仅供显示：实时设备通道保持最后有效读数，回看时使用历史采样。
    float displayValue(int index, qsizetype skipNewest = 0, qsizetype lookback = 20000) const;
    // 去掉最新的 skipNewest 帧之后最近的一个有效值。
    float valueBefore(int index, qsizetype skipNewest, qsizetype lookback = 20000) const;
    // 按名字找通道，自动化(条件、算式 ch())用：先找显示的名字(改过名就是改的名字)，
    // 再找地址(Modbus 40001 这种)，最后找设备给的名字。所以写地址的流程，侧边栏改了名也照样找得到。找不到返回 -1
    int findChannel(const QString &key) const;

    void appendFrames(const QList<QList<float>> &frames);
    // 远程工作台按现场槽位和绝对帧号读取，包含已经算好的虚拟通道。
    void appendMirrorBatch(qint64 first, const QJsonArray &channels, const QList<float> &samples);
    void appendFlatFrames(const float *data, int frameCount, int channels);
    void applyMeta(const QList<ChannelMeta> &meta);
    // 新连接不沿用上次的设备名称和单位。模板、静态通道和计算通道独立保留。
    void clearDeviceMeta();
    void clear();  // 清空数据，保留通道
    void reset();  // 连通道一起删掉，从零开始(换了一种数据源时用)。用户改的名字留着

    // 虚拟通道：追加在最后，缓冲区补齐到和实际通道一样长。返回它在 ChannelStore 里的下标
    int addVirtualChannel(const QString &name, const QString &unit, const QColor &color, int index = -1);
    void removeVirtualChannel(int index);
    void updateVirtualChannel(int index, const QString &name, const QString &unit, const QColor &color);
    // 虚拟通道写当前帧的样本；和 appendFrames 一起用，覆盖刚才追加的 NaN。
    // 只能写虚拟通道：编号记错了也不会把设备发来的真实数据盖掉
    void setSampleAtFrame(int index, qint64 frameNumber, float value);
    // 已经存进来的帧又被改过几次(function 在后台算完晚一点写回去)。帧数没变，画图的靠它知道要重画。
    // 当场算的写入紧跟着新帧，不算(不然暂停的图每来一批都得重画)
    quint64 rewriteRevision() const { return m_rewriteRevision; }
    void noteRewrite() { ++m_rewriteRevision; }
    // 没有实际数据时由虚拟时钟补一帧：实际通道填 NaN，虚拟通道填 values 里的值
    void appendVirtualFrame(const QHash<int, float> &values);

    // 用户给通道改名。名字空 = 不用自己的名字了，恢复设备给的名字。还没有这个通道也能先记着，通道出来时就用上
    void setAlias(int index, const QString &alias);
    QString alias(int index) const { return m_aliases.value(index); }
    // 全部用户改的名字(编号 → 名字)，存布局、读布局用
    QHash<int, QString> aliases() const { return m_aliases; }
    void setAliases(const QHash<int, QString> &aliases, int templateCount = 0);
    // 独立模板内的空白字段保持空白，模板外的通道仍使用设备值。
    bool usesTemplate(int index) const;

    // 用户给通道改单位。单位空 = 不用自己的单位了，恢复设备/协议给的单位。
    // 和名字一样按通道编号记着，设备重新发 #CH / 换数据源都不会盖掉
    void setUnit(int index, const QString &unit);
    QString unitOverride(int index) const { return m_units.value(index); }
    QHash<int, QString> units() const { return m_units; }
    void setUnits(const QHash<int, QString> &units);

signals:
    void liveSessionStarted();
    void actualInputStarting();
    void dataCleared();  // clear/reset 后帧号从零开始；区别于改通道名称等元数据变化
    void capacityChanged();  // 缓冲区大小改了(setCapacity)
    void channelsChanged();  // 通道数量、名称、单位变了，或者数据被清空
    // 删掉了第 index 个通道(function 的输出，或者 trimEmptyActualChannels 删的空占位通道)，它后面的通道编号都往前挪了一位。
    // 记着通道编号的(虚拟通道、function 的输出)都要按这个调整，不然会写到别的通道上
    void virtualChannelRemoved(int index);
    // 在第 index 个位置插入了一个虚拟通道(恢复布局时按原来的位置放回)，原来 index 及后面的编号都往后挪了一位
    void virtualChannelInserted(int index);

private:
    void clearStaticChannels();
    void removeOverridesAt(int index);
    void ensureChannels(int count);
    void refreshName(int index);  // 按"用户改的 → 设备给的"重新定显示的名字
    void refreshUnit(int index);  // 按"用户改的 → 设备/协议给的"重新定显示的单位
    void invalidateNameIndex() { m_nameIndexValid = false; }

    QString m_staticEndpoint;
    QString m_staticDeviceId;
    bool m_awaitingDeviceId = false;
    // 重连后 #VAL 可能先于 #ID，暂存本次各项的最新值，确认换板时重新应用。
    QList<ChannelMeta> m_pendingStaticNames;
    QList<float> m_pendingStaticValues;
    int m_templateCount = 0;
    QHash<int, QString> m_aliases;
    QHash<int, QString> m_units;    // 用户改的单位，键是通道编号
    std::vector<Channel> m_channels;
    std::vector<int> m_actualIndices;
    QStringList m_readErrors;
    QHash<QString, QString> m_addressLabels;
    QStringList m_generatedNames;
    QStringList m_addresses;  // 按设备第几路
    mutable QHash<QString, int> m_nameIndex;  // 名字 / 地址 / 设备名 → 通道下标(惰性构建，channelsChanged 时失效)
    mutable bool m_nameIndexValid = false;
    qsizetype m_capacity;
    qint64 m_gapCount = 0;
    qint64 m_sessionStart = 0;
    qint64 m_totalFrames = 0;
    quint64 m_rewriteRevision = 0;
};
