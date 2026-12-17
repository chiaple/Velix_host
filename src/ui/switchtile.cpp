#include "ui/switchtile.h"

#include <QAbstractButton>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStandardItemModel>
#include <QTimer>

#include <cmath>

#include "automation/automationstore.h"
#include "data/channelstore.h"
#include "ui/lineending.h"
#include "ui/switchview.h"
#include "ui/theme.h"
#include "ui/helptext.h"

SwitchTile::SwitchTile(const QString &title, ChannelStore *store, QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_switch(new SwitchView(this))
    , m_label(new QLabel(this))
    , m_text(tr("开关"))
{
    m_label->setProperty("role", "switchText");
    connect(m_switch, &QAbstractButton::clicked, this, &SwitchTile::press);

    // 文字和开关并排放在中间，左右留空
    auto *content = new QWidget(this);
    auto *layout = new QHBoxLayout(content);
    layout->setContentsMargins(8, 0, 8, 0);
    layout->setSpacing(12);
    layout->addStretch();
    layout->addWidget(m_label);
    layout->addWidget(m_switch);
    layout->addStretch();

    enableSettings();
    setContent(content);

    // 跟着通道走时每秒看 10 次通道的值，跟数值显示控件一样快
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &SwitchTile::refreshFromChannel);
    timer->start(100);
    refreshText();
}

void SwitchTile::setAutomationStore(Automation::AutomationStore *store)
{
    m_automation = store;
    if (store) {
        connect(store, &Automation::AutomationStore::flowsChanged, this, &SwitchTile::refreshText);
        connect(store, &Automation::AutomationStore::rulesChanged, this, [this] {
            refreshFromRule();
            refreshText();
        });
    }
    refreshFromRule();
    refreshText();
}

const Automation::Rule *SwitchTile::boundRule() const
{
    if (!m_automation || m_ruleId.isEmpty())
        return nullptr;
    for (const Automation::Rule &rule : m_automation->rules()) {
        if (rule.id == m_ruleId)
            return &rule;
    }
    return nullptr;
}

void SwitchTile::refreshFromRule()
{
    if (m_ruleId.isEmpty()) {
        m_switch->setEnabled(true);
        return;
    }
    const Automation::Rule *rule = boundRule();
    m_switch->setEnabled(rule != nullptr);
    m_switch->setOn(rule && rule->enabled);
}

void SwitchTile::setRunningFlowId(const QString &id)
{
    if (id == m_runningFlowId) return;
    m_runningFlowId = id;
    refreshFromFlow();
}

QString SwitchTile::followedFlow() const
{
    if (m_on.kind == QLatin1String("flow")) return m_on.flowId;
    if (m_off.kind == QLatin1String("stopFlow")) return m_off.flowId;
    return QString();
}

void SwitchTile::refreshFromFlow()
{
    if (!m_ruleId.isEmpty() || !m_followFlow || m_feedbackChannel >= 0) return;
    const QString flow = followedFlow();
    // 「关」停止的是任意流程(没指定)：有流程在跑就算开
    m_switch->setOn(flow.isEmpty() ? !m_runningFlowId.isEmpty() : m_runningFlowId == flow);
}

static bool actionConfigured(const SwitchTile::Action &action)
{
    if (action.kind == QLatin1String("command")) return !action.command.isEmpty();
    if (action.kind == QLatin1String("flow")) return !action.flowId.isEmpty();
    return action.kind == QLatin1String("stopFlow");
}

bool SwitchTile::perform(bool on, QString *error)
{
    if (!m_ruleId.isEmpty()) {
        const Automation::Rule *rule = boundRule();
        if (!rule) {
            if (error) *error = tr("「%1」绑定的触发规则「%2」不存在或不在当前方案中").arg(title(), m_ruleId);
            return false;
        }
        m_automation->setRuleEnabled(m_ruleId, on);
        return true;
    }
    const Action &action = on ? m_on : m_off;
    const QString side = on ? tr("开") : tr("关");
    if (action.kind == QLatin1String("command")) {
        if (action.command.isEmpty()) {
            if (error) *error = tr("「%1」没有设置「%2」的命令").arg(title(), side);
            return false;
        }
        emit commandRequested(action.command.toUtf8() + m_lineEnding);
    } else if (action.kind == QLatin1String("flow")) {
        if (!m_automation || !m_automation->findFlow(action.flowId)) {
            if (error) *error = tr("「%1」「%2」时运行的流程不存在").arg(title(), side);
            return false;
        }
        if (m_runningFlowId != action.flowId) emit flowRequested(action.flowId);
    } else if (action.kind == QLatin1String("stopFlow")) {
        if (!m_runningFlowId.isEmpty() && (action.flowId.isEmpty() || action.flowId == m_runningFlowId))
            emit flowStopRequested(action.flowId);
    }
    // 不跟通道、不跟流程时点了马上切换；跟着走的等回报
    if (m_feedbackChannel < 0 && !m_followFlow)
        m_switch->setOn(on);
    return true;
}

void SwitchTile::press()
{
    if (m_ruleId.isEmpty() && !actionConfigured(m_on) && !actionConfigured(m_off)) {
        openSettings();  // 还没设置动作，先去设置
        return;
    }
    // 只设了一边也行(比如只有「开」的命令)，另一边就只切换不动作
    QString error;
    if (!perform(!m_switch->isOn(), &error) && !error.isEmpty())
        m_switch->setToolTip(error);
}

bool SwitchTile::isOn() const
{
    return m_switch && m_switch->isOn();
}

bool SwitchTile::operate(const QJsonValue &value, QString *error)
{
    bool on = false;
    if (value.isBool()) {
        on = value.toBool();
    } else if (value.isDouble()) {
        on = value.toDouble() != 0;
    } else {
        const QString text = value.toString().trimmed().toLower();
        if (text == QLatin1String("on") || text == QLatin1String("true") || text == QLatin1String("1") || text == QStringLiteral("开"))
            on = true;
        else if (!(text == QLatin1String("off") || text == QLatin1String("false") || text == QLatin1String("0") || text == QStringLiteral("关"))) {
            if (error) *error = tr("「%1」需要 true(开)或 false(关)").arg(title());
            return false;
        }
    }
    if (!m_ruleId.isEmpty())
        return perform(on, error);
    const Action &action = on ? m_on : m_off;
    if (action.kind == QLatin1String("none")) {
        if (error) *error = on ? tr("「%1」没有设置「开」的动作").arg(title()) : tr("「%1」没有设置「关」的动作").arg(title());
        return false;
    }
    // 跟点一下一样执行对应的动作
    return perform(on, error);
}

void SwitchTile::refreshFromChannel()
{
    if (!m_ruleId.isEmpty() || m_feedbackChannel < 0 || m_feedbackChannel >= m_store->count())
        return;
    const ChannelStore::Channel &channel = m_store->channel(m_feedbackChannel);
    if (channel.samples.isEmpty())
        return;
    const float value = channel.samples.last();
    if (std::isfinite(value))
        m_switch->setOn(std::abs(value) >= 0.5f);  // 四舍五入后不是 0 就算开：设备发的 1 传过来可能是 0.9999
}

void SwitchTile::refreshText()
{
    if (!m_ruleId.isEmpty()) {
        const Automation::Rule *rule = boundRule();
        const QString shown = m_text.isEmpty() ? (rule ? rule->name : m_ruleId) : m_text;
        m_label->setText(shown);
        m_label->setVisible(!shown.isEmpty());
        m_switch->setToolTip(rule ? tr("控制触发规则「%1」的启用与停用（与侧边栏同步）").arg(rule->name)
                                  : tr("触发规则「%1」不在当前方案中或已删除").arg(m_ruleId));
        return;
    }
    m_label->setText(m_text);
    m_label->setVisible(!m_text.isEmpty());
    auto flowName = [this](const QString &id) {
        const Automation::Flow *flow = m_automation && !id.isEmpty() ? m_automation->findFlow(id) : nullptr;
        return flow ? flow->name : (id.isEmpty() ? QString() : tr("(已删除的流程)"));
    };
    auto describe = [&](const Action &action) -> QString {
        if (action.kind == QLatin1String("command"))
            return action.command.isEmpty() ? QString() : tr("发送 %1").arg(action.command);
        if (action.kind == QLatin1String("flow"))
            return tr("运行流程「%1」").arg(flowName(action.flowId));
        if (action.kind == QLatin1String("stopFlow"))
            return action.flowId.isEmpty() ? tr("停止正在运行的流程") : tr("停止流程「%1」").arg(flowName(action.flowId));
        return QString();
    };
    QStringList tips;
    if (const QString on = describe(m_on); !on.isEmpty())
        tips << tr("开：%1").arg(on);
    if (const QString off = describe(m_off); !off.isEmpty())
        tips << tr("关：%1").arg(off);
    if (m_feedbackChannel >= 0)
        tips << tr("开关的状态跟着通道 CH%1(0 = 关，1 = 开)").arg(m_feedbackChannel);
    else if (m_followFlow)
        tips << tr("开关的状态跟着流程是否在运行");
    m_switch->setToolTip(tips.isEmpty() ? tr("尚未设置动作，单击进行设置") : tips.join(QLatin1Char('\n')));
}

void SwitchTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("开关设置"));

    auto *text = new QLineEdit(m_text, &dialog);
    text->setPlaceholderText(tr("开关旁显示的文字，例如 电机使能"));

    auto *target = new QComboBox(&dialog);
    target->addItem(tr("自定义动作（命令 / 流程）"), QStringLiteral("actions"));
    target->addItem(tr("控制触发规则"), QStringLiteral("rule"));
    target->setCurrentIndex(m_ruleId.isEmpty() ? 0 : 1);

    auto *ruleBox = new QComboBox(&dialog);
    if (m_automation) {
        for (const Automation::Rule &rule : m_automation->rules())
            ruleBox->addItem(rule.name, rule.id);
    }
    if (!m_ruleId.isEmpty() && ruleBox->findData(m_ruleId) < 0)
        ruleBox->addItem(tr("原规则已删除或不在当前方案：%1").arg(m_ruleId), m_ruleId);
    if (ruleBox->count() == 0) {
        ruleBox->addItem(tr("当前方案暂无触发规则"), QString());
        ruleBox->setEnabled(false);
    } else {
        ruleBox->setCurrentIndex(qMax(0, ruleBox->findData(m_ruleId)));
    }
    auto *ruleHint = new QLabel(tr("拨动开关直接启用或停用该触发规则，开关状态与侧边栏「自动化」实时同步。"), &dialog);
    ruleHint->setProperty("role", "note");
    ruleHint->setWordWrap(true);
    HelpText::attach(ruleHint);

    // 每一边：动作下拉框 + 命令输入框(等宽字体，看清空格和大小写) + 流程下拉框
    struct SideEditors { QComboBox *kind; QLineEdit *command; QComboBox *flow; };
    auto sideEditors = [&](const Action &action, const QString &placeholder) {
        SideEditors e;
        e.kind = new QComboBox(&dialog);
        e.kind->addItem(tr("发送命令"), QStringLiteral("command"));
        e.kind->addItem(tr("运行流程"), QStringLiteral("flow"));
        e.kind->addItem(tr("停止流程"), QStringLiteral("stopFlow"));
        e.kind->addItem(tr("不执行动作"), QStringLiteral("none"));
        e.kind->setCurrentIndex(qMax(0, e.kind->findData(action.kind)));
        e.command = new QLineEdit(action.command, &dialog);
        e.command->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        e.command->setPlaceholderText(placeholder);
        e.command->setMinimumWidth(240);
        e.flow = new QComboBox(&dialog);
        e.flow->addItem(tr("正在运行的任意流程"), QString());  // 只在「停止流程」时可选
        if (m_automation)
            for (const Automation::Flow &flow : m_automation->flows()) e.flow->addItem(flow.name, flow.id);
        if (!action.flowId.isEmpty() && e.flow->findData(action.flowId) < 0)
            e.flow->addItem(tr("(已删除的流程)"), action.flowId);
        e.flow->setCurrentIndex(qMax(0, e.flow->findData(action.flowId)));
        return e;
    };
    const SideEditors on = sideEditors(m_on, tr("例如 MOTOR ON"));
    const SideEditors off = sideEditors(m_off, tr("例如 MOTOR OFF"));

    auto *ending = new QComboBox(&dialog);
    LineEnding::populate(ending, m_lineEnding);

    // 「状态」：点击即切换 / 跟着流程走 / 跟着某个通道(后面列出现有通道；还没有数据时也能先按编号选好)
    auto *feedback = new QComboBox(&dialog);
    feedback->addItem(tr("点击即切换"), -1);
    feedback->addItem(tr("跟随流程运行状态"), -2);
    const int count = qMax(m_store->count(), m_feedbackChannel + 1);
    for (int i = 0; i < count; ++i) {
        const QString name = i < m_store->count() ? m_store->channel(i).name : QStringLiteral("CH%1").arg(i);
        feedback->addItem(tr("跟随通道 %1  (CH%2)").arg(name).arg(i), i);
    }
    feedback->setCurrentIndex(feedback->findData(m_feedbackChannel >= 0 ? m_feedbackChannel : (m_followFlow ? -2 : -1)));
    auto *feedbackHint = new QLabel(&dialog);
    feedbackHint->setProperty("role", "note");
    feedbackHint->setWordWrap(true);
    HelpText::attach(feedbackHint);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    auto *saveButton = buttons->button(QDialogButtonBox::Save);
    saveButton->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("文字"), text);
    form->addRow(tr("用途"), target);
    form->addRow(tr("触发规则"), ruleBox);
    form->addRow(ruleHint);
    form->addRow(tr("开启时"), on.kind);
    form->addRow(tr("开启命令"), on.command);
    form->addRow(tr("开启流程"), on.flow);
    form->addRow(tr("关闭时"), off.kind);
    form->addRow(tr("关闭命令"), off.command);
    form->addRow(tr("关闭流程"), off.flow);
    form->addRow(tr("行尾"), ending);
    form->addRow(tr("开关状态"), feedback);
    form->addRow(feedbackHint);
    form->addRow(buttons);

    QString lastAutoText;
    auto maybeFillRuleName = [&] {
        if (target->currentData().toString() != QLatin1String("rule"))
            return;
        const QString ruleId = ruleBox->currentData().toString();
        if (ruleId.isEmpty())
            return;
        const QString current = text->text().trimmed();
        if (current.isEmpty() || current == tr("开关") || current == lastAutoText) {
            text->setText(ruleBox->currentText());
            lastAutoText = ruleBox->currentText();
        }
    };

    auto refresh = [&] {
        const bool isRule = target->currentData().toString() == QLatin1String("rule");
        form->setRowVisible(ruleBox, isRule);
        form->setRowVisible(ruleHint, isRule);
        bool anyCommand = false;
        for (const SideEditors *e : {&on, &off}) {
            const QString kind = e->kind->currentData().toString();
            form->setRowVisible(e->kind, !isRule);
            form->setRowVisible(e->command, !isRule && kind == QLatin1String("command"));
            form->setRowVisible(e->flow, !isRule && (kind == QLatin1String("flow") || kind == QLatin1String("stopFlow")));
            // 「正在运行的任意流程」只对停止有意义
            auto *model = qobject_cast<QStandardItemModel *>(e->flow->model());
            if (QStandardItem *any = model ? model->item(0) : nullptr)
                any->setEnabled(kind == QLatin1String("stopFlow"));
            if (kind == QLatin1String("flow") && e->flow->currentIndex() == 0 && e->flow->count() > 1)
                e->flow->setCurrentIndex(1);
            anyCommand = anyCommand || kind == QLatin1String("command");
        }
        form->setRowVisible(ending, !isRule && anyCommand);
        form->setRowVisible(feedback, !isRule);
        form->setRowVisible(feedbackHint, !isRule);
        const int mode = feedback->currentData().toInt();
        feedbackHint->setText(mode == -2 ? tr("「开启时」运行的流程(未设置则为「关闭时」停止的流程)正在运行时显示为开，流程结束后自动回到关。")
                              : mode >= 0 ? tr("设备把开关的真实状态当一路通道发回来时选它：0 是关，1 是开(四舍五入后不是 0 都算开)。\n"
                                               "开关只显示设备说的状态，点了只执行动作，等设备回报了才变")
                                          : tr("点一下就切换，上位机自己记录当前是开还是关。"));
        saveButton->setEnabled(!isRule || !ruleBox->currentData().toString().isEmpty());
        maybeFillRuleName();
    };
    connect(target, &QComboBox::currentIndexChanged, &dialog, refresh);
    connect(ruleBox, &QComboBox::currentIndexChanged, &dialog, refresh);
    for (const SideEditors *e : {&on, &off}) {
        connect(e->kind, &QComboBox::currentIndexChanged, &dialog, refresh);
        connect(e->flow, &QComboBox::currentIndexChanged, &dialog, refresh);
    }
    connect(feedback, &QComboBox::currentIndexChanged, &dialog, refresh);
    refresh();

    if (dialog.exec() != QDialog::Accepted)
        return;

    m_text = text->text().trimmed();
    if (target->currentData().toString() == QLatin1String("rule")) {
        m_ruleId = ruleBox->currentData().toString();
    } else {
        m_ruleId.clear();
        auto apply = [](Action &action, const SideEditors &e) {
            action.kind = e.kind->currentData().toString();
            action.command = e.command->text().trimmed();  // 换成别的动作也留着，切回来时还在
            action.flowId = e.flow->currentData().toString();
        };
        apply(m_on, on);
        apply(m_off, off);
        m_lineEnding = ending->currentData().toByteArray();
        const int mode = feedback->currentData().toInt();
        m_feedbackChannel = qMax(-1, mode);
        m_followFlow = mode == -2;
    }
    refreshFromRule();
    refreshText();
    refreshFromChannel();
    refreshFromFlow();
}

// 保存：{"text": "电机使能", "onAction": "command", "onCommand": "MOTOR ON", "onFlowId": "",
//        "offAction": "stopFlow", "offCommand": "", "offFlowId": "", "lineEnding": "\r\n",
//        "feedbackChannel": -1, "followFlow": false}
// 绑定触发规则时额外保存 "ruleId": "OnBoot"
// onAction / offAction：command | flow | stopFlow | none。老布局没有这两项：按命令处理
// 开 / 关的状态不存：重启以后设备不一定还是那个状态，从「关」开始(跟着通道、流程、规则走的话马上按实际状态来)
QJsonObject SwitchTile::saveSettings() const
{
    QJsonObject json{
        {"text", m_text},
        {"onAction", m_on.kind},
        {"onCommand", m_on.command},
        {"onFlowId", m_on.flowId},
        {"offAction", m_off.kind},
        {"offCommand", m_off.command},
        {"offFlowId", m_off.flowId},
        {"lineEnding", QString::fromLatin1(m_lineEnding)},
        {"feedbackChannel", m_feedbackChannel},
        {"followFlow", m_followFlow},
    };
    if (!m_ruleId.isEmpty())
        json.insert(QStringLiteral("ruleId"), m_ruleId);
    return json;
}

void SwitchTile::loadSettings(const QJsonObject &settings)
{
    m_text = settings.value("text").toString(m_text);
    m_ruleId = settings.value("ruleId").toString();
    auto load = [&settings](Action &action, const QString &prefix) {
        action.command = settings.value(prefix + QStringLiteral("Command")).toString();
        action.flowId = settings.value(prefix + QStringLiteral("FlowId")).toString();
        // 没写动作：设了流程就是运行流程，否则发命令(老布局)
        QString kind = settings.value(prefix + QStringLiteral("Action")).toString();
        if (kind.isEmpty()) kind = action.flowId.isEmpty() ? QStringLiteral("command") : QStringLiteral("flow");
        if (kind != QLatin1String("flow") && kind != QLatin1String("stopFlow") && kind != QLatin1String("none"))
            kind = QStringLiteral("command");
        action.kind = kind;
    };
    load(m_on, QStringLiteral("on"));
    load(m_off, QStringLiteral("off"));
    m_lineEnding = settings.value("lineEnding").toString(QStringLiteral("\r\n")).toLatin1();
    m_feedbackChannel = qMax(-1, settings.value("feedbackChannel").toInt(-1));
    m_followFlow = settings.value("followFlow").toBool();
    refreshFromRule();
    refreshText();
    refreshFromChannel();
    refreshFromFlow();
}

// 删了 / 插了一个 function 通道：跟着的通道编号跟着挪；跟着的正好是被删的那个，就改成不跟(-1)
void SwitchTile::channelRemoved(int index)
{
    if (m_feedbackChannel >= 0)
        m_feedbackChannel = afterRemoval(m_feedbackChannel, index, -1);
}

void SwitchTile::channelInserted(int index)
{
    if (m_feedbackChannel >= 0)
        m_feedbackChannel = afterInsertion(m_feedbackChannel, index);
}
