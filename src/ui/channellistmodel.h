#pragma once

#include <QAbstractTableModel>

class ChannelStore;
class VirtualChannelManager;
class FunctionManager;

// 通道列表的数据模型：把 ChannelStore 里的通道包装成一张表(通道 | 数值 | 单位)交给 QTableView 显示。
//
// Qt 的"模型/视图"：模型只管回答"第几行第几列显示什么"，视图只管画出来。
// 视图通过 data() 一格一格地问，模型数据变了就发信号通知视图重画
class ChannelListModel : public QAbstractTableModel
{
    Q_OBJECT

public:
    enum Column { NameColumn, ValueColumn, UnitColumn, ColumnCount };

    explicit ChannelListModel(ChannelStore *store, QObject *parent = nullptr);
    void setVirtualChannels(VirtualChannelManager *manager) { m_virtualChannels = manager; }
    void setFunctions(FunctionManager *manager) { m_functions = manager; }

    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
    // 名字那一列可以改：flags 告诉视图这一格能编辑，改完视图调 setData 把新名字交回来
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    bool setData(const QModelIndex &index, const QVariant &value, int role) override;

    // 刷新数值列。由定时器调用，每秒十来次就够了，人眼也看不过来
    void refreshValues();

    // 实际通道和虚拟通道之间的分隔行；没有虚拟通道或全是虚拟通道时返回 -1。
    // 这个行不是通道，channelIndexAt() 会返回 -1
    int separatorRow() const;
    int channelIndexAt(int row) const;

private:
    ChannelStore *m_store;
    VirtualChannelManager *m_virtualChannels = nullptr;
    FunctionManager *m_functions = nullptr;
    int m_rows = 0;
};
