#include "ui/channelprofilesdialog.h"
#include <QSpinBox>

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
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include "data/channelstore.h"
#include "ui/helptext.h"

namespace {

enum Column { Number, Name, Unit, ColumnCount };

void setupTable(QTableWidget *table)
{
    table->setObjectName("channelTemplateTable");
    table->setHorizontalHeaderLabels({QObject::tr("通道序号"), QObject::tr("通道名称"), QObject::tr("单位")});
    table->verticalHeader()->hide();
    table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    table->horizontalHeader()->setSectionResizeMode(Name, QHeaderView::Stretch);
    table->setColumnWidth(Number, 100);
    table->setColumnWidth(Unit, 115);
}

void clearTable(QTableWidget *table)
{
    for (int row = 0; row < table->rowCount(); ++row) {
        table->item(row, Name)->setText({});
        table->item(row, Unit)->setText({});
    }
}

QSpinBox *addCountField(QHBoxLayout *layout, QWidget *parent)
{
    auto *count = new QSpinBox(parent);
    count->setObjectName("templateChannelCount");
    count->setRange(1, ChannelStore::kMaxChannels);
    count->setKeyboardTracking(false);
    count->setToolTip(QObject::tr("尚未采集时按此数量预览，断开后保留最后收到的通道数"));
    layout->addWidget(new QLabel(QObject::tr("通道数量"), parent));
    layout->addWidget(count);
    return count;
}

// 调小后再调大，保存前仍能恢复刚才输入的名称和单位。
void resizeRows(QTableWidget *table, int count, const ChannelStore *store, const ChannelProfiles::Profile &profile)
{
    while (table->rowCount() < count) {
        const int row = table->rowCount();
        table->insertRow(row);
        auto *number = new QTableWidgetItem(ChannelStore::defaultAddress(row));
        number->setFlags(Qt::ItemIsEnabled);
        const int key = profile.channelCount ? row : ChannelProfiles::slotForRow(*store, row);
        table->setItem(row, Number, number);
        table->setItem(row, Name, new QTableWidgetItem(profile.names.value(key)));
        table->setItem(row, Unit, new QTableWidgetItem(profile.units.value(key)));
    }
    for (int row = 0; row < table->rowCount(); ++row)
        table->setRowHidden(row, row >= count);
}

void readTable(QTableWidget *table, ChannelProfiles::Profile &profile)
{
    for (int row = 0; row < profile.channelCount; ++row) {
        const QString name = table->item(row, Name)->text().trimmed();
        const QString unit = table->item(row, Unit)->text().trimmed();
        if (!name.isEmpty())
            profile.names.insert(row, name);
        if (!unit.isEmpty())
            profile.units.insert(row, unit);
    }
}

bool editNewTemplate(QWidget *parent, ChannelStore *store, const QMap<QString, ChannelProfiles::Profile> &profiles,
                     const ChannelProfiles &source, QString &name, ChannelProfiles::Profile &profile)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(QObject::tr("新建通道模板"));
    dialog.resize(660, 460);
    auto *layout = new QVBoxLayout(&dialog);
    auto *title = new QHBoxLayout;
    auto *edit = new QLineEdit(&dialog);
    edit->setObjectName("templateName");
    title->addWidget(new QLabel(QObject::tr("模板名称"), &dialog));
    title->addWidget(edit, 1);
    auto *count = addCountField(title, &dialog);
    layout->addLayout(title);
    // 新模板不抢占已有绑定。设备代号仅在未绑定时自动带入。
    const auto deviceId = source.deviceId();
    bool available = !deviceId.isEmpty() && !profiles.contains(deviceId);
    for (const auto &existing : profiles)
        if (existing.deviceId == deviceId)
            available = false;
    if (available) {
        profile.deviceId = deviceId;
        auto *label = new QLabel(&dialog);
        label->setTextFormat(Qt::PlainText);
        label->setText(QObject::tr("匹配设备 #ID  %1").arg(deviceId));
        layout->addWidget(label);
    }
    auto *hint = new QLabel(QObject::tr("双击修改名称和单位。保存后，设备更新名称不会改动模板。"), &dialog);
    hint->setProperty("role", "hint");
    layout->addWidget(hint);
    auto *table = new QTableWidget(0, ColumnCount, &dialog);
    setupTable(table);
    layout->addWidget(table, 1);
    const auto current = source.displayedChannels(*store);
    count->setValue(current.channelCount ? current.channelCount : 8);
    resizeRows(table, count->value(), store, current);
    QObject::connect(count, &QSpinBox::valueChanged, &dialog, [&](int rows) {
        resizeRows(table, rows, store, current);
    });

    auto *actions = new QHBoxLayout;
    auto *clear = new QPushButton(QObject::tr("清空"), &dialog);
    clear->setAutoDefault(false);
    clear->setObjectName("clearTemplateFields");
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    auto *save = buttons->button(QDialogButtonBox::Save);
    save->setText(QObject::tr("保存"));
    save->setProperty("role", "primary");
    save->setDefault(true);
    save->setEnabled(false);
    buttons->button(QDialogButtonBox::Cancel)->setText(QObject::tr("取消"));
    actions->addWidget(clear);
    actions->addStretch();
    actions->addWidget(buttons);
    layout->addLayout(actions);
    QObject::connect(clear, &QPushButton::clicked, &dialog, [table] { clearTable(table); });
    const auto normalHint = hint->text();
    QObject::connect(edit, &QLineEdit::textChanged, &dialog, [&](const QString &value) {
        const bool duplicate = profiles.contains(value.trimmed());
        save->setEnabled(!value.trimmed().isEmpty() && !duplicate);
        hint->setText(duplicate ? QObject::tr("模板名称已存在，请换一个名称。") : normalHint);
    });
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    edit->setFocus();
    if (dialog.exec() != QDialog::Accepted || !save->isEnabled())
        return false;
    name = edit->text().trimmed();
    profile.channelCount = count->value();
    readTable(table, profile);
    return true;
}

} // namespace

void ChannelProfilesDialog::createTemplate(ChannelProfiles *profiles, ChannelStore *store, QWidget *parent)
{
    QString name;
    ChannelProfiles::Profile profile;
    if (!editNewTemplate(parent, store, profiles->all(), *profiles, name, profile))
        return;
    profiles->capture(*store);
    auto all = profiles->all();
    all.insert(name, profile);
    profiles->setAll(all, name, store);
    profiles->selectTemplate(name, store);
}

ChannelProfilesDialog::ChannelProfilesDialog(ChannelProfiles *profiles, ChannelStore *store, QWidget *parent)
    : QDialog(parent)
    , m_profiles(profiles)
    , m_store(store)
    , m_list(new QListWidget(this))
    , m_table(new QTableWidget(0, ColumnCount, this))
    , m_hint(new QLabel(this))
{
    setWindowTitle(tr("通道模板"));
    m_profiles->capture(*m_store);  // 通道列表里刚改的名字先记进现在的代号
    m_edited = m_profiles->all();
    m_current = m_profiles->current();

    // 只为正在使用的旧模板补齐当前可见值，其他模板不能混入这台设备的数据。
    auto active = m_edited.find(m_current);
    if (active != m_edited.end() && !active->independent && !m_profiles->csvPreview()
        && m_store->actualChannelCount() > 0) {
        const auto id = active->deviceId;
        *active = ChannelProfiles::snapshot(*m_store, active->displayCount(*m_store));
        active->deviceId = id;
    }

    auto *note = new QLabel(tr("模板按通道序号保存名称和单位。自动模式按设备 #ID 匹配模板。"), this);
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
    use->setToolTip(tr("保存后应用所选模板，保持选中直到切回自动"));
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

    setupTable(m_table);
    auto *fromCurrent = new QPushButton(tr("从当前通道导入"), this);
    fromCurrent->setObjectName("importCurrentChannels");
    fromCurrent->setToolTip(tr("将当前通道的名称和单位填入所选模板"));
    auto *clear = new QPushButton(tr("清空"), this);
    clear->setObjectName("clearTemplateFields");
    m_hint->setProperty("role", "hint");
    m_hint->setWordWrap(true);
    m_deviceIdEdit = new QLineEdit(this);
    m_deviceIdEdit->setObjectName(QStringLiteral("templateDeviceId"));
    m_deviceIdEdit->setPlaceholderText(tr("留空时默认按模板名称匹配，建议填写简短英文代号"));
    auto *idRow = new QHBoxLayout;
    idRow->addWidget(new QLabel(tr("匹配 #ID"), this));
    idRow->addWidget(m_deviceIdEdit, 1);
    auto *tableButtons = new QHBoxLayout;
    m_count = addCountField(idRow, this);
    tableButtons->addWidget(fromCurrent);
    tableButtons->addWidget(clear);
    tableButtons->addStretch(1);
    auto *right = new QVBoxLayout;
    right->addWidget(m_hint);
    right->addLayout(idRow);
    right->addWidget(m_table, 1);
    right->addLayout(tableButtons);

    connect(this, &ChannelProfilesDialog::selectionUpdated, this, [this, fromCurrent, clear] {
        m_count->setEnabled(!selectedId().isEmpty());
        clear->setEnabled(m_count->isEnabled());
        fromCurrent->setEnabled(m_count->isEnabled() && (m_store->actualChannelCount() > 0 || m_profiles->previewCount(*m_store) > 0));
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
        loadTable();
    });
    connect(add, &QPushButton::clicked, this, [this] {
        storeTable();
        QString name;
        ChannelProfiles::Profile profile;
        if (editNewTemplate(this, m_store, m_edited, *m_profiles, name, profile)) {
            m_edited.insert(name, profile);
            refreshList(name);
        }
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
        if (!name.isEmpty()) {
            ChannelProfiles::Profile copyProfile = m_edited.value(id);
            copyProfile.deviceId.clear();
            insertTemplate(name, copyProfile);
        }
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
        m_manualSelection = true;
        refreshList(id);
    });
    connect(m_count, &QSpinBox::valueChanged, this, [this](int rows) {
        resizeRows(m_table, rows, m_store, m_edited.value(selectedId()));
    });
    connect(fromCurrent, &QPushButton::clicked, this, [this] {
        if (selectedId().isEmpty())
            return;
        storeTable();
        auto &profile = m_edited[selectedId()];
        const auto deviceId = profile.deviceId;
        profile = m_profiles->displayedChannels(*m_store);
        profile.deviceId = deviceId;
        loadTable();
    });
    connect(clear, &QPushButton::clicked, this, [this] { clearTable(m_table); });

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

void ChannelProfilesDialog::loadTable()
{
    const QString id = selectedId();
    m_shownId = id;
    emit selectionUpdated();
    m_table->setRowCount(0);
    m_table->setEnabled(!id.isEmpty());
    m_deviceIdEdit->setEnabled(!id.isEmpty());
    if (id.isEmpty()) {
        m_deviceIdEdit->clear();
        m_hint->setText(m_edited.isEmpty() ? tr("暂无模板，可新建或导入通道模板。") : QString());
        return;
    }
    m_hint->setText(id == m_current ? tr("当前模板「%1」，保存后生效。").arg(id)
                                    : tr("正在编辑「%1」。设为当前模板后保存即可应用。").arg(id));
    const ChannelProfiles::Profile profile = m_edited.value(id);
    m_deviceIdEdit->setText(profile.deviceId);
    const QSignalBlocker blocker(m_count);
    m_count->setValue(profile.displayCount(*m_store));
    resizeRows(m_table, m_count->value(), m_store, profile);
}

void ChannelProfilesDialog::storeTable()
{
    if (m_shownId.isEmpty() || !m_edited.contains(m_shownId))
        return;
    ChannelProfiles::Profile profile;
    profile.deviceId = m_deviceIdEdit ? m_deviceIdEdit->text().trimmed() : QString();
    profile.channelCount = m_count->value();
    readTable(m_table, profile);
    // 仅浏览旧模板不修改其留空时沿用设备值的行为。
    const auto &previous = m_edited.constFind(m_shownId).value();
    if (!previous.independent && profile.channelCount == previous.displayCount(*m_store)
        && profile.names == previous.names && profile.units == previous.units) {
        m_edited[m_shownId].deviceId = profile.deviceId;
        return;
    }
    m_edited[m_shownId] = profile;
}

void ChannelProfilesDialog::accept()
{
    storeTable();
    const bool removedCurrent = m_current.isEmpty() && !m_profiles->current().isEmpty();
    QMap<QString, QString> bindings;
    for (auto it = m_edited.cbegin(); it != m_edited.cend(); ++it) {
        const QString id = it->deviceId;
        if (id.isEmpty())
            continue;
        if (bindings.contains(id)) {
            QMessageBox::warning(this, tr("设备代号重复"),
                tr("模板「%1」和「%2」都绑定了设备「%3」。请修改其中一个模板的匹配 #ID。")
                    .arg(bindings.value(id), it.key(), id));
            return;
        }
        bindings.insert(id, it.key());
    }
    m_profiles->setAll(m_edited, m_current, m_store);
    if (m_manualSelection && !m_current.isEmpty())
        m_profiles->selectTemplate(m_current, m_store);
    else if (removedCurrent || (m_profiles->autoFollow() && !m_profiles->deviceId().isEmpty()
                                && m_profiles->resolveTemplateName(m_profiles->deviceId()) != m_current))
        m_profiles->selectAutomatic(m_store);
    QDialog::accept();
}
