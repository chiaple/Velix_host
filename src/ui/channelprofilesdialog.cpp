#include "ui/channelprofilesdialog.h"
#include "ui/channellistmodel.h"

#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include "data/channelstore.h"
#include "ui/helptext.h"

ChannelProfilesDialog::ChannelProfilesDialog(ChannelProfiles *profiles, ChannelStore *store, QWidget *parent)
    : QDialog(parent)
    , m_profiles(profiles)
    , m_store(store)
    , m_list(new QListWidget(this))
    , m_table(new QTableWidget(0, 4, this))
    , m_hint(new QLabel(this))
{
    setWindowTitle(tr("通道方案(设备代号)"));
    m_profiles->capture(*m_store);  // 通道列表里刚改的名字先记进现在的代号
    m_edited = m_profiles->all();
    m_current = m_profiles->current();

    auto *note = new QLabel(tr("下位机上电发一行「#ID 代号」，上位机按代号套用这里存的通道名和单位；换板子、切模式时发另一个代号。"
                               "这里不接板子也能编辑：左边选代号，右边逐路填名字、单位(空着就用设备给的)"),
                            this);
    note->setProperty("role", "note");
    note->setWordWrap(true);
    HelpText::attach(note);

    m_list->setMinimumWidth(170);
    m_list->setMaximumWidth(240);
    auto *add = new QPushButton(tr("＋ 新建"), this);
    auto *rename = new QPushButton(tr("重命名"), this);
    auto *remove = new QPushButton(tr("删除"), this);
    remove->setProperty("role", "danger");
    auto *use = new QPushButton(tr("设为当前方案"), this);
    use->setToolTip(tr("立即按此代号显示通道名(与设备发送该代号效果相同)；设备发送其他代号时将被替换"));
    auto *listButtons = new QHBoxLayout;
    listButtons->addWidget(add);
    listButtons->addWidget(rename);
    listButtons->addWidget(remove);
    auto *left = new QVBoxLayout;
    left->addWidget(new QLabel(tr("代号"), this));
    left->addWidget(m_list, 1);
    left->addLayout(listButtons);
    left->addWidget(use);

    m_table->setHorizontalHeaderLabels({tr("通道序号"), tr("设备默认名称"), tr("自定义名称"), tr("单位")});
    m_table->verticalHeader()->hide();
    m_table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    auto *more = new QPushButton(tr("＋ 添加通道"), this);
    auto *fromCurrent = new QPushButton(tr("从当前通道导入"), this);
    fromCurrent->setToolTip(tr("把通道列表里现在显示的名字、单位整个抄进这个代号"));
    auto *clear = new QPushButton(tr("清空"), this);
    m_hint->setProperty("role", "hint");
    m_hint->setWordWrap(true);
    auto *tableButtons = new QHBoxLayout;
    tableButtons->addWidget(more);
    tableButtons->addWidget(fromCurrent);
    tableButtons->addWidget(clear);
    tableButtons->addStretch(1);
    auto *right = new QVBoxLayout;
    right->addWidget(m_hint);
    right->addWidget(m_table, 1);
    right->addLayout(tableButtons);

    auto *body = new QHBoxLayout;
    body->addLayout(left);
    body->addLayout(right, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Ok)->setProperty("role", "primary");
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    auto *layout = new QVBoxLayout(this);
    layout->addWidget(note);
    layout->addLayout(body, 1);
    layout->addWidget(buttons);
    resize(760, 480);

    connect(m_list, &QListWidget::currentRowChanged, this, [this] {
        storeTable();
        m_extraRows = 0;
        loadTable();
    });
    connect(add, &QPushButton::clicked, this, [this] {
        const QString id = QInputDialog::getText(this, tr("新建代号"), tr("代号(跟下位机 #ID 后面写的一样)：")).trimmed();
        if (id.isEmpty())
            return;
        if (m_edited.contains(id)) {
            QMessageBox::information(this, tr("新建代号"), tr("代号「%1」已存在").arg(id));
            return;
        }
        storeTable();
        m_edited.insert(id, {});
        refreshList(id);
    });
    connect(rename, &QPushButton::clicked, this, [this] {
        const QString old = selectedId();
        if (old.isEmpty())
            return;
        const QString id = QInputDialog::getText(this, tr("重命名"), tr("新代号："), QLineEdit::Normal, old).trimmed();
        if (id.isEmpty() || id == old)
            return;
        if (m_edited.contains(id)) {
            QMessageBox::information(this, tr("重命名"), tr("代号「%1」已存在").arg(id));
            return;
        }
        storeTable();
        m_edited.insert(id, m_edited.take(old));
        if (m_current == old)
            m_current = id;
        m_shownId.clear();
        refreshList(id);
    });
    connect(remove, &QPushButton::clicked, this, [this] {
        const QString id = selectedId();
        if (id.isEmpty()
            || QMessageBox::question(this, tr("删除代号"), tr("删除代号「%1」和它下面存的通道名吗？").arg(id)) != QMessageBox::Yes)
            return;
        m_edited.remove(id);
        if (m_current == id)
            m_current.clear();
        m_shownId.clear();
        refreshList(QString());
    });
    connect(use, &QPushButton::clicked, this, [this] {
        const QString id = selectedId();
        if (id.isEmpty())
            return;
        m_current = id;
        refreshList(id);
    });
    connect(more, &QPushButton::clicked, this, [this] {
        storeTable();
        ++m_extraRows;
        loadTable();
    });
    connect(fromCurrent, &QPushButton::clicked, this, [this] {
        if (selectedId().isEmpty())
            return;
        for (int row = 0; row < m_table->rowCount() && row < m_store->count(); ++row) {
            m_table->item(row, 2)->setText(m_store->channel(row).name == m_store->channel(row).deviceName ? QString()
                                                                                                    : m_store->channel(row).name);
            m_table->item(row, 3)->setText(m_store->channel(row).unit == m_store->channel(row).deviceUnit ? QString()
                                                                                                    : m_store->channel(row).unit);
        }
    });
    connect(clear, &QPushButton::clicked, this, [this] {
        for (int row = 0; row < m_table->rowCount(); ++row) {
            m_table->item(row, 2)->setText(QString());
            m_table->item(row, 3)->setText(QString());
        }
    });

    refreshList(m_current);
}

QString ChannelProfilesDialog::selectedId() const
{
    const QListWidgetItem *item = m_list->currentItem();
    return item ? item->data(Qt::UserRole).toString() : QString();
}

void ChannelProfilesDialog::refreshList(const QString &select)
{
    const QSignalBlocker blocker(m_list);
    m_list->clear();
    for (auto it = m_edited.cbegin(); it != m_edited.cend(); ++it) {
        auto *item = new QListWidgetItem(it.key() == m_current ? tr("%1(现在用的)").arg(it.key()) : it.key(), m_list);
        item->setData(Qt::UserRole, it.key());
        if (it.key() == select)
            m_list->setCurrentItem(item);
    }
    if (!m_list->currentItem() && m_list->count() > 0)
        m_list->setCurrentRow(0);
    loadTable();
}

int ChannelProfilesDialog::rowCount() const
{
    int rows = qMax(8, m_store->count());
    const auto it = m_edited.constFind(selectedId());
    if (it != m_edited.constEnd()) {
        for (auto n = it->names.cbegin(); n != it->names.cend(); ++n)
            rows = qMax(rows, n.key() + 1);
        for (auto u = it->units.cbegin(); u != it->units.cend(); ++u)
            rows = qMax(rows, u.key() + 1);
    }
    return rows + m_extraRows;
}

void ChannelProfilesDialog::loadTable()
{
    const QString id = selectedId();
    m_shownId = id;
    m_table->setRowCount(0);
    m_table->setEnabled(!id.isEmpty());
    if (id.isEmpty()) {
        m_hint->setText(m_edited.isEmpty() ? tr("尚无代号：单击「＋ 新建」，或由下位机发送一行「#ID 代号」") : QString());
        return;
    }
    m_hint->setText(id == m_current ? tr("「%1」是现在用的代号：保存后通道上的名字马上换成这里填的").arg(id)
                                    : tr("设备发「#ID %1」时换成这里填的名字").arg(id));
    const ChannelProfiles::Profile profile = m_edited.value(id);
    const int rows = rowCount();
    m_table->setRowCount(rows);
    for (int row = 0; row < rows; ++row) {
        const bool exists = row < m_store->count();
        const ChannelStore::Channel *channel = exists ? &m_store->channel(row) : nullptr;
        // 静态通道跟通道列表一样写 S0、S1……
        auto *number = new QTableWidgetItem(channel && channel->staticChannel
                                                ? QStringLiteral("S%1").arg(ChannelListModel::staticNumber(m_store, row))
                                                : QStringLiteral("CH%1").arg(row));
        number->setFlags(Qt::ItemIsEnabled);
        auto *device = new QTableWidgetItem(channel ? channel->deviceName : QString());
        device->setFlags(Qt::ItemIsEnabled);
        m_table->setItem(row, 0, number);
        m_table->setItem(row, 1, device);
        m_table->setItem(row, 2, new QTableWidgetItem(profile.names.value(row)));
        m_table->setItem(row, 3, new QTableWidgetItem(profile.units.value(row)));
    }
}

void ChannelProfilesDialog::storeTable()
{
    if (m_shownId.isEmpty() || !m_edited.contains(m_shownId))
        return;
    ChannelProfiles::Profile profile;
    for (int row = 0; row < m_table->rowCount(); ++row) {
        const QString name = m_table->item(row, 2) ? m_table->item(row, 2)->text().trimmed() : QString();
        const QString unit = m_table->item(row, 3) ? m_table->item(row, 3)->text().trimmed() : QString();
        if (!name.isEmpty())
            profile.names.insert(row, name);
        if (!unit.isEmpty())
            profile.units.insert(row, unit);
    }
    m_edited[m_shownId] = profile;
}

void ChannelProfilesDialog::accept()
{
    storeTable();
    m_profiles->setAll(m_edited, m_current, m_store);
    QDialog::accept();
}
