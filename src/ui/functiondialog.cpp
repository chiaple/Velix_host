#include "ui/functiondialog.h"

#include <QDateTime>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QRegularExpression>
#include <QTextBlock>

#include "data/functionmanager.h"

FunctionDialog::FunctionDialog(FunctionManager *manager, int editIndex, QWidget *parent)
    : QDialog(parent)
    , m_manager(manager)
    , m_editIndex(editIndex)
{
    setWindowTitle(editIndex >= 0 ? tr("编辑 function") : tr("新增 function"));
    resize(760, 620);

    m_name = new QLineEdit(QStringLiteral("function"), this);
    m_code = new QPlainTextEdit(this);
    m_code->setPlainText(QStringLiteral(
        "function tick(ctx) {\n"
        "    const x = ctx.value(\"A相\");\n"
        "    return {\n"
        "        value: x,\n"
        "        doubled: x * 2\n"
        "    };\n"
        "}"));
    m_outputs = new QTableWidget(0, 3, this);
    m_outputs->setHorizontalHeaderLabels({tr("返回 key"), tr("通道名"), tr("单位")});
    m_outputs->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_outputs->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_outputs->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_outputs->verticalHeader()->hide();
    if (editIndex >= 0) {
        const FunctionDefinition existing = manager->definition(editIndex);
        m_name->setText(existing.name);
        m_code->setPlainText(existing.code);
        for (const FunctionOutput &output : existing.outputs)
            addOutputRow(output.key, output.name, output.unit);
    } else {
        addOutputRow(QStringLiteral("value"), QStringLiteral("值"), QString());
        addOutputRow(QStringLiteral("doubled"), QStringLiteral("两倍"), QString());
    }

    auto *add = new QPushButton(tr("＋ 输出"), this);
    auto *remove = new QPushButton(tr("－ 删除选中"), this);
    connect(add, &QPushButton::clicked, this, [this] { addOutputRow(); });
    connect(remove, &QPushButton::clicked, this, [this] {
        if (m_outputs->currentRow() >= 0)
            m_outputs->removeRow(m_outputs->currentRow());
    });
    auto *outputButtons = new QHBoxLayout;
    outputButtons->addWidget(add);
    outputButtons->addWidget(remove);
    outputButtons->addStretch();

    m_error = new QLabel(this);
    m_error->setProperty("role", "hint");
    m_error->setWordWrap(true);
    m_error->hide();
    m_error->setTextFormat(Qt::PlainText);
    if (editIndex >= 0 && !manager->functionError(editIndex).isEmpty()) {
        const QString error = manager->functionError(editIndex);
        m_error->setText(error);
        m_error->show();
        const auto match = QRegularExpression(QStringLiteral("第 (\\d+) 行")).match(error);
        if (match.hasMatch()) {
            const auto block = m_code->document()->findBlockByNumber(match.captured(1).toInt() - 1);
            if (block.isValid()) m_code->setTextCursor(QTextCursor(block));
        }
    }

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    if (m_editIndex >= 0) {
        QPushButton *removeFunction = buttons->addButton(tr("删除 function"), QDialogButtonBox::DestructiveRole);
        connect(removeFunction, &QPushButton::clicked, this, [this] {
            if (QMessageBox::question(this, tr("删除 function"), tr("确定删除这个 function 吗？"))
                == QMessageBox::Yes) {
                QString error;
                if (!m_manager->removeFunction(m_editIndex, &error))
                    QMessageBox::warning(this, tr("删除 function"), error);
                else
                    accept();
            }
        });
    }
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        FunctionDefinition def;
        def.id = QStringLiteral("function-%1").arg(QDateTime::currentMSecsSinceEpoch());
        def.name = m_name->text().trimmed();
        def.code = m_code->toPlainText();
        for (int row = 0; row < m_outputs->rowCount(); ++row) {
            auto *key = m_outputs->item(row, 0);
            auto *name = m_outputs->item(row, 1);
            auto *unit = m_outputs->item(row, 2);
            if (!key || key->text().trimmed().isEmpty())
                continue;
            FunctionOutput output;
            output.key = key->text().trimmed();
            output.name = name ? name->text().trimmed() : output.key;
            output.unit = unit ? unit->text().trimmed() : QString();
            output.color = QColor(QStringLiteral("#3b82f6"));
            def.outputs.append(output);
        }
        QString error;
        const bool ok = m_editIndex >= 0 ? m_manager->updateFunction(m_editIndex, def, &error)
                                         : m_manager->addFunction(def, &error);
        if (!ok) {
            m_error->setText(error);
            m_error->show();
            return;
        }
        accept();
    });

    auto *form = new QFormLayout;
    form->addRow(tr("名称"), m_name);
    auto *layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(new QLabel(tr("输出通道"), this));
    layout->addWidget(m_outputs, 1);
    layout->addLayout(outputButtons);
    layout->addWidget(new QLabel(tr("代码"), this));
    layout->addWidget(m_code, 2);
    layout->addWidget(m_error);
    layout->addWidget(buttons);
}

void FunctionDialog::addOutputRow(const QString &key, const QString &name, const QString &unit)
{
    const int row = m_outputs->rowCount();
    m_outputs->insertRow(row);
    m_outputs->setItem(row, 0, new QTableWidgetItem(key));
    m_outputs->setItem(row, 1, new QTableWidgetItem(name));
    m_outputs->setItem(row, 2, new QTableWidgetItem(unit));
}
