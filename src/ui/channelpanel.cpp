#include "ui/channelpanel.h"

#include <QHeaderView>
#include <QLabel>
#include <QTableView>
#include <QTimer>
#include <QVBoxLayout>

#include "data/channelstore.h"
#include "ui/channellistmodel.h"

ChannelPanel::ChannelPanel(ChannelStore *store, QWidget *parent)
    : QWidget(parent)
{
    auto *title = new QLabel(tr("通道"), this);
    title->setProperty("role", "sectionTitle");

    auto *model = new ChannelListModel(store, this);

    auto *table = new QTableView(this);
    table->setModel(model);
    table->setShowGrid(false);
    table->setWordWrap(false);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->verticalHeader()->hide();
    table->verticalHeader()->setDefaultSectionSize(26);
    table->horizontalHeader()->setSectionResizeMode(ChannelListModel::NameColumn, QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(ChannelListModel::ValueColumn, QHeaderView::Fixed);
    table->horizontalHeader()->setSectionResizeMode(ChannelListModel::UnitColumn, QHeaderView::Fixed);
    table->setColumnWidth(ChannelListModel::ValueColumn, 96);
    table->setColumnWidth(ChannelListModel::UnitColumn, 48);

    // 没有数据时表格是空的，给个提示
    auto *hint = new QLabel(tr("还没有通道\n连接后收到数据会自动出现"), this);
    hint->setProperty("role", "hint");
    hint->setAlignment(Qt::AlignCenter);
    auto updateHint = [store, hint, table, title] {
        hint->setVisible(store->count() == 0);
        table->setVisible(store->count() > 0);
        title->setText(store->count() > 0 ? tr("通道 %1").arg(store->count()) : tr("通道"));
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
    layout->addWidget(title);
    layout->addWidget(table, 1);
    layout->addWidget(hint, 1);
}
