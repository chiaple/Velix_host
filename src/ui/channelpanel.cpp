#include "ui/channelpanel.h"

#include <QHeaderView>
#include <QLabel>
#include <QMenu>
#include <QTableView>
#include <QTimer>
#include <QVBoxLayout>

#include "data/channelstore.h"
#include "ui/channellistmodel.h"

ChannelPanel::ChannelPanel(ChannelStore *store, QWidget *parent)
    : QWidget(parent)
{
    auto *model = new ChannelListModel(store, this);

    auto *table = new QTableView(this);
    table->setModel(model);
    table->setShowGrid(false);
    table->setWordWrap(false);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    // 双击名字、或者选中后按 F2：就地改名(只有名字那一列能改，见 ChannelListModel::flags)
    table->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);

    // 右键：改名、恢复设备给的名字
    table->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(table, &QTableView::customContextMenuRequested, this, [table, store](const QPoint &pos) {
        const QModelIndex index = table->indexAt(pos);
        if (!index.isValid())
            return;
        const int row = index.row();
        QMenu menu(table);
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
    layout->addWidget(table, 1);
    layout->addWidget(hint, 1);
}
