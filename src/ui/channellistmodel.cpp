#include "ui/channellistmodel.h"
#include "data/channelprofiles.h"

#include <QColor>
#include <QFont>
#include <QFontDatabase>
#include <QMimeData>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "data/channelstore.h"
#include "data/frametime.h"
#include "data/functionmanager.h"
#include "data/timewindow.h"
#include "ui/theme.h"

ChannelListModel::ChannelListModel(ChannelStore *store, QObject *parent)
    : QAbstractTableModel(parent)
    , m_store(store)
    , m_fixedFont(QFontDatabase::systemFont(QFontDatabase::FixedFont))
    , m_fixedUnderlineFont(m_fixedFont)
{
    m_fixedUnderlineFont.setUnderline(true);
    rebuild();
    // 通道数量、名称变了：整张表重新来过
    connect(m_store, &ChannelStore::channelsChanged, this, [this] {
        m_lastTotalFrames = -1;
        beginResetModel();
        rebuild();
        endResetModel();
    });
}

void ChannelListModel::setFunctions(FunctionManager *manager)
{
    if (m_functions == manager)
        return;
    if (m_functions)
        disconnect(m_functions, nullptr, this, nullptr);
    m_functions = manager;
    if (m_functions) {
        connect(m_functions, &FunctionManager::functionStateChanged, this, [this] { refreshValues(true); });
        connect(m_functions, &FunctionManager::definitionsChanged, this, [this] { refreshValues(true); });
    }
}

namespace {
constexpr int kPreviewRow = -3;
constexpr int kIntervalRow = -2;  // m_rowChannel 里「帧间隔 Δt」那一行
}

void ChannelListModel::setTimeWindow(TimeWindow *window)
{
    m_window = window;
    auto sync = [this] {
        const double interval = m_window ? m_window->frameIntervalUs() : 0.0;
        if (interval == m_intervalUs)
            return;
        if ((interval > 0.0) != (m_intervalUs > 0.0)) {  // 这一行要出现 / 消失
            beginResetModel();
            m_intervalUs = interval;
            rebuild();
            endResetModel();
            return;
        }
        m_intervalUs = interval;
        for (int row = 0; row < int(m_rowChannel.size()); ++row) {
            if (m_rowChannel[size_t(row)] == kIntervalRow)
                emit dataChanged(index(row, 0), index(row, ColumnCount - 1));
        }
    };
    connect(window, &TimeWindow::changed, this, sync);
    sync();
}

bool ChannelListModel::isIntervalRow(int row) const
{
    return row >= 0 && row < int(m_rowChannel.size()) && m_rowChannel[size_t(row)] == kIntervalRow;
}

void ChannelListModel::setDisplayCounts(int preview, int received)
{
    if (m_previewCount == preview && m_receivedWidth == received)
        return;
    beginResetModel();
    m_previewCount = preview;
    m_receivedWidth = received;
    rebuild();
    endResetModel();
}

bool ChannelListModel::isPreviewOnly(int row) const
{
    return row >= 0 && row < rowCount() && m_rowChannel[size_t(row)] == kPreviewRow;
}

void ChannelListModel::rebuild()
{
    m_rowChannel.clear();
    m_rowTitle.clear();
    // 显示顺序按组排，存储槽位保持稳定；后到的设备通道也不会混进别的组
    std::vector<int> actual, statics, functions;
    m_deviceCount = m_store->actualChannelCount();
    if (m_previewCount)
        m_deviceCount = m_previewCount;
    else if (m_receivedWidth >= 0)
        m_deviceCount = qMin(m_deviceCount, m_receivedWidth);
    for (int n = 0; n < m_deviceCount; ++n)
        actual.push_back(n < m_store->actualChannelCount() ? m_store->actualChannelIndex(n) : kPreviewRow);
    for (int i = 0; i < m_store->count(); ++i) {
        const ChannelStore::Channel &channel = m_store->channel(i);
        if (channel.staticChannel)
            statics.push_back(i);
        else if (channel.virtualChannel)
            functions.push_back(i);
    }
    const int staticCount = int(statics.size());
    if (m_intervalUs > 0.0)
        statics.insert(statics.begin(), kIntervalRow);  // 帧间隔放在静态通道那一组最上面
    const int groups = int(!actual.empty()) + int(!statics.empty()) + int(!functions.empty());
    auto add = [&](const std::vector<int> &channels, const QString &title) {
        if (channels.empty())
            return;
        if (groups > 1 && !title.isEmpty()) {
            m_rowChannel.push_back(-1);
            m_rowTitle.push_back(title);
        }
        for (int channel : channels) {
            m_rowChannel.push_back(channel);
            m_rowTitle.push_back(QString());
        }
    };
    add(actual, QString());  // 设备通道在最上面，不要标题
    add(statics, tr("静态通道 (%1)").arg(staticCount));
    add(functions, tr("计算通道 (%1)").arg(functions.size()));
}

QList<int> ChannelListModel::separatorRows() const
{
    QList<int> rows;
    for (int row = 0; row < int(m_rowChannel.size()); ++row) {
        if (m_rowChannel[size_t(row)] == -1)
            rows.append(row);
    }
    return rows;
}

int ChannelListModel::channelIndexAt(int row) const
{
    if (row < 0 || row >= int(m_rowChannel.size()))
        return -1;
    return std::max(-1, m_rowChannel[size_t(row)]);
}

int ChannelListModel::staticNumber(const ChannelStore *store, int channel)
{
    if (channel < 0 || channel >= store->count() || !store->channel(channel).staticChannel)
        return -1;
    int number = 0;
    for (int i = 0; i < channel; ++i)
        number += store->channel(i).staticChannel ? 1 : 0;
    return number;
}

int ChannelListModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid())
        return 0;  // 表格没有子项，只有根节点下面有行
    return int(m_rowChannel.size());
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

    if (isPreviewOnly(index.row())) {
        const int slot = ChannelProfiles::slotForRow(*m_store, index.row());
        if (role == Qt::DisplayRole || role == Qt::EditRole) {
            switch (index.column()) {
            case NameColumn: {
                const QString name = m_store->alias(slot);
                return name.isEmpty() && role == Qt::DisplayRole ? tr("未命名") : name;
            }
            case AddressColumn: return ChannelStore::defaultAddress(index.row());
            case ValueColumn: return QStringLiteral("—");
            case UnitColumn: return m_store->unitOverride(slot);
            }
        }
        if (role == Qt::ForegroundRole && index.column() == AddressColumn)
            return Theme::color(QStringLiteral("mutedText"));
        return {};
    }
    if (isIntervalRow(index.row())) {
        // 「帧间隔 Δt」：只读，数值和单位按大小选 µs / ms / s
        const QString text = FrameTime::formatInterval(m_intervalUs);  // 「800 µs」
        const qsizetype space = text.lastIndexOf(QLatin1Char(' '));
        switch (index.column()) {
        case NameColumn:
            if (role == Qt::DisplayRole)
                return tr("帧间隔");
            if (role == Qt::DecorationRole)
                return Theme::color(QStringLiteral("mutedText"));
            break;
        case AddressColumn:
            if (role == Qt::DisplayRole)
                return QStringLiteral("Δt");
            if (role == Qt::ForegroundRole)
                return Theme::color(QStringLiteral("mutedText"));
            if (role == Qt::FontRole)
                return m_fixedFont;
            break;
        case ValueColumn:
            if (role == Qt::DisplayRole)
                return space > 0 ? text.left(space) : text;
            if (role == Qt::FontRole)
                return m_fixedFont;
            break;
        case UnitColumn:
            if (role == Qt::DisplayRole)
                return space > 0 ? text.mid(space + 1) : QString();
            if (role == Qt::ForegroundRole)
                return Theme::color(QStringLiteral("mutedText"));
            break;
        default:
            break;
        }
        if (role == Qt::ToolTipRole)
            return tr("每帧间隔(只读)：设备发「#DT 100us」或者在底部「Δt」按钮里填的，横轴按它算时间。要改点底部的「Δt」");
        return {};
    }

    const int channelRow = channelIndexAt(index.row());
    if (channelRow < 0) {
        // 分组的小标题行：跨列显示
        if (index.column() == NameColumn) {
            if (role == Qt::DisplayRole)
                return m_rowTitle[size_t(index.row())];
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
        return tr("function 已暂停：%1\n点击「配置有误」直接编辑，右键可重新运行").arg(failure);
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
                return tr("尚未命名，双击设置名称(通道 %1 不变)").arg(channel.displayAddress());
        }
        if (role == Qt::DisplayRole || role == Qt::EditRole)  // EditRole：开始编辑时输入框里先填的文字
            return channel.name;
        if (role == Qt::DecorationRole)
            return channel.color;  // 名称前面的小色块
        if (role == Qt::ToolTipRole) {
            if (m_store->usesTemplate(channelRow))
                return tr("双击修改模板中的通道名称");
            return channel.name == channel.deviceName
                       ? tr("双击改名")
                       : tr("双击改名，名字清空就恢复设备给的名字(%1)").arg(channel.deviceName);
        }
        break;

    case AddressColumn:
        // 地址跟名字分开：侧边栏改名不影响它(Modbus 寄存器 40001，别的连接方式 CH0)
        if (role == Qt::DisplayRole) {
            if (channel.staticChannel) {
                const QString number = QStringLiteral("S%1").arg(staticNumber(m_store, channelRow));
                return channel.stale ? tr("%1 · 上次").arg(number) : number;
            }
            return channel.displayAddress();
        }
        if (role == Qt::ForegroundRole)
            return Theme::color(QStringLiteral("mutedText"));
        if (role == Qt::ToolTipRole && channel.staticChannel)
            return channel.stale ? tr("静态通道(设备发送「#VAL 名字=值」，仅在变化时发送)。当前为上次连接时的值，设备尚未发送新值")
                                 : tr("静态通道(设备发「#VAL 名字=值」，变了才发)：值一直保持到设备发新的");
        if (role == Qt::FontRole)
            return m_fixedFont;
        if (role == Qt::ToolTipRole && !channel.addressLabel.isEmpty())
            return tr("当前编号 %1，ModScan 地址 %2").arg(channel.addressLabel, channel.address);
        if (role == Qt::ToolTipRole && !channel.address.isEmpty())
            return tr("该通道在设备中的位置：Modbus 为寄存器地址，其他连接方式为通道序号(CH0)。修改名称不影响此项");
        break;

    case ValueColumn:
        if (!failure.isEmpty() && role == Qt::ForegroundRole)
            return Theme::color(QStringLiteral("accent"));
        if ((disabled || (channel.staticChannel && channel.stale)) && role == Qt::ForegroundRole)
            return Theme::color(QStringLiteral("mutedText"));  // 停用的、静态通道上次的值：灰色
        if (role == Qt::DisplayRole) {
            if (!failure.isEmpty())
                return tr("配置有误");
            if (disabled)
                return tr("已停用");
            if (m_previewCount && !channel.virtualChannel)
                return QStringLiteral("—");
            const float value = m_store->displayValue(channelRow);
            if (!std::isfinite(value))
                return QStringLiteral("—");
            return QString::number(value, 'g', 6);
        }
        if (role == Qt::FontRole)
            return failure.isEmpty() ? m_fixedFont : m_fixedUnderlineFont;  // 可点击错误入口，不只靠颜色提示
        break;

    case UnitColumn:
        if (role == Qt::DisplayRole || role == Qt::EditRole)
            return channel.unit;
        if (role == Qt::ForegroundRole)
            return Theme::color(QStringLiteral("mutedText"));
        if (role == Qt::ToolTipRole)
            return m_store->usesTemplate(channelRow) ? tr("双击修改模板中的单位")
                : tr("双击改单位，清空恢复设备给的单位(%1)").arg(channel.deviceUnit);
        break;
    }
    return {};
}

Qt::ItemFlags ChannelListModel::flags(const QModelIndex &index) const
{
    if (isIntervalRow(index.row()))
        return Qt::ItemIsEnabled;  // 只读，也不能选(不能拖到波形上)
    if (isPreviewOnly(index.row())) {
        auto flags = QAbstractTableModel::flags(index);
        if (index.column() == NameColumn || index.column() == UnitColumn)
            flags |= Qt::ItemIsEditable;
        return flags;
    }
    if (channelIndexAt(index.row()) < 0)
        return Qt::NoItemFlags;
    Qt::ItemFlags flags = QAbstractTableModel::flags(index) | Qt::ItemIsDragEnabled;
    if (index.column() == NameColumn || index.column() == UnitColumn)
        flags |= Qt::ItemIsEditable;
    return flags;
}

bool ChannelListModel::setData(const QModelIndex &index, const QVariant &value, int role)
{
    const int channelRow = channelIndexAt(index.row());
    if (role == Qt::EditRole && isPreviewOnly(index.row())) {
        const int slot = ChannelProfiles::slotForRow(*m_store, index.row());
        if (index.column() == NameColumn)
            m_store->setAlias(slot, value.toString());
        else if (index.column() == UnitColumn)
            m_store->setUnit(slot, value.toString());
        else
            return false;
        return true;
    }
    if (role != Qt::EditRole || channelRow < 0)
        return false;
    if (index.column() == NameColumn) {
        // 模板内即使与设备同名也要保存，避免设备更新名称时丢失。
        const QString name = value.toString().trimmed();
        const ChannelStore::Channel &channel = m_store->channel(channelRow);
        m_store->setAlias(channelRow, !m_store->usesTemplate(channelRow) && name == channel.deviceName ? QString() : name);
        return true;
    }
    if (index.column() == UnitColumn) {
        const QString unit = value.toString().trimmed();
        const ChannelStore::Channel &channel = m_store->channel(channelRow);
        m_store->setUnit(channelRow, !m_store->usesTemplate(channelRow) && unit == channel.deviceUnit ? QString() : unit);
        return true;
    }
    return false;
}

QStringList ChannelListModel::mimeTypes() const
{
    return {channelMimeType()};
}

QMimeData *ChannelListModel::mimeData(const QModelIndexList &indexes) const
{
    // 选中一行时每一列都在里面：取最上面的那个通道
    int row = -1;
    for (const QModelIndex &index : indexes) {
        if (channelIndexAt(index.row()) >= 0 && (row < 0 || index.row() < row))
            row = index.row();
    }
    if (row < 0)
        return nullptr;
    auto *mime = new QMimeData;
    const QString name = m_store->channel(channelIndexAt(row)).name;
    mime->setData(channelMimeType(), name.toUtf8());
    mime->setText(name);
    return mime;
}

QVariant ChannelListModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal)
        return {};
    // 表头跟下面的数据对齐：所有列统一靠左(默认是居中，上下看着是歪的)
    if (role == Qt::TextAlignmentRole)
        return int(Qt::AlignLeft | Qt::AlignVCenter);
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

void ChannelListModel::refreshValues(bool force)
{
    if (rowCount() <= 0)
        return;
    const qint64 total = m_store->totalFrames();
    const quint64 rewrite = m_store->rewriteRevision();
    quint64 staticState = 14695981039346656037ULL;
    for (int i = 0; i < m_store->count(); ++i) {
        const ChannelStore::Channel &ch = m_store->channel(i);
        if (!ch.staticChannel)
            continue;
        quint32 bits = 0;
        std::memcpy(&bits, &ch.heldValue, sizeof(bits));
        staticState ^= quint64(ch.updatedMs);
        staticState *= 1099511628211ULL;
        staticState ^= (quint64(bits) << 1) | (ch.stale ? 1ULL : 0ULL);
        staticState *= 1099511628211ULL;
    }
    if (!force && total == m_lastTotalFrames && rewrite == m_lastRewrite && staticState == m_lastStaticState)
        return;
    m_lastTotalFrames = total;
    m_lastRewrite = rewrite;
    m_lastStaticState = staticState;
    emit dataChanged(index(0, ValueColumn), index(rowCount() - 1, ValueColumn),
                     {Qt::DisplayRole, Qt::ToolTipRole, Qt::ForegroundRole, Qt::FontRole});
}
