#include "ui/channellistmodel.h"

#include <QColor>
#include <QFontDatabase>

#include <cmath>

#include "data/channelstore.h"

ChannelListModel::ChannelListModel(ChannelStore *store, QObject *parent)
    : QAbstractTableModel(parent)
    , m_store(store)
    , m_rows(store->count())
{
    // 通道数量、名称、可见性变了：整张表重新来过
    connect(m_store, &ChannelStore::channelsChanged, this, [this] {
        beginResetModel();
        m_rows = m_store->count();
        endResetModel();
    });
}

int ChannelListModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : m_rows;  // 表格没有子项，只有根节点下面有行
}

int ChannelListModel::columnCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : ColumnCount;
}

// role 表示"问的是哪方面"：显示的文字、图标、勾选状态、对齐方式……
QVariant ChannelListModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= m_rows)
        return {};

    const ChannelStore::Channel &channel = m_store->channel(index.row());

    switch (index.column()) {
    case NameColumn:
        if (role == Qt::DisplayRole)
            return channel.name;
        if (role == Qt::DecorationRole)
            return channel.color;  // 名称前面的小色块
        if (role == Qt::CheckStateRole)
            return channel.visible ? Qt::Checked : Qt::Unchecked;
        break;

    case ValueColumn:
        if (role == Qt::DisplayRole) {
            if (channel.samples.isEmpty() || !std::isfinite(channel.samples.last()))
                return QStringLiteral("—");
            return QString::number(channel.samples.last(), 'g', 6);
        }
        if (role == Qt::TextAlignmentRole)
            return int(Qt::AlignRight | Qt::AlignVCenter);
        if (role == Qt::FontRole)
            return QFontDatabase::systemFont(QFontDatabase::FixedFont);  // 等宽，数字跳动时不晃
        break;

    case UnitColumn:
        if (role == Qt::DisplayRole)
            return channel.unit;
        if (role == Qt::ForegroundRole)
            return QColor(0x8a9099);
        break;
    }
    return {};
}

// 用户点了名称前面的勾选框
bool ChannelListModel::setData(const QModelIndex &index, const QVariant &value, int role)
{
    if (!index.isValid() || index.column() != NameColumn || role != Qt::CheckStateRole)
        return false;

    m_store->setVisible(index.row(), value.toInt() == Qt::Checked);
    return true;
}

Qt::ItemFlags ChannelListModel::flags(const QModelIndex &index) const
{
    Qt::ItemFlags result = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
    if (index.column() == NameColumn)
        result |= Qt::ItemIsUserCheckable;
    return result;
}

QVariant ChannelListModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
        return {};

    switch (section) {
    case NameColumn:
        return tr("通道");
    case ValueColumn:
        return tr("数值");
    case UnitColumn:
        return tr("单位");
    }
    return {};
}

void ChannelListModel::refreshValues()
{
    if (m_rows > 0)
        emit dataChanged(index(0, ValueColumn), index(m_rows - 1, ValueColumn), {Qt::DisplayRole});
}
