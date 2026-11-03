#include "ui/shortcutdialog.h"

#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonObject>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QTableWidget>
#include <QVBoxLayout>

namespace {
constexpr char kSettingsKey[] = "shortcuts";
}

ShortcutDialog::ShortcutDialog(QWidget *parent, bool embedded)
    : QDialog(parent)
{
    if (embedded)
        setWindowFlags(Qt::Widget);
    else
        setWindowTitle(tr("快捷键"));
    resize(680, 520);

    m_table = new QTableWidget(0, 2, this);
    m_table->setHorizontalHeaderLabels({tr("动作"), tr("快捷键")});
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_table->verticalHeader()->hide();
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);

    auto *add = new QPushButton(tr("＋ 添加快捷键"), this);
    auto *remove = new QPushButton(tr("－ 删除选中"), this);
    connect(add, &QPushButton::clicked, this, [this] { addRow(QStringLiteral("新快捷方式")); });
    connect(remove, &QPushButton::clicked, this, &ShortcutDialog::removeSelected);

    QDialogButtonBox *buttons = nullptr;
    if (!embedded) {
        buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
        connect(buttons, &QDialogButtonBox::accepted, this, [this] {
            save();
            accept();
        });
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    }

    auto *note = new QLabel(tr("快捷键暂时只保存，不会触发操作；绑定功能下一步接入。"), this);
    note->setProperty("role", "hint");
    note->setWordWrap(true);

    auto *row = new QHBoxLayout;
    row->addWidget(add);
    row->addWidget(remove);
    row->addStretch();

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(m_table, 1);
    layout->addLayout(row);
    layout->addWidget(note);
    if (buttons)
        layout->addWidget(buttons);

    load();
}

void ShortcutDialog::load()
{
    const QJsonArray saved = QSettings().value(QString::fromLatin1(kSettingsKey)).toJsonArray();
    if (saved.isEmpty()) {
        for (const QString &name : {tr("连接 / 断开"), tr("暂停 / 继续"), tr("清空数据"),
                                    tr("开始 / 停止录制"), tr("导出 CSV"), tr("检查更新")})
            addRow(name);
        return;
    }
    for (const QJsonValue &value : saved) {
        const QJsonObject object = value.toObject();
        addRow(object.value(QStringLiteral("name")).toString(),
               QKeySequence(object.value(QStringLiteral("key")).toString(),
                            QKeySequence::PortableText));
    }
}

void ShortcutDialog::save()
{
    QJsonArray array;
    for (int row = 0; row < m_table->rowCount(); ++row) {
        auto *name = m_table->item(row, 0);
        auto *key = qobject_cast<QKeySequenceEdit *>(m_table->cellWidget(row, 1));
        if (!name || name->text().trimmed().isEmpty() || !key)
            continue;
        array.append(QJsonObject{{QStringLiteral("name"), name->text().trimmed()},
                                 {QStringLiteral("key"), key->keySequence().toString(QKeySequence::PortableText)}});
    }
    QSettings().setValue(QString::fromLatin1(kSettingsKey), array);
}

void ShortcutDialog::addRow(const QString &name, const QKeySequence &key)
{
    const int row = m_table->rowCount();
    m_table->insertRow(row);
    m_table->setItem(row, 0, new QTableWidgetItem(name));
    auto *edit = new QKeySequenceEdit(key, m_table);
    m_table->setCellWidget(row, 1, edit);
}

void ShortcutDialog::removeSelected()
{
    const int row = m_table->currentRow();
    if (row >= 0)
        m_table->removeRow(row);
}
