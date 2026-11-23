#include "ui/channellistmodel.h"

#include <QColor>
#include <QFont>
#include <QFontDatabase>

#include <cmath>

#include "data/channelstore.h"
#include "data/functionmanager.h"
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

int ChannelListModel::separatorRow() const
{
    const int actual = m_store->actualChannelCount();
    return actual > 0 && actual < m_rows ? actual : -1;
}

int ChannelListModel::channelIndexAt(int row) const
{
    const int separator = separatorRow();
    if (row < 0 || row >= rowCount())
        return -1;
    if (separator >= 0 && row == separator)
        return -1;
    // 显示顺序按实际/虚拟分组，存储槽位保持稳定；后到的实际通道也不会混进虚拟组。
    const int actual = m_store->actualChannelCount();
    if (row < actual)
        return m_store->actualChannelIndex(row);
    int virtualRow = row - actual - (separator >= 0 ? 1 : 0);
    for (int i = 0; i < m_store->count(); ++i) {
        if (m_store->channel(i).virtualChannel && virtualRow-- == 0)
            return i;
    }
    return -1;
}

int ChannelListModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid())
        return 0;  // 表格没有子项，只有根节点下面有行
    return m_rows + (separatorRow() >= 0 ? 1 : 0);
}

int ChannelListModel::columnCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : ColumnCount;
}

// role 表示"问的是哪方面"：显示的文字、图标、勾选状态、对齐方式……
QVariant ChannelListModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= rowCount())
        return {};

    const int channelRow = channelIndexAt(index.row());
    if (channelRow < 0) {
        // 实际通道和虚拟通道之间的分隔行：跨列显示一行小标题
        if (index.column() == NameColumn) {
            if (role == Qt::DisplayRole)
                return tr("function");
            if (role == Qt::ForegroundRole)
                return Theme::color(QStringLiteral("mutedText"));
            if (role == Qt::FontRole) {
                QFont font;
                font.setBold(true);
                return font;
            }
        }
        return {};
    }

    const ChannelStore::Channel &channel = m_store->channel(channelRow);
    const int functionIndex = m_functions ? m_functions->functionForOutputChannel(channelRow) : -1;
    const QString failure = functionIndex >= 0 ? m_functions->functionError(functionIndex) : QString();
    if (!failure.isEmpty() && role == Qt::ToolTipRole)
        return tr("脚本已暂停：%1\n点击「脚本出错」直接编辑，右键可重新运行").arg(failure);
    const bool disabled = functionIndex >= 0 && failure.isEmpty() && !m_functions->functionEnabled(functionIndex);
    if (disabled && role == Qt::ToolTipRole && index.column() == ValueColumn)
        return tr("function「%1」已停用，右键「启用 function」接着算").arg(m_functions->definition(functionIndex).name);

    switch (index.column()) {
    case NameColumn:
        // 名字就是地址(还没起名)：名字那一格不重复写地址，灰色「未命名」，双击起名；编辑框里先空着
        if (channel.unnamed()) {
            if (role == Qt::DisplayRole)
                return tr("未命名");
            if (role == Qt::EditRole)
                return QString();
            if (role == Qt::ForegroundRole)
                return Theme::color(QStringLiteral("mutedText"));
            if (role == Qt::ToolTipRole)
                return tr("还没起名，双击起个名称(通道 %1 不变)").arg(channel.address);
        }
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

    case AddressColumn:
        // 地址跟名字分开：侧边栏改名不影响它(Modbus 寄存器 40001，别的连接方式 CH0)
        if (role == Qt::DisplayRole) {
            if (channel.staticChannel)
                return channel.stale ? tr("静态 · 上次") : tr("静态");
            return channel.address;
        }
        if (role == Qt::ForegroundRole)
            return Theme::color(QStringLiteral("mutedText"));
        if (role == Qt::ToolTipRole && channel.staticChannel)
            return channel.stale ? tr("静态通道(设备发「#VAL 名字=值」，变了才发)。现在是上次连接时的值，设备还没发新的")
                                 : tr("静态通道(设备发「#VAL 名字=值」，变了才发)：值一直保持到设备发新的");
        if (role == Qt::FontRole)
            return QFontDatabase::systemFont(QFontDatabase::FixedFont);
        if (role == Qt::ToolTipRole && !channel.address.isEmpty())
            return tr("这一路在设备里的位置：Modbus 是寄存器地址，别的连接方式是第几路(CH0)。改名称不影响它");
        break;

    case ValueColumn:
        if (!failure.isEmpty() && role == Qt::ForegroundRole)
            return Theme::color(QStringLiteral("accent"));
        if ((disabled || (channel.staticChannel && channel.stale)) && role == Qt::ForegroundRole)
            return Theme::color(QStringLiteral("mutedText"));  // 停用的、静态通道上次的值：灰色
        if (role == Qt::DisplayRole) {
            if (!failure.isEmpty())
                return tr("脚本出错");
            if (disabled)
                return tr("已停用");
            const float value = m_store->latestValue(channelRow);
            if (!std::isfinite(value))
                return QStringLiteral("—");
            return QString::number(value, 'g', 6);
        }
        if (role == Qt::TextAlignmentRole)
            return int(Qt::AlignRight | Qt::AlignVCenter);
        if (role == Qt::FontRole) {
            QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
            font.setUnderline(!failure.isEmpty()); // 可点击错误入口，不只靠颜色提示
            return font;
        }
        break;

    case UnitColumn:
        if (role == Qt::DisplayRole || role == Qt::EditRole)
            return channel.unit;
        if (role == Qt::ForegroundRole)
            return Theme::color(QStringLiteral("mutedText"));
        if (role == Qt::ToolTipRole)
            return tr("双击改单位，清空恢复设备给的单位(%1)").arg(channel.deviceUnit);
        break;
    }
    return {};
}

Qt::ItemFlags ChannelListModel::flags(const QModelIndex &index) const
{
    if (channelIndexAt(index.row()) < 0)
        return Qt::NoItemFlags;
    Qt::ItemFlags flags = QAbstractTableModel::flags(index);
    if (index.column() == NameColumn || index.column() == UnitColumn)
        flags |= Qt::ItemIsEditable;
    return flags;
}

bool ChannelListModel::setData(const QModelIndex &index, const QVariant &value, int role)
{
    const int channelRow = channelIndexAt(index.row());
    if (role != Qt::EditRole || channelRow < 0)
        return false;
    if (index.column() == NameColumn) {
        // 改回跟设备给的一样、或者清空：都当成不用自己的名字了
        const QString name = value.toString().trimmed();
        const ChannelStore::Channel &channel = m_store->channel(channelRow);
        m_store->setAlias(channelRow, name == channel.deviceName ? QString() : name);
        return true;
    }
    if (index.column() == UnitColumn) {
        const QString unit = value.toString().trimmed();
        const ChannelStore::Channel &channel = m_store->channel(channelRow);
        m_store->setUnit(channelRow, unit == channel.deviceUnit ? QString() : unit);
        return true;
    }
    return false;
}

QVariant ChannelListModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal)
        return {};
    // 表头跟下面的数据对齐：数值靠右，别的靠左(默认是居中，上下看着是歪的)
    if (role == Qt::TextAlignmentRole)
        return int((section == ValueColumn ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
    if (role != Qt::DisplayRole)
        return {};

    switch (section) {
    case NameColumn:
        return tr("名称");
    case AddressColumn:
        return tr("通道");  // 这一路在设备里的位置：Modbus 是寄存器地址 40001，别的连接方式是 CH0
    case ValueColumn:
        return tr("数值");
    case UnitColumn:
        return tr("单位");
    }
    return {};
}

void ChannelListModel::refreshValues()
{
    if (rowCount() > 0)
        emit dataChanged(index(0, ValueColumn), index(rowCount() - 1, ValueColumn),
                         {Qt::DisplayRole, Qt::ToolTipRole, Qt::ForegroundRole, Qt::FontRole});
}
