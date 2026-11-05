#include "ui/shortcutdialog.h"

#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include "ui/shortcuts.h"
#include "ui/theme.h"
#include "ui/helptext.h"

ShortcutDialog::ShortcutDialog(QWidget *parent, bool embedded)
    : QDialog(parent)
{
    if (embedded)
        setWindowFlags(Qt::Widget);
    else
        setWindowTitle(tr("快捷键"));
    resize(680, 520);

    m_table = new QTableWidget(0, 2, this);
    m_table->setObjectName(QStringLiteral("shortcutTable"));
    m_table->setHorizontalHeaderLabels({tr("功能"), tr("快捷键")});
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_table->verticalHeader()->hide();
    m_table->setSelectionMode(QAbstractItemView::NoSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);  // 功能名不能改

    auto *defaults = new QPushButton(tr("全部恢复默认"), this);
    connect(defaults, &QPushButton::clicked, this, &ShortcutDialog::restoreDefaults);

    QDialogButtonBox *buttons = nullptr;
    if (!embedded) {
        buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
        connect(buttons, &QDialogButtonBox::accepted, this, [this] {
            QString error;
            if (save(&error))
                accept();
            else
                QMessageBox::warning(this, tr("快捷键"), error);
        });
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    }

    auto *note = new QLabel(tr("点一下快捷键格子，再按想要的组合键；格子右边的 ✕ 清掉不要。确定或应用后马上生效。\n"
                               "macOS 上 Ctrl 就是 ⌘。默认都带 Shift：终端模式下 Ctrl + 字母要发给设备，不跟它抢。"), this);
    note->setProperty("role", "hint");
    note->setWordWrap(true);
    HelpText::attach(note);
    m_conflict = new QLabel(this);
    m_conflict->setProperty("role", "hint");
    m_conflict->setProperty("error", true);  // theme.qss 里 hint + error 是红字
    m_conflict->setWordWrap(true);
    m_conflict->hide();

    auto *row = new QHBoxLayout;
    row->addWidget(defaults);
    row->addStretch();

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(m_table, 1);
    layout->addLayout(row);
    layout->addWidget(m_conflict);
    layout->addWidget(note);
    if (buttons)
        layout->addWidget(buttons);

    load();
}

void ShortcutDialog::load()
{
    const QHash<QString, QKeySequence> keys = Shortcuts::load();
    const QList<Shortcuts::Action> actions = Shortcuts::actions();
    m_table->setRowCount(0);
    for (const Shortcuts::Action &action : actions) {
        const int row = m_table->rowCount();
        m_table->insertRow(row);
        auto *name = new QTableWidgetItem(action.title);
        name->setData(Qt::UserRole, action.id);
        name->setToolTip(action.defaultKey.isEmpty()
                             ? tr("默认没有快捷键")
                             : tr("默认：%1").arg(action.defaultKey.toString(QKeySequence::NativeText)));
        m_table->setItem(row, 0, name);
        auto *edit = new QKeySequenceEdit(keys.value(action.id), m_table);
        edit->setClearButtonEnabled(true);
        edit->setMaximumSequenceLength(1);  // 只要一个组合键，不要「先按 A 再按 B」那种
        connect(edit, &QKeySequenceEdit::keySequenceChanged, this, &ShortcutDialog::refreshConflict);
        m_table->setCellWidget(row, 1, edit);
    }
    refreshConflict();
}

void ShortcutDialog::restoreDefaults()
{
    const QList<Shortcuts::Action> actions = Shortcuts::actions();
    for (int row = 0; row < m_table->rowCount() && row < actions.size(); ++row) {
        if (auto *edit = qobject_cast<QKeySequenceEdit *>(m_table->cellWidget(row, 1)))
            edit->setKeySequence(actions.at(row).defaultKey);
    }
    refreshConflict();
}

QString ShortcutDialog::conflict() const
{
    QHash<QString, QString> used;  // 按键 → 功能名
    for (int row = 0; row < m_table->rowCount(); ++row) {
        auto *edit = qobject_cast<QKeySequenceEdit *>(m_table->cellWidget(row, 1));
        if (!edit || edit->keySequence().isEmpty())
            continue;
        const QString key = edit->keySequence().toString(QKeySequence::NativeText);
        const QString name = m_table->item(row, 0)->text();
        if (used.contains(key))
            return tr("「%1」和「%2」用了同一个快捷键 %3，改掉一个").arg(used.value(key), name, key);
        used.insert(key, name);
    }
    return {};
}

void ShortcutDialog::refreshConflict()
{
    const QString text = conflict();
    m_conflict->setText(text);
    m_conflict->setVisible(!text.isEmpty());
}

bool ShortcutDialog::save(QString *error)
{
    const QString text = conflict();
    if (!text.isEmpty()) {
        if (error)
            *error = text;
        return false;
    }
    QHash<QString, QKeySequence> keys;
    for (int row = 0; row < m_table->rowCount(); ++row) {
        auto *edit = qobject_cast<QKeySequenceEdit *>(m_table->cellWidget(row, 1));
        if (edit)
            keys.insert(m_table->item(row, 0)->data(Qt::UserRole).toString(), edit->keySequence());
    }
    Shortcuts::save(keys);
    return true;
}
