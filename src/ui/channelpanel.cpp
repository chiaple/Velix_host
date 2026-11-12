#include "ui/channelpanel.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QSettings>
#include <QMessageBox>
#include <QTableView>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <functional>
#include <memory>

#include "data/channelstore.h"
#include "data/channelsender.h"
#include "data/functionmanager.h"
#include "ui/functiondialog.h"

#include <QMenu>
#include "ui/channellistmodel.h"
#include "ui/helptext.h"

namespace {

// 控件显示出来、大小变了时调一下 callback(给只有 lambda、没有自己类的地方用)
class ResizeWatcher : public QObject
{
public:
    ResizeWatcher(std::function<void()> callback, QObject *parent)
        : QObject(parent)
        , m_callback(std::move(callback))
    {
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() == QEvent::Resize || event->type() == QEvent::Show)
            m_callback();
        return QObject::eventFilter(watched, event);
    }

private:
    std::function<void()> m_callback;
};

} // namespace


ChannelPanel::ChannelPanel(ChannelStore *store, FunctionManager *functions, QWidget *parent)
    : QWidget(parent)
{
    auto *model = new ChannelListModel(store, this);
    model->setFunctions(functions);

    auto *table = new QTableView(this);
    table->setModel(model);
    table->setShowGrid(false);
    table->setWordWrap(false);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setObjectName(QStringLiteral("channelTable"));
    table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    table->setToolTip(tr("Ctrl/⌘ 或 Shift 多选通道，右键「添加到波形」"));

    m_selectedChannels = [model, table] {
        QList<int> channels;
        for (const auto &index : table->selectionModel()->selectedRows()) {
            const int channel = model->channelIndexAt(index.row());
            if (channel >= 0 && !table->isRowHidden(index.row()))
                channels.append(channel);
        }
        return channels;
    };
    // 点「脚本出错」：直接打开所属 function 改代码
    connect(table, &QTableView::clicked, this, [this, store, model, functions](const QModelIndex &index) {
        const int channel = model->channelIndexAt(index.row());
        const int functionIndex = functions ? functions->functionForOutputChannel(channel) : -1;
        if (channel >= 0 && index.column() == ChannelListModel::ValueColumn && functionIndex >= 0
            && !functions->functionError(functionIndex).isEmpty()) {
            FunctionDialog dialog(store, functions, functionIndex, this);
            dialog.exec();
        }
    });
    // 双击名字、或者选中后按 F2：就地改名(只有名字那一列能改，见 ChannelListModel::flags)
    table->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);

    // 右键：改名、恢复设备给的名字
    table->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(table, &QTableView::customContextMenuRequested, this, [this, table, store, model, functions](const QPoint &pos) {
        const QModelIndex index = table->indexAt(pos);
        if (!index.isValid())
            return;
        const int row = model->channelIndexAt(index.row());
        if (row < 0)
            return;
        // 右键点在没选中的行上：只选这一行(跟文件管理器一样)；点在选中的行上：保留多选
        if (!table->selectionModel()->isRowSelected(index.row(), QModelIndex()))
            table->selectionModel()->select(index, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        QMenu menu(table);
        // 「添加到波形」子菜单：工作台往里填当前页面的波形(打开时每个波形上显示编号)
        const QList<int> channels = selectedChannels();
        QMenu *targets = menu.addMenu(channels.size() > 1 ? tr("添加到波形(%1 个通道)").arg(channels.size())
                                                          : tr("添加到波形"));
        emit waveformMenuRequested(targets, channels);
        // 「… · 已发送」记的是发出去的值，不能再拿来发送
        if (!ChannelSender::isEchoChannelName(store->channel(row).name))
            menu.addAction(tr("配置通道发送…"), this, [this, row] { emit channelSendRequested(row); });
        menu.addSeparator();

        // function 的输出通道：编辑 / 重新运行 / 删除整个 function，下面照样能改名、改单位
        const int functionIndex = functions ? functions->functionForOutputChannel(row) : -1;
        if (functionIndex >= 0) {
            menu.addAction(tr("编辑 function…"), this, [this, store, functions, functionIndex] {
                FunctionDialog dialog(store, functions, functionIndex, this);
                dialog.exec();
            });
            if (!functions->functionError(functionIndex).isEmpty()) {
                menu.addAction(tr("重新运行"), this, [this, functions, functionIndex] {
                    QString error;
                    if (!functions->restartFunction(functionIndex, &error))
                        QMessageBox::warning(this, tr("function"), error);
                });
            }
            menu.addAction(tr("删除 function…"), this, [this, functions, functionIndex] {
                if (QMessageBox::question(this, tr("删除 function"),
                                          tr("删除「%1」以及它的所有输出通道吗？")
                                              .arg(functions->definition(functionIndex).name))
                    != QMessageBox::Yes)
                    return;
                QString error;
                if (!functions->removeFunction(functionIndex, &error))
                    QMessageBox::warning(this, tr("删除 function"), error);
            });
            menu.addSeparator();
        }
        // 不属于任何 function 的生成通道(比如通道发送的「… · 已发送」)：可以直接删
        if (functionIndex < 0 && store->channel(row).virtualChannel) {
            menu.addAction(tr("删除通道…"), this, [this, store, row] {
                if (QMessageBox::question(this, tr("删除通道"), tr("删除「%1」以及它记下的数据吗？").arg(store->channel(row).name))
                    != QMessageBox::Yes)
                    return;
                store->removeVirtualChannel(row);  // 控件里记着的编号、function 的输出编号都会跟着挪
            });
            menu.addSeparator();
        }
        menu.addAction(tr("改名…"), table, [table, index] {
            table->edit(index.siblingAtColumn(ChannelListModel::NameColumn));
        });
        QAction *restoreName = menu.addAction(tr("恢复设备给的名字(%1)").arg(store->channel(row).deviceName),
                                              store, [store, row] { store->setAlias(row, QString()); });
        restoreName->setEnabled(!store->alias(row).isEmpty());
        menu.addSeparator();
        menu.addAction(tr("改单位…"), table, [table, index] {
            table->edit(index.siblingAtColumn(ChannelListModel::UnitColumn));
        });
        QAction *restoreUnit = menu.addAction(tr("恢复设备给的单位(%1)").arg(store->channel(row).deviceUnit),
                                              store, [store, row] { store->setUnit(row, QString()); });
        restoreUnit->setEnabled(!store->unitOverride(row).isEmpty());
        menu.exec(table->viewport()->mapToGlobal(pos));
    });
    table->verticalHeader()->hide();
    table->verticalHeader()->setDefaultSectionSize(26);
    // 列宽跟资源管理器一样自己拖：按住表头两列之间的分隔线拖动，双击分隔线按内容自动调宽。
    // 最后一列(单位)占剩下的地方。拖过的宽度存在系统设置里，下次打开还是这样
    QHeaderView *header = table->horizontalHeader();
    header->setSectionResizeMode(QHeaderView::Interactive);
    header->setStretchLastSection(true);
    header->setMinimumSectionSize(36);
    // 侧边栏窄，不要横向滚动条(最后一列占剩下的地方)
    table->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    static const int kDefaults[] = {104, 56, 88};  // 通道、地址、数值(侧边栏最窄 320 时，单位那一列也放得下)
    constexpr int kLastColumnRoom = 56;            // 给最后一列(单位)至少留这么宽(表头「单位」两个字放得下)
    const QList<QVariant> saved = QSettings().value(QStringLiteral("channelList/columnWidths")).toList();
    for (int column = 0; column < 3; ++column)
        table->setColumnWidth(column, qMax(36, saved.value(column, kDefaults[column]).toInt()));

    // 前三列加起来不能超过表格的宽度(给单位留一点)：没有横向滚动条，拖出去的分隔线就抓不回来了。
    // 用户拖宽一列时，先从别的列里最宽的那列让出地方；侧边栏变窄时缩最宽的那一列
    static const int kMinimums[] = {60, 40, 60};  // 被挤的时候最窄缩到多少(数值再窄就只剩「0…」了)
    auto clamping = std::make_shared<bool>(false);
    auto clamp = [table, header, clamping](int section) {
        if (*clamping)
            return;
        // 还没显示出来、还没排好(刚建好时表格只有几十像素宽)：不动，不然存好的宽度被缩没了
        const int available = table->viewport()->width() - kLastColumnRoom;
        if (!table->isVisible() || available < 150)
            return;
        int total = 0;
        for (int column = 0; column < 3; ++column)
            total += header->sectionSize(column);
        int overflow = total - available;
        if (overflow <= 0)
            return;
        *clamping = true;
        // 先缩别的列里最宽的(拖哪一列就保住哪一列，跟它抢地方)，别的都缩到最窄了才缩正在拖的这一列
        while (overflow > 0) {
            int target = -1;
            for (int column = 0; column < 3; ++column) {
                if (column == section || header->sectionSize(column) <= kMinimums[column])
                    continue;
                if (target < 0 || header->sectionSize(column) > header->sectionSize(target))
                    target = column;
            }
            if (target < 0) {
                if (section < 0 || section >= 3 || header->sectionSize(section) <= kMinimums[section])
                    break;  // 都缩到最窄了
                target = section;
            }
            const int shrink = qMin(overflow, header->sectionSize(target) - kMinimums[target]);
            header->resizeSection(target, header->sectionSize(target) - shrink);
            overflow -= shrink;
        }
        *clamping = false;
    };
    connect(header, &QHeaderView::sectionResized, this, [header, clamp, clamping](int section) {
        if (*clamping)
            return;
        clamp(section < 3 ? section : -1);
        if (section >= 3)
            return;  // 单位那一列是占剩下的，不用存(侧边栏变窄时自动缩的也不存，变宽了还是原来的)
        QList<QVariant> widths;
        for (int column = 0; column < 3; ++column)
            widths.append(header->sectionSize(column));
        QSettings().setValue(QStringLiteral("channelList/columnWidths"), widths);
    });
    // 表格显示出来、变宽变窄(拖侧边栏)时也查一遍：存着的宽度太宽(以前拖出去过)，打开时就缩回来
    table->viewport()->installEventFilter(new ResizeWatcher([clamp] { clamp(-1); }, table->viewport()));
    connect(header, &QHeaderView::sectionHandleDoubleClicked, table, [table, clamp](int column) {
        table->resizeColumnToContents(column);
        clamp(column);
    });
    // 右键表头：调乱了一下恢复
    header->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(header, &QWidget::customContextMenuRequested, this, [table, header](const QPoint &pos) {
        QMenu menu;
        menu.addAction(tr("恢复默认列宽"), table, [table] {
            for (int column = 0; column < 3; ++column)
                table->setColumnWidth(column, kDefaults[column]);
        });
        menu.exec(header->mapToGlobal(pos));
    });

    // 分隔行跨所有列显示「function」；模型重置后要重新设
    auto updateSeparatorSpan = [table, model] {
        table->clearSpans();
        const int row = model->separatorRow();
        if (row >= 0)
            table->setSpan(row, 0, 1, ChannelListModel::ColumnCount);
    };
    connect(store, &ChannelStore::channelsChanged, this, updateSeparatorSpan);
    connect(model, &QAbstractItemModel::modelReset, this, updateSeparatorSpan);
    updateSeparatorSpan();

    // 新增 function 的按钮：放在搜索框右边(以前浮在表头左上角，把「名称」挤歪了)，写一个斜体的 f
    table->horizontalHeader()->setMinimumHeight(30);
    auto *addFunction = new QToolButton(this);
    addFunction->setObjectName(QStringLiteral("addFunction"));
    addFunction->setText(QStringLiteral("f"));
    addFunction->setToolTip(tr("新增 function：用 JavaScript 计算或生成通道"));
    addFunction->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);  // 跟搜索框一样高
    addFunction->setEnabled(functions != nullptr);
    connect(addFunction, &QToolButton::clicked, this, [this, store, functions] {
        FunctionDialog dialog(store, functions, -1, this);
        dialog.exec();
    });

    // 没有数据时表格是空的，给个提示
    auto *hint = new QLabel(tr("还没有通道\n连接后收到数据会自动出现"), this);
    hint->setProperty("role", "hint");
    hint->setAlignment(Qt::AlignCenter);
    auto updateHint = [this, store, hint, table] {
        hint->setVisible(store->count() == 0 && HelpText::shown());  // 关了说明文字就空着
        table->setVisible(store->count() > 0);
        emit countChanged(store->count());
    };
    connect(store, &ChannelStore::channelsChanged, this, updateHint);
    connect(HelpText::notifier(), &HelpText::Notifier::changed, this, updateHint);
    updateHint();

    // 数值每秒刷新 10 次
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, model, &ChannelListModel::refreshValues);
    timer->start(100);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    auto *search = new QLineEdit(this);
    search->setObjectName(QStringLiteral("channelSearch"));
    search->setPlaceholderText(tr("搜索通道名称或单位"));
    search->setClearButtonEnabled(true);
    auto *noMatches = new QLabel(tr("没有匹配的通道"), this);
    noMatches->setProperty("role", "hint");
    noMatches->setAlignment(Qt::AlignCenter);
    auto filter = [store, model, table, search, noMatches] {
        bool actualVisible = false, virtualVisible = false;
        const QString query = search->text().trimmed();
        for (int row = 0; row < model->rowCount(); ++row) {
            const int channel = model->channelIndexAt(row);
            if (channel < 0)
                continue;
            const auto &value = store->channel(channel);
            const bool shown = (value.name.contains(query, Qt::CaseInsensitive) || value.unit.contains(query, Qt::CaseInsensitive)
                    || value.deviceName.contains(query, Qt::CaseInsensitive));
            table->setRowHidden(row, !shown);
            if (!shown)
                table->selectionModel()->select(model->index(row, 0), QItemSelectionModel::Deselect | QItemSelectionModel::Rows);
            else if (value.virtualChannel)
                virtualVisible = true;
            else
                actualVisible = true;
        }
        if (model->separatorRow() >= 0)
            table->setRowHidden(model->separatorRow(), !actualVisible || !virtualVisible);
        noMatches->setVisible(store->count() > 0 && !actualVisible && !virtualVisible);
    };
    connect(search, &QLineEdit::textChanged, this, filter);
    connect(model, &QAbstractItemModel::modelReset, this, filter);
    filter();
    auto *searchRow = new QHBoxLayout;
    searchRow->setSpacing(6);
    searchRow->addWidget(search, 1);
    searchRow->addWidget(addFunction);
    layout->addLayout(searchRow);
    layout->addWidget(noMatches);
    layout->addWidget(table, 1);
    layout->addWidget(hint, 1);
}

QList<int> ChannelPanel::selectedChannels() const
{
    return m_selectedChannels ? m_selectedChannels() : QList<int>();
}
