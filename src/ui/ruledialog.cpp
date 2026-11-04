#include "ui/ruledialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>

#include <utility>

#include "ui/matcheditor.h"

using Automation::Flow;
using Automation::Rule;

RuleDialog::RuleDialog(const Rule &rule, const QList<Flow> &flows, Apply apply, QWidget *parent)
    : QDialog(parent)
    , m_rule(rule)
    , m_apply(std::move(apply))
    , m_name(new QLineEdit(rule.name, this))
    , m_match(new MatchEditor(this))
    , m_trigger(new QComboBox(this))
    , m_count(new QSpinBox(this))
    , m_once(new QCheckBox(tr("只触发一次(重新连接设备后才会再触发)"), this))
    , m_delay(new QSpinBox(this))
    , m_flow(new QComboBox(this))
    , m_enabled(new QCheckBox(tr("启用"), this))
    , m_error(new QLabel(this))
{
    setWindowTitle(tr("触发规则"));

    m_name->setPlaceholderText(tr("比如 CRC 不对就升级"));
    m_match->setValue(rule.extract, rule.condition);

    m_trigger->addItem(tr("每次满足都触发"), int(Rule::Trigger::Every));
    m_trigger->addItem(tr("累计满足 N 次触发一次"), int(Rule::Trigger::Count));
    m_trigger->addItem(tr("连续 N 行都满足才触发"), int(Rule::Trigger::Consecutive));
    m_trigger->addItem(tr("变成满足时触发一次"), int(Rule::Trigger::Rising));
    m_trigger->setItemData(m_trigger->count() - 1,
                           tr("从不满足变成满足时触发一次；一直满足不再触发，不满足了以后再满足才又触发。\n"
                              "右边的 N：连续 N 次满足才算满足(防毛刺)。超温报警这类用它"),
                           Qt::ToolTipRole);
    m_trigger->setCurrentIndex(qMax(0, m_trigger->findData(int(rule.trigger))));
    m_count->setRange(1, 9999);
    m_count->setSuffix(tr(" 次"));
    m_count->setValue(rule.n);
    m_once->setChecked(rule.once);
    m_once->setToolTip(tr("设备每次重启都会打印，但流程只想跑一遍时勾上，免得一遍遍启动"));
    m_delay->setRange(0, 600000);
    m_delay->setSingleStep(100);
    m_delay->setSuffix(QStringLiteral(" ms"));
    m_delay->setSpecialValueText(tr("马上启动"));  // 0 显示成这几个字
    m_delay->setValue(rule.delayMs);
    m_delay->setToolTip(tr("条件满足后等多久再启动流程。\n"
                           "设备还在打印(比如菜单才打了一半)时，等它打完再发命令"));

    for (const Flow &flow : flows)
        m_flow->addItem(flow.name, flow.id);
    m_flow->setCurrentIndex(qMax(0, m_flow->findData(rule.startFlow)));
    m_enabled->setChecked(rule.enabled);

    m_error->setProperty("role", "hint");
    m_error->setProperty("error", true);
    m_error->setWordWrap(true);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    m_save = buttons->button(QDialogButtonBox::Save);
    m_save->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, this, &RuleDialog::save);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto *triggerRow = new QHBoxLayout;
    triggerRow->addWidget(m_trigger, 1);
    triggerRow->addWidget(m_count);

    auto *form = new QFormLayout(this);
    form->addRow(tr("名称"), m_name);
    form->addRow(m_match);  // 取值方式、条件、试一下
    form->addRow(tr("触发"), triggerRow);
    form->addRow(QString(), m_once);
    form->addRow(tr("触发后延时"), m_delay);
    form->addRow(tr("启动流程"), m_flow);
    form->addRow(QString(), m_enabled);
    form->addRow(m_error);
    form->addRow(buttons);
    form->setSizeConstraint(QLayout::SetFixedSize);

    connect(m_match, &MatchEditor::changed, this, &RuleDialog::refresh);
    connect(m_trigger, &QComboBox::currentIndexChanged, this, &RuleDialog::refresh);
    connect(m_name, &QLineEdit::textChanged, this, &RuleDialog::refresh);
    refresh();
}

void RuleDialog::setVariables(const Automation::Variables &variables, const QHash<QString, QString> &kinds)
{
    m_match->setVariables(variables, kinds);
}

void RuleDialog::refresh()
{
    m_count->setVisible(Rule::Trigger(m_trigger->currentData().toInt()) != Rule::Trigger::Every);

    QString error;
    if (m_flow->count() == 0)
        error = tr("还没有流程。规则是用来启动流程的，先新建一个流程");
    else
        m_match->value(nullptr, nullptr, &error);
    m_error->setText(error);
    m_error->setVisible(!error.isEmpty());
    m_save->setEnabled(error.isEmpty());
}

void RuleDialog::save()
{
    Rule rule = m_rule;  // 编号不变
    if (!m_match->value(&rule.extract, &rule.condition, nullptr))
        return;
    rule.name = m_name->text().trimmed().isEmpty() ? rule.id : m_name->text().trimmed();
    rule.trigger = Rule::Trigger(m_trigger->currentData().toInt());
    rule.n = m_count->value();
    rule.once = m_once->isChecked();
    rule.delayMs = m_delay->value();
    rule.startFlow = m_flow->currentData().toString();
    rule.enabled = m_enabled->isChecked();

    const QStringList problems = m_apply(rule);
    if (problems.isEmpty()) {
        accept();
        return;
    }
    m_error->setText(problems.join('\n'));
    m_error->show();
}
