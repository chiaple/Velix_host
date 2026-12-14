#pragma once

#include <QAbstractTableModel>
#include <QFont>

#include <vector>

class ChannelStore;
class FunctionManager;
class TimeWindow;

// 通道列表的数据模型：把 ChannelStore 里的通道包装成一张表(名称 | 通道 | 数值 | 单位)交给 QTableView 显示。
//
// Qt 的"模型/视图"：模型只管回答"第几行第几列显示什么"，视图只管画出来。
// 视图通过 data() 一格一格地问，模型数据变了就发信号通知视图重画
class ChannelListModel : public QAbstractTableModel
{
    Q_OBJECT

public:
    enum Column { NameColumn, AddressColumn, ValueColumn, UnitColumn, ColumnCount };

    explicit ChannelListModel(ChannelStore *store, QObject *parent = nullptr);
    void setFunctions(FunctionManager *manager);
    void setDisplayCounts(int preview, int received);
    int deviceCount() const { return m_deviceCount; }
    bool isPreviewOnly(int row) const;

    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
    // 名字那一列可以改：flags 告诉视图这一格能编辑，改完视图调 setData 把新名字交回来
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    bool setData(const QModelIndex &index, const QVariant &value, int role) override;
    // 拖动：通道可以拖到接收通道的控件上(插件控件)，拖的数据是第一个选中通道的名字
    static QString channelMimeType() { return QStringLiteral("application/x-velix-channel"); }
    QStringList mimeTypes() const override;
    QMimeData *mimeData(const QModelIndexList &indexes) const override;

    // 刷新数值列。由定时器调用，每秒十来次就够了，人眼也看不过来；无新数据时跳过
    void refreshValues(bool force = false);

    // 分组：设备通道 / 静态通道 / function，后两组前面各有一行小标题(只有一组时不要标题)。
    // 小标题行不是通道，channelIndexAt() 返回 -1
    QList<int> separatorRows() const;
    int channelIndexAt(int row) const;
    // 「帧间隔 Δt」那一行(只读，放在静态通道那一组最上面)：设了 Δt(设备发 #DT 或者手动填)才有。
    // 它不是通道，channelIndexAt() 也返回 -1
    void setTimeWindow(TimeWindow *window);
    bool isIntervalRow(int row) const;
    // 静态通道按出现的先后编号 S0、S1……(通道那一列显示，跟设备通道的 CH0 对应)。不是静态通道返回 -1
    static int staticNumber(const ChannelStore *store, int channel);

private:
    void rebuild();  // 通道变了：重新排每一行是哪个通道

    int m_receivedWidth = -1;
    int m_previewCount = 0;
    int m_deviceCount = 0;
    ChannelStore *m_store;
    FunctionManager *m_functions = nullptr;
    TimeWindow *m_window = nullptr;
    QFont m_fixedFont;
    QFont m_fixedUnderlineFont;
    double m_intervalUs = 0.0;  // 现在显示的 Δt(0 = 没有这一行)
    qint64 m_lastTotalFrames = -1;
    quint64 m_lastRewrite = 0;
    quint64 m_lastStaticState = 0;
    std::vector<int> m_rowChannel;  // 每一行是第几个通道，小标题行是 -1
    std::vector<QString> m_rowTitle;  // 小标题行的标题
};
