#include "ui/checkgroupeditor.h"

#include <QComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QToolButton>
#include <QVBoxLayout>

#include "ui/matcheditor.h"
#include "ui/theme.h"

using Automation::Check;

CheckGroupEditor::CheckGroupEditor(bool allowVariable, const QStringList &variableNames,
                                   const Automation::Variables &variables, QWidget *parent)
    : QWidget(parent)
    , m_allowVariable(allowVariable)
    , m_variableNames(variableNames)
    , m_variables(variables)
{
    m_mode = new QComboBox(this);
    m_mode->setObjectName(QStringLiteral("checkGroupMode"));
    m_mode->addItem(tr("全部满足（并且）"));
    m_mode->addItem(tr("任一满足（或者）"));
    m_modeRow = new QWidget(this);
    auto *modeForm = new QFormLayout(m_modeRow);
    modeForm->setContentsMargins(0, 0, 0, 0);
    modeForm->addRow(tr("组合方式"), m_mode);

    auto *rows = new QWidget(this);
    m_rowsLayout = new QVBoxLayout(rows);
    m_rowsLayout->setContentsMargins(0, 0, 0, 0);
    m_rowsLayout->setSpacing(6);

    m_add = new QToolButton(this);
    m_add->setObjectName(QStringLiteral("addCheck"));
    m_add->setText(tr("＋ 添加条件"));
    m_add->setToolTip(tr("增加一个条件，与上面的条件按「组合方式」一起判断"));
    auto *addRowLayout = new QHBoxLayout;
    addRowLayout->setContentsMargins(0, 0, 0, 0);
    addRowLayout->addWidget(m_add);
    addRowLayout->addStretch();

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_modeRow);
    layout->addWidget(rows);
    layout->addLayout(addRowLayout);

    connect(m_mode, &QComboBox::currentIndexChanged, this, &CheckGroupEditor::changed);
    connect(m_add, &QToolButton::clicked, this, [this] {
        addRow(Check());
        refresh();
        emit changed();
    });
    refresh();
}

void CheckGroupEditor::setChecks(const std::vector<Check> &checks, bool any)
{
    while (!m_rows.empty()) {
        delete m_rows.back().box;
        m_rows.pop_back();
    }
    for (const Check &check : checks)
        addRow(check);
    m_mode->setCurrentIndex(any ? 1 : 0);
    refresh();
}

void CheckGroupEditor::setVariables(const Automation::Variables &variables)
{
    m_variables = variables;
    for (const Row &row : m_rows)
        row.match->setVariables(variables);
}

void CheckGroupEditor::addRow(const Check &check)
{
    Row row;
    auto *box = new QGroupBox(this);
    row.box = box;
    auto *layout = new QVBoxLayout(box);
    auto *head = new QHBoxLayout;
    row.title = new QLabel(box);
    row.title->setProperty("role", "sectionTitle");
    auto *remove = new QToolButton(box);
    remove->setObjectName(QStringLiteral("closeButton"));
    Theme::setButtonIcon(remove, QStringLiteral("close"), QStringLiteral("iconText"), 11);
    remove->setToolTip(tr("删除此条件"));
    head->addWidget(row.title);
    head->addStretch();
    head->addWidget(remove);
    layout->addLayout(head);

    if (m_allowVariable) {
        auto *form = new QFormLayout;
        row.form = form;
        form->setContentsMargins(0, 0, 0, 0);
        row.source = new QComboBox(box);
        row.source->setObjectName(QStringLiteral("checkGroupSource"));
        row.source->addItem(tr("上一「等待」步骤匹配的文本行"));
        row.source->addItem(tr("变量值"));
        row.source->setCurrentIndex(check.variable.isEmpty() ? 0 : 1);
        row.variable = new QComboBox(box);
        row.variable->setObjectName(QStringLiteral("checkGroupVariable"));
        row.variable->setEditable(true);
        row.variable->addItems(m_variableNames);
        row.variable->setCurrentText(check.variable);
        form->addRow(tr("判断对象"), row.source);
        form->addRow(tr("变量"), row.variable);
        layout->addLayout(form);
        connect(row.source, &QComboBox::currentIndexChanged, this, [this] {
            refresh();
            emit changed();
        });
        connect(row.variable, &QComboBox::currentTextChanged, this, &CheckGroupEditor::changed);
    }
    row.match = new MatchEditor(box);
    row.match->setVariables(m_variables);
    row.match->setValue(check.extract, check.condition);
    layout->addWidget(row.match);
    connect(row.match, &MatchEditor::changed, this, &CheckGroupEditor::changed);
    connect(remove, &QToolButton::clicked, this, [this, box] {
        removeRow(box);
        refresh();
        emit changed();
    });
    m_rowsLayout->addWidget(box);
    m_rows.push_back(row);
}

void CheckGroupEditor::removeRow(QWidget *box)
{
    for (auto it = m_rows.begin(); it != m_rows.end(); ++it) {
        if (it->box == box) {
            m_rows.erase(it);
            box->deleteLater();
            return;
        }
    }
}

void CheckGroupEditor::refresh()
{
    for (size_t i = 0; i < m_rows.size(); ++i) {
        const Row &row = m_rows[i];
        row.title->setText(tr("条件 %1").arg(i + 2));  // 第一个条件在上面
        if (row.form)
            row.form->setRowVisible(row.variable, row.source->currentIndex() == 1);
    }
    m_modeRow->setVisible(!m_rows.empty());
    m_add->setEnabled(int(m_rows.size()) + 1 < Automation::Step::kMaxChecks);
}

bool CheckGroupEditor::value(std::vector<Check> *checks, bool *any, QString *error) const
{
    std::vector<Check> out;
    for (size_t i = 0; i < m_rows.size(); ++i) {
        const Row &row = m_rows[i];
        Check check;
        QString why;
        if (!row.match->value(&check.extract, &check.condition, &why)) {
            if (error)
                *error = tr("条件 %1：%2").arg(i + 2).arg(why);
            return false;
        }
        if (row.source && row.source->currentIndex() == 1) {
            check.variable = row.variable->currentText().trimmed();
            if (check.variable.isEmpty()) {
                if (error)
                    *error = tr("条件 %1：请选择要判断的变量").arg(i + 2);
                return false;
            }
        }
        out.push_back(std::move(check));
    }
    if (checks)
        *checks = std::move(out);
    if (any)
        *any = m_mode->currentIndex() == 1;
    return true;
}
