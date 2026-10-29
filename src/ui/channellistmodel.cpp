#include "ui/channellistmodel.h"

#include <QColor>
#include <QFontDatabase>

#include <cmath>

#include "data/channelstore.h"
#include "ui/theme.h"

ChannelListModel::ChannelListModel(ChannelStore *store, QObject *parent)
    : QAbstractTableModel(parent)
    , m_store(store)
    , m_rows(store->count())
{
    // 通道数量、名称变了：整张表重新来过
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
        if (role == Qt::DisplayRole || role == Qt::EditRole)  // EditRole：开始编辑时输入框里先填的文字
            return channel.name;
        if (role == Qt::DecorationRole)
            return channel.color;  // 名称前面的小色块
        if (role == Qt::ToolTipRole) {
            return channel.name == channel.deviceName
                       ? tr("双击改名")
                       : tr("双击改名，名字清空就恢复设备给的名字(%1)").arg(channel.deviceName);
        }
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
            return Theme::color(QStringLiteral("mutedText"));
        break;
    }
    return {};
}

Qt::ItemFlags ChannelListModel::flags(const QModelIndex &index) const
{
    Qt::ItemFlags flags = QAbstractTableModel::flags(index);
    if (index.column() == NameColumn)
        flags |= Qt::ItemIsEditable;
    return flags;
}

bool ChannelListModel::setData(const QModelIndex &index, const QVariant &value, int role)
{
    if (role != Qt::EditRole || index.column() != NameColumn || index.row() >= m_rows)
        return false;
    // 改回跟设备给的一样、或者清空：都当成不用自己的名字了
    const QString name = value.toString().trimmed();
    const ChannelStore::Channel &channel = m_store->channel(index.row());
    m_store->setAlias(index.row(), name == channel.deviceName ? QString() : name);
    return true;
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
