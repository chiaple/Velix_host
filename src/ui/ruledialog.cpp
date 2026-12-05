#include "ui/ruledialog.h"
#include "automation/bytepattern.h"
#include <QFontDatabase>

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

#include "ui/checkgroupeditor.h"
#include "ui/matcheditor.h"

using Automation::Flow;
using Automation::Rule;

RuleDialog::RuleDialog(const Rule &rule, const QList<Flow> &flows, Apply apply, QWidget *parent)
    : QDialog(parent)
    , m_rule(rule)
    , m_apply(std::move(apply))
    , m_name(new QLineEdit(rule.name, this))
    , m_source(new QComboBox(this))
    , m_match(new MatchEditor(this))
    , m_more(new CheckGroupEditor(false, {}, {}, this))
    , m_bytes(new QLineEdit(rule.bytes, this))
    , m_interval(new QSpinBox(this))
    , m_trigger(new QComboBox(this))
    , m_count(new QSpinBox(this))
    , m_once(new QCheckBox(tr("只触发一次"), this))
    , m_delay(new QSpinBox(this))
    , m_flow(new QComboBox(this))
    , m_enabled(new QCheckBox(tr("启用"), this))
    , m_error(new QLabel(this))
{
    setWindowTitle(tr("触发规则"));
    m_once->setToolTip(tr("重新连接设备后才会再次触发"));

    m_name->setPlaceholderText(tr("例如 CRC 不一致时升级"));
    m_match->setValue(rule.extract, rule.condition);
    m_more->setChecks(rule.moreChecks, rule.anyCheck);
    m_source->setObjectName(QStringLiteral("ruleSource"));
    m_source->addItem(tr("设备文本行或通道数值满足条件"), int(Rule::Source::Line));
    m_source->addItem(tr("收到指定字节序列"), int(Rule::Source::Bytes));
    m_source->addItem(tr("定时"), int(Rule::Source::Timer));
    m_source->setToolTip(tr("定时规则仅在已连接时生效"));
    m_source->addItem(tr("设备断开"), int(Rule::Source::Disconnect));
    m_source->setCurrentIndex(qMax(0, m_source->findData(int(rule.source))));
    m_bytes->setObjectName(QStringLiteral("ruleBytes"));
    m_bytes->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_bytes->setPlaceholderText(tr("例如 79 | 1F，或者 AA 55 ?? 00(?? 是任意一个字节)"));
    m_bytes->setToolTip(tr("十六进制；?? 是任意一个字节；| 隔开几种，收到哪种都算。\n"
                           "等到的字节在流程里是 ${TRIGGER_LINE}(写成 AA 55 01 00)"));
    m_interval->setObjectName(QStringLiteral("ruleInterval"));
    m_interval->setRange(1, 86400);
    m_interval->setSuffix(tr(" 秒"));
    m_interval->setValue(qMax(1, rule.intervalMs / 1000));
    m_interval->setToolTip(tr("连着设备时每隔这么久启动一次流程(定期读参数、心跳)；没连着时不走。流程还在跑就跳过这一次"));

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
    m_once->setToolTip(tr("设备每次重启都会输出该内容、但流程只需运行一次时勾选，避免重复启动"));
    m_delay->setRange(0, 600000);
    m_delay->setSingleStep(100);
    m_delay->setSuffix(QStringLiteral(" ms"));
    m_delay->setSpecialValueText(tr("立即启动"));  // 0 显示成这几个字
    m_delay->setValue(rule.delayMs);
    m_delay->setToolTip(tr("条件满足后延迟多久启动流程。\n"
                           "设备仍在输出时(例如菜单尚未输出完整)，等待输出结束后再发送命令"));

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
    m_triggerRow = triggerRow;
    triggerRow->addWidget(m_trigger, 1);
    triggerRow->addWidget(m_count);

    auto *form = new QFormLayout(this);
    m_form = form;
    form->addRow(tr("名称"), m_name);
    form->addRow(tr("触发来源"), m_source);
    form->addRow(m_match);  // 取值方式、条件、试一下
    form->addRow(m_more);   // 组合条件
    form->addRow(tr("字节"), m_bytes);
    form->addRow(tr("触发间隔"), m_interval);
    form->addRow(tr("触发方式"), triggerRow);
    form->addRow(QString(), m_once);
    form->addRow(tr("触发后延时"), m_delay);
    form->addRow(tr("启动流程"), m_flow);
    form->addRow(QString(), m_enabled);
    form->addRow(m_error);
    form->addRow(buttons);
    form->setSizeConstraint(QLayout::SetFixedSize);

    connect(m_match, &MatchEditor::changed, this, &RuleDialog::refresh);
    connect(m_more, &CheckGroupEditor::changed, this, &RuleDialog::refresh);
    connect(m_trigger, &QComboBox::currentIndexChanged, this, &RuleDialog::refresh);
    connect(m_source, &QComboBox::currentIndexChanged, this, &RuleDialog::refresh);
    connect(m_bytes, &QLineEdit::textChanged, this, &RuleDialog::refresh);
    connect(m_name, &QLineEdit::textChanged, this, &RuleDialog::refresh);
    refresh();
}

void RuleDialog::setVariables(const Automation::Variables &variables)
{
    m_match->setVariables(variables);
    m_more->setVariables(variables);
}

void RuleDialog::refresh()
{
    m_count->setVisible(Rule::Trigger(m_trigger->currentData().toInt()) != Rule::Trigger::Every);
    const auto source = Rule::Source(m_source->currentData().toInt());
    m_form->setRowVisible(m_match, source == Rule::Source::Line);
    m_form->setRowVisible(m_more, source == Rule::Source::Line);
    m_form->setRowVisible(m_bytes, source == Rule::Source::Bytes);
    m_form->setRowVisible(m_interval, source == Rule::Source::Timer);
    // 断开只有一次，没有累计、连续这些说法
    m_form->setRowVisible(m_triggerRow, source != Rule::Source::Disconnect);

    QString error;
    if (m_flow->count() == 0)
        error = tr("尚无流程。规则用于启动流程，请先新建流程");
    else if (source == Rule::Source::Line) {
        Automation::Extract extract;
        Automation::Condition condition;
        std::vector<Automation::Check> more;
        if (m_match->value(&extract, &condition, &error) && m_more->value(&more, nullptr, &error)) {
            for (const Automation::Check &check : more) {
                if (check.extract.isChannel() != extract.isChannel()) {
                    error = tr("组合条件须全部判断文字行，或全部判断通道数值");
                    break;
                }
            }
        }
    }
    else if (source == Rule::Source::Bytes) {
        if (m_bytes->text().trimmed().isEmpty())
            error = tr("请填写要等待的字节，例如 79");
        else if (!Automation::BytePattern::variableNames(m_bytes->text()).isEmpty())
            error = tr("规则里不能写 ${变量:类型}：等到的字节在流程里是 ${TRIGGER_LINE}");
        else if (!Automation::BytePattern::hasUntypedVariable(m_bytes->text()))
            Automation::BytePattern::parse(m_bytes->text(), nullptr, &error);
    }
    m_error->setText(error);
    m_error->setVisible(!error.isEmpty());
    m_save->setEnabled(error.isEmpty());
}

void RuleDialog::save()
{
    Rule rule = m_rule;  // 编号不变
    rule.source = Rule::Source(m_source->currentData().toInt());
    if (rule.source == Rule::Source::Line
        && (!m_match->value(&rule.extract, &rule.condition, nullptr)
            || !m_more->value(&rule.moreChecks, &rule.anyCheck, nullptr)))
        return;
    if (rule.source != Rule::Source::Line)
        rule.moreChecks.clear();
    rule.bytes = rule.source == Rule::Source::Bytes ? m_bytes->text().trimmed() : QString();
    rule.intervalMs = rule.source == Rule::Source::Timer ? m_interval->value() * 1000 : 0;

    rule.name = m_name->text().trimmed().isEmpty() ? rule.id : m_name->text().trimmed();
    rule.trigger = Rule::Trigger(m_trigger->currentData().toInt());
    if (rule.source == Rule::Source::Disconnect)
        rule.trigger = Rule::Trigger::Every;  // 断开只有一次，没有累计、连续这些说法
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
