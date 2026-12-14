#include "ui/channelprofilesdialog.h"
#include "ui/channellistmodel.h"

#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QSaveFile>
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
    setWindowTitle(tr("通道模板"));
    m_profiles->capture(*m_store);  // 通道列表里刚改的名字先记进现在的代号
    m_edited = m_profiles->all();
    m_current = m_profiles->current();

    auto *note = new QLabel(tr("按通道序号保存名称和单位，留空沿用设备默认值。可在侧栏手动切换，也可用设备发送的 #ID 匹配同名模板。"), this);
    note->setProperty("role", "note");
    note->setWordWrap(true);
    HelpText::attach(note);

    m_list->setMinimumWidth(170);
    m_list->setMaximumWidth(240);
    auto *add = new QPushButton(tr("＋ 新建"), this);
    auto *rename = new QPushButton(tr("重命名"), this);
    auto *remove = new QPushButton(tr("删除"), this);
    remove->setProperty("role", "danger");
    auto *use = new QPushButton(tr("设为当前模板"), this);
    use->setToolTip(tr("保存后应用所选模板，设备发送其他 #ID 时将自动切换"));
    auto *copy = new QPushButton(tr("复制"), this);
    auto *importButton = new QPushButton(tr("导入…"), this);
    auto *exportButton = new QPushButton(tr("导出…"), this);
    use->setObjectName("applyChannelTemplate");
    copy->setObjectName("copyChannelTemplate");
    auto *listButtons = new QGridLayout;
    listButtons->addWidget(add, 0, 0);
    listButtons->addWidget(copy, 0, 1);
    listButtons->addWidget(rename, 1, 0);
    listButtons->addWidget(remove, 1, 1);
    listButtons->addWidget(importButton, 2, 0);
    listButtons->addWidget(exportButton, 2, 1);
    auto updateActions = [this, copy, rename, remove, use, exportButton] {
        const bool selected = !selectedId().isEmpty();
        for (auto *button : {copy, rename, remove, use, exportButton})
            button->setEnabled(selected);
    };
    connect(this, &ChannelProfilesDialog::selectionUpdated, this, updateActions);
    auto *left = new QVBoxLayout;
    left->addWidget(new QLabel(tr("模板名称"), this));
    left->addWidget(m_list, 1);
    left->addLayout(listButtons);
    left->addWidget(use);

    m_table->setHorizontalHeaderLabels({tr("通道序号"), tr("设备默认名称"), tr("自定义名称"), tr("单位")});
    m_table->verticalHeader()->hide();
    m_table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    auto *more = new QPushButton(tr("＋ 添加通道"), this);
    auto *fromCurrent = new QPushButton(tr("从当前通道导入"), this);
    fromCurrent->setToolTip(tr("将当前通道的名称和单位填入所选模板"));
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

    connect(this, &ChannelProfilesDialog::selectionUpdated, this, [this, more, fromCurrent, clear] {
        more->setEnabled(!selectedId().isEmpty());
        clear->setEnabled(more->isEnabled());
        fromCurrent->setEnabled(more->isEnabled() && m_store->count() > 0);
    });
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
    resize(860, 540);

    connect(m_list, &QListWidget::currentRowChanged, this, [this] {
        storeTable();
        m_extraRows = 0;
        loadTable();
    });
    connect(add, &QPushButton::clicked, this, [this] {
        const QString id = QInputDialog::getText(this, tr("新建通道模板"), tr("模板名称")).trimmed();
        if (id.isEmpty())
            return;
        if (m_edited.contains(id)) {
            QMessageBox::information(this, tr("新建通道模板"), tr("模板「%1」已存在").arg(id));
            return;
        }
        storeTable();
        m_edited.insert(id, {});
        refreshList(id);
    });
    auto insertTemplate = [this](QString name, const ChannelProfiles::Profile &profile) {
        while (m_edited.contains(name)) {
            name = QInputDialog::getText(this, tr("模板「%1」已存在").arg(name), tr("模板名称"),
                                         QLineEdit::Normal, tr("%1 副本").arg(name)).trimmed();
            if (name.isEmpty())
                return;
        }
        storeTable();
        m_edited.insert(name, profile);
        refreshList(name);
    };
    connect(copy, &QPushButton::clicked, this, [this, insertTemplate] {
        const QString id = selectedId();
        storeTable();
        const auto name = QInputDialog::getText(this, tr("复制通道模板"), tr("模板名称"),
                                                QLineEdit::Normal, tr("%1 副本").arg(id)).trimmed();
        if (!name.isEmpty())
            insertTemplate(name, m_edited.value(id));
    });
    connect(importButton, &QPushButton::clicked, this, [this, insertTemplate] {
        const auto path = QFileDialog::getOpenFileName(this, tr("导入通道模板"), {}, tr("通道模板 (*.json)"));
        if (path.isEmpty())
            return;
        QFile file(path);
        QString name;
        ChannelProfiles::Profile profile;
        if (!file.open(QIODevice::ReadOnly) || file.size() > 1024 * 1024
            || !ChannelProfiles::importTemplate(QJsonDocument::fromJson(file.readAll()).object(), &name, &profile)) {
            QMessageBox::warning(this, tr("导入通道模板"), tr("无法读取模板，请选择不超过 1 MB 的 Velix 通道模板 JSON 文件。"));
            return;
        }
        insertTemplate(name, profile);
    });
    connect(exportButton, &QPushButton::clicked, this, [this] {
        storeTable();
        const auto id = selectedId();
        const auto bytes = QJsonDocument(ChannelProfiles::exportTemplate(id, m_edited.value(id))).toJson();
        const auto path = QFileDialog::getSaveFileName(this, tr("导出通道模板"), QStringLiteral("channels.json"),
                                                       tr("通道模板 (*.json)"));
        if (path.isEmpty())
            return;
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
            QMessageBox::warning(this, tr("导出通道模板"), file.errorString());
    });
    connect(rename, &QPushButton::clicked, this, [this] {
        const QString old = selectedId();
        if (old.isEmpty())
            return;
        const QString id = QInputDialog::getText(this, tr("重命名"), tr("新模板名称"), QLineEdit::Normal, old).trimmed();
        if (id.isEmpty() || id == old)
            return;
        if (m_edited.contains(id)) {
            QMessageBox::information(this, tr("重命名"), tr("模板「%1」已存在").arg(id));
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
            || QMessageBox::question(this, tr("删除通道模板"), tr("删除通道模板「%1」？").arg(id)) != QMessageBox::Yes)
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
        storeTable();
        m_current = id;
        refreshList(id);
    });
    connect(more, &QPushButton::clicked, this, [this] {
        storeTable();
        m_extraRows = 0;
        m_extraRows = qMax(1, m_table->rowCount() + 1 - rowCount());
        loadTable();
    });
    connect(fromCurrent, &QPushButton::clicked, this, [this] {
        if (selectedId().isEmpty())
            return;
        storeTable();
        const auto snapshot = ChannelProfiles::snapshot(*m_store);
        auto &profile = m_edited[selectedId()];
        for (int row = 0; row < m_store->count(); ++row) {
            profile.names.remove(row);
            profile.units.remove(row);
        }
        profile.names.insert(snapshot.names);
        profile.units.insert(snapshot.units);
        loadTable();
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
    m_extraRows = 0;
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
    emit selectionUpdated();
    m_table->setRowCount(0);
    m_table->setEnabled(!id.isEmpty());
    if (id.isEmpty()) {
        m_hint->setText(m_edited.isEmpty() ? tr("暂无模板，可新建或导入通道模板。") : QString());
        return;
    }
    m_hint->setText(id == m_current ? tr("当前模板「%1」，保存后生效。").arg(id)
                                    : tr("正在编辑「%1」。设为当前模板后保存即可应用。").arg(id));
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
