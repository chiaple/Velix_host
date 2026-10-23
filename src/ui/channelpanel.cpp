#include "ui/channelpanel.h"

#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QTableView>
#include <QTimer>
#include <QVBoxLayout>

#include "data/channelstore.h"
#include "ui/channellistmodel.h"

ChannelPanel::ChannelPanel(ChannelStore *store, QWidget *parent)
    : QWidget(parent)
    , m_store(store)
{
    auto *title = new QLabel(tr("通道"), this);
    title->setProperty("role", "sectionTitle");

    auto *showAll = new QPushButton(tr("全选"), this);
    auto *hideAll = new QPushButton(tr("全不选"), this);
    showAll->setProperty("size", "small");
    hideAll->setProperty("size", "small");
    connect(showAll, &QPushButton::clicked, this, [this] { setAllVisible(true); });
    connect(hideAll, &QPushButton::clicked, this, [this] { setAllVisible(false); });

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
    auto updateHint = [this, hint, table] {
        hint->setVisible(m_store->count() == 0);
        table->setVisible(m_store->count() > 0);
    };
    connect(store, &ChannelStore::channelsChanged, this, updateHint);
    updateHint();

    // 数值每秒刷新 10 次
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, model, &ChannelListModel::refreshValues);
    timer->start(100);

    auto *header = new QHBoxLayout;
    header->addWidget(title);
    header->addStretch();
    header->addWidget(showAll);
    header->addWidget(hideAll);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    layout->addLayout(header);
    layout->addWidget(table, 1);
    layout->addWidget(hint, 1);
}

void ChannelPanel::setAllVisible(bool visible)
{
    for (int i = 0; i < m_store->count(); ++i)
        m_store->setVisible(i, visible);
}
