#include "ui/flowstatustile.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QLabel>
#include <QPushButton>
#include <QRegularExpression>
#include <QTimer>

#include "automation/automationstore.h"
#include "ui/elidedlabel.h"
#include "ui/theme.h"

FlowStatusTile::FlowStatusTile(const QString &title, Automation::AutomationStore *store, QWidget *parent)
    : Tile(title, parent), m_store(store), m_header(new ElidedLabel(QString(), this)), m_state(new QLabel(this)), m_pathLabel(new QLabel(this)),
      m_monitor(new QLabel(this)), m_result(new QLabel(this)), m_run(new QPushButton(tr("运行"), this)),
      m_stop(new QPushButton(tr("停止"), this)), m_timer(new QTimer(this))
{
    // 外观跟侧边栏的状态卡片一样(theme.qss 里 flowState / flowResult / stopFlowButton)
    m_header->setProperty("role", "commandName");
    m_state->setProperty("role", "flowState");
    m_pathLabel->setProperty("role", "commandContent");
    m_pathLabel->setWordWrap(true);
    m_monitor->setProperty("role", "note");  // 灰色小字(hint 是带虚线框的占位提示)
    m_monitor->setWordWrap(true);
    m_result->setProperty("role", "flowResult");
    m_result->setWordWrap(true);
    m_run->setProperty("size", "small");
    m_run->setProperty("role", "primary");
    m_stop->setObjectName(QStringLiteral("stopFlowButton"));  // 红色边框：危险操作
    m_stop->setProperty("size", "small");
    m_stop->setToolTip(tr("取消正在进行的等待，整个流程按「已取消」结束"));
    connect(m_run, &QPushButton::clicked, this, [this] {
        if (!m_flowId.isEmpty()) emit flowRequested(m_flowId);
    });
    connect(m_stop, &QPushButton::clicked, this, [this] { emit flowStopRequested(m_flowId); });

    auto *content = new QWidget(this);
    auto *layout = new QGridLayout(content);
    layout->setContentsMargins(12, 10, 10, 8);
    layout->setHorizontalSpacing(10);
    layout->setVerticalSpacing(6);
    layout->addWidget(m_header, 0, 0);
    layout->addWidget(m_state, 0, 1);
    layout->addWidget(m_run, 0, 2, Qt::AlignRight);
    layout->addWidget(m_stop, 0, 3, Qt::AlignRight);
    layout->setColumnMinimumWidth(4, 14);  // 第一行右边让出鼠标移上来才出现的 ✕
    layout->addWidget(m_pathLabel, 1, 0, 1, 5);
    layout->addWidget(m_monitor, 2, 0, 1, 5);
    layout->addWidget(m_result, 3, 0, 1, 5);
    layout->setRowStretch(4, 1);
    layout->setColumnStretch(0, 1);
    enableSettings();
    setContent(content);

    m_timer->setInterval(200);
    connect(m_timer, &QTimer::timeout, this, &FlowStatusTile::updateMonitor);
    if (m_store)  // 流程改名、删除：名字和「运行」按钮跟着变
        connect(m_store, &Automation::AutomationStore::changed, this, &FlowStatusTile::refresh);
    refresh();
    updateHeader();
}

void FlowStatusTile::setRunningFlow(const QString &flowId)
{
    if (flowId == m_runningFlowId)
        return;
    m_runningFlowId = flowId;
    if (flowId.isEmpty())
        m_path.clear();
    refresh();
}

void FlowStatusTile::setProfileName(const QString &name)
{
    m_profileName = name;
    refreshTitle();
    updateHeader();
}

QString FlowStatusTile::headerText() const
{
    const QRegularExpression defaultName(QStringLiteral("^%1 \\d+$").arg(QRegularExpression::escape(tr("流程状态"))));
    return !m_profileName.isEmpty() && defaultName.match(title()).hasMatch() ? m_profileName : title();
}

void FlowStatusTile::updateHeader()
{
    const QString text = headerText();
    m_header->setFullText(text);
    m_header->setToolTip(text);
}

// 名称标签显示当前方案名；用户自己改过名字(不是默认的「流程状态 N」)就显示用户起的名字
QString FlowStatusTile::titleText() const
{
    return headerText().toHtmlEscaped();
}

void FlowStatusTile::setPath(const QString &path)
{
    m_path = path;
    if (watching())
        m_pathLabel->setText(path);
}

void FlowStatusTile::setResult(const QString &flowId, const QString &text, bool success)
{
    if (!m_flowId.isEmpty() && flowId != m_flowId)
        return;  // 只看一个流程：别的流程的结果不显示
    m_resultText = text;
    m_resultSuccess = success;
    refresh();
}

bool FlowStatusTile::watching() const
{
    return !m_runningFlowId.isEmpty() && (m_flowId.isEmpty() || m_runningFlowId == m_flowId);
}

QString FlowStatusTile::flowName(const QString &id) const
{
    const Automation::Flow *flow = m_store ? m_store->findFlow(id) : nullptr;
    return flow ? flow->name : id;
}

void FlowStatusTile::refresh()
{
    const bool running = watching();
    const bool single = !m_flowId.isEmpty();
    const bool exists = single && m_store && m_store->findFlow(m_flowId);
    m_state->setText(running ? tr("● 运行中") : tr("● 空闲"));
    m_state->setProperty("running", running);
    Theme::repolish(m_state);
    if (running)
        m_pathLabel->setText(m_path.isEmpty() ? flowName(m_runningFlowId) : m_path);
    else if (single && !exists)
        m_pathLabel->setText(tr("流程「%1」已删除，右键「设置…」重新选择").arg(m_flowId));
    else if (single && !m_runningFlowId.isEmpty())
        m_pathLabel->setText(tr("「%1」：其他流程「%2」正在运行").arg(flowName(m_flowId), flowName(m_runningFlowId)));
    else if (single)
        m_pathLabel->setText(flowName(m_flowId));
    else
        m_pathLabel->setText(m_runningFlowId.isEmpty() ? tr("等待运行或规则触发") : QString());
    m_stop->setVisible(running);
    m_run->setVisible(!running && exists);
    m_run->setEnabled(m_runningFlowId.isEmpty());  // 同一时间只能运行一个流程
    m_result->setVisible(!m_resultText.isEmpty());
    m_result->setText(tr("上次：%1").arg(m_resultText));
    m_result->setProperty("success", m_resultSuccess);
    Theme::repolish(m_result);
    if (running) {
        m_timer->start();
        updateMonitor();
    } else {
        m_timer->stop();
        m_monitor->hide();
    }
}

void FlowStatusTile::updateMonitor()
{
    const QString text = watching() && m_monitorSource ? m_monitorSource() : QString();
    m_monitor->setText(text);
    m_monitor->setVisible(!text.isEmpty());
}

void FlowStatusTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("流程状态设置"));
    auto *flow = new QComboBox(&dialog);
    flow->addItem(tr("所有流程"), QString());
    if (m_store) {
        for (const Automation::Flow &item : m_store->flows())
            flow->addItem(item.name, item.id);
    }
    if (!m_flowId.isEmpty() && flow->findData(m_flowId) < 0)
        flow->addItem(tr("原流程已删除：%1").arg(m_flowId), m_flowId);
    flow->setCurrentIndex(qMax(0, flow->findData(m_flowId)));
    flow->setToolTip(tr("选择一个流程：空闲时显示「运行」按钮，只显示该流程的状态和结果"));
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Save)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("显示的流程"), flow);
    form->addRow(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return;
    const QString id = flow->currentData().toString();
    if (id != m_flowId)
        m_resultText.clear();  // 换了流程，之前的结果不是它的
    m_flowId = id;
    refresh();
}

QJsonObject FlowStatusTile::saveSettings() const
{
    return {{"flowId", m_flowId}};
}

void FlowStatusTile::loadSettings(const QJsonObject &settings)
{
    m_flowId = settings.value("flowId").toString();
    refresh();
}
