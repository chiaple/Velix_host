#include "ui/channelpanel.h"

#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QTableView>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QPushButton>

#include "data/channelstore.h"
#include "data/functionmanager.h"
#include "data/virtualchannelmanager.h"
#include "ui/functiondialog.h"

#include <QMenu>
#include "ui/channellistmodel.h"


ChannelPanel::ChannelPanel(ChannelStore *store, VirtualChannelManager *virtualChannels,
                           FunctionManager *functions, QWidget *parent)
    : QWidget(parent)
{
    auto *model = new ChannelListModel(store, this);
    model->setVirtualChannels(virtualChannels);
    model->setFunctions(functions);

    auto *table = new QTableView(this);
    table->setModel(model);
    table->setShowGrid(false);
    table->setWordWrap(false);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setObjectName(QStringLiteral("channelTable"));
    table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    table->setToolTip(tr("Ctrl/⌘ 或 Shift 多选通道，再点击「添加到波形」"));
    connect(table, &QTableView::clicked, this, [this, store, model, virtualChannels, functions](const QModelIndex &index) {
        const int channel = model->channelIndexAt(index.row());
        const int functionIndex = functions ? functions->functionForOutputChannel(channel) : -1;
        if (channel >= 0 && index.column() == ChannelListModel::ValueColumn && functionIndex >= 0
            && !functions->functionError(functionIndex).isEmpty()) {
            FunctionDialog dialog(store, virtualChannels, functions, FunctionDialog::Target::Function,
                                  functionIndex, this);
            dialog.exec();
            return;
        }
        if (channel >= 0 && index.column() == ChannelListModel::ValueColumn && virtualChannels
            && !virtualChannels->channelError(channel).isEmpty()) {
            FunctionDialog dialog(store, virtualChannels, functions, FunctionDialog::Target::VirtualChannel,
                                  channel, this);
            dialog.exec();
        }
    });
    // 双击名字、或者选中后按 F2：就地改名(只有名字那一列能改，见 ChannelListModel::flags)
    table->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);

    // 右键：改名、恢复设备给的名字
    table->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(table, &QTableView::customContextMenuRequested, this, [this, table, store, model, virtualChannels, functions](const QPoint &pos) {
        const QModelIndex index = table->indexAt(pos);
        if (!index.isValid())
            return;
        const int row = model->channelIndexAt(index.row());
        if (row < 0)
            return;
        QMenu menu(table);

        // function 的输出通道也标记成虚拟通道，但它归所属 function 管，
        // 不能走 VirtualChannelManager 的删除（那边不认识它）
        const int functionIndex = functions ? functions->functionForOutputChannel(row) : -1;
        if (functionIndex >= 0) {
            menu.addAction(tr("编辑 function…"), this, [this, store, virtualChannels, functions, functionIndex] {
                FunctionDialog dialog(store, virtualChannels, functions, FunctionDialog::Target::Function,
                                      functionIndex, this);
                dialog.exec();
            });
            menu.addAction(tr("删除 function…"), this, [this, store, functions, functionIndex, row] {
                if (QMessageBox::question(this, tr("删除 function"),
                                          tr("删除「%1」以及它的所有输出通道吗？").arg(store->channel(row).name))
                    != QMessageBox::Yes)
                    return;
                QString error;
                if (!functions->removeFunction(functionIndex, &error))
                    QMessageBox::warning(this, tr("删除 function"), error);
            });
            menu.exec(table->viewport()->mapToGlobal(pos));
            return;
        }

        if (virtualChannels && store->channel(row).virtualChannel) {
            menu.addAction(tr("编辑 function…"), this, [this, virtualChannels, functions, store, row] {
                FunctionDialog dialog(store, virtualChannels, functions, FunctionDialog::Target::VirtualChannel,
                                      row, this);
                dialog.exec();
            });
            if (!virtualChannels->channelError(row).isEmpty()) {
                menu.addAction(tr("重新运行"), this, [this, virtualChannels, row] {
                    QString error;
                    if (!virtualChannels->restartChannel(row, &error))
                        QMessageBox::warning(this, tr("function"), error);
                });
            }
            menu.addAction(tr("删除 function…"), this, [this, store, virtualChannels, row] {
                if (QMessageBox::question(this, tr("删除 function"),
                                          tr("确定删除「%1」吗？").arg(store->channel(row).name))
                    != QMessageBox::Yes)
                    return;
                QString error;
                if (!virtualChannels->removeVirtualChannel(row, &error))
                    QMessageBox::warning(this, tr("删除 function"), error);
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
    table->horizontalHeader()->setSectionResizeMode(ChannelListModel::NameColumn, QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(ChannelListModel::ValueColumn, QHeaderView::Fixed);
    table->horizontalHeader()->setSectionResizeMode(ChannelListModel::UnitColumn,
                                                    QHeaderView::ResizeToContents);
    table->setColumnWidth(ChannelListModel::ValueColumn, 96);

    // 分隔行跨所有列显示「虚拟通道」；模型重置后要重新设
    auto updateSeparatorSpan = [table, model] {
        table->clearSpans();
        const int row = model->separatorRow();
        if (row >= 0)
            table->setSpan(row, 0, 1, ChannelListModel::ColumnCount);
    };
    connect(store, &ChannelStore::channelsChanged, this, updateSeparatorSpan);
    connect(model, &QAbstractItemModel::modelReset, this, updateSeparatorSpan);
    updateSeparatorSpan();

    // 加号直接浮在表头最左边，不占一整行高度
    table->horizontalHeader()->setMinimumHeight(30);
    auto *addFunction = new QToolButton(table->horizontalHeader());
    addFunction->setObjectName(QStringLiteral("addFunction"));
    addFunction->setText(QStringLiteral("+"));
    addFunction->setToolTip(tr("新增 function：用 JavaScript 计算或生成通道"));
    addFunction->setAutoRaise(true);
    addFunction->setFixedSize(26, 26);
    addFunction->move(2, 2);
    addFunction->setEnabled(virtualChannels != nullptr || functions != nullptr);
    addFunction->raise();
    connect(addFunction, &QToolButton::clicked, this, [this, store, virtualChannels, functions] {
        FunctionDialog dialog(store, virtualChannels, functions, FunctionDialog::Target::New, -1, this);
        dialog.exec();
    });

    // 没有数据时表格是空的，给个提示
    auto *hint = new QLabel(tr("还没有通道\n连接后收到数据会自动出现"), this);
    hint->setProperty("role", "hint");
    hint->setAlignment(Qt::AlignCenter);
    auto updateHint = [this, store, hint, table] {
        hint->setVisible(store->count() == 0);
        table->setVisible(store->count() > 0);
        emit countChanged(store->count());
    };
    connect(store, &ChannelStore::channelsChanged, this, updateHint);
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
    auto *bind = new QPushButton(tr("添加到波形"), this);
    auto *noMatches = new QLabel(tr("没有匹配的通道"), this);
    noMatches->setProperty("role", "hint");
    noMatches->setAlignment(Qt::AlignCenter);
    bind->setObjectName(QStringLiteral("bindSelectedChannels"));
    bind->setEnabled(false);
    connect(table->selectionModel(), &QItemSelectionModel::selectionChanged, this, [table, bind] {
        bind->setEnabled(!table->selectionModel()->selectedRows().isEmpty());
    });
    connect(bind, &QPushButton::clicked, this, [this, model, table] {
        QList<int> channels;
        for (const auto &index : table->selectionModel()->selectedRows()) {
            const int channel = model->channelIndexAt(index.row());
            if (channel >= 0 && !table->isRowHidden(index.row()))
                channels.append(channel);
        }
        if (!channels.isEmpty())
            emit channelsRequested(channels);
    });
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
    layout->addWidget(search);
    layout->addWidget(bind);
    layout->addWidget(noMatches);
    layout->addWidget(table, 1);
    layout->addWidget(hint, 1);
}
