#include "ui/buttontile.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QToolTip>

#include "data/commandstore.h"
#include "automation/automationstore.h"
#include "ui/lineending.h"
#include "ui/theme.h"

ButtonTile::ButtonTile(const QString &title, CommandStore *commands, QWidget *parent)
    : Tile(title, parent)
    , m_button(new QPushButton(this))
    , m_commands(commands)
    , m_label(tr("按钮"))
{
    m_button->setObjectName(QStringLiteral("commandButton"));
    m_button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);  // 撑满整个控件
    connect(m_button, &QPushButton::clicked, this, &ButtonTile::press);
    setDragHandle(m_button);  // 按住按钮移动就是拖控件(见 Tile::setDragHandle)

    // 侧边栏里改了、删了指令：按钮上的字(可能用的是指令名字)和提示跟着变
    if (m_commands)
        connect(m_commands, &CommandStore::changed, this, &ButtonTile::refreshButton);

    enableSettings();
    setContent(m_button);
    refreshButton();
}

void ButtonTile::setAutomationStore(Automation::AutomationStore *store)
{
    m_automation = store;
    if (store) connect(store, &Automation::AutomationStore::flowsChanged, this, &ButtonTile::refreshButton);
    refreshButton();
}

const Command *ButtonTile::boundCommand() const
{
    if (m_commandId.isEmpty() || !m_commands)
        return nullptr;
    const int index = m_commands->indexOf(m_commandId);
    return index < 0 ? nullptr : &m_commands->at(index);
}

QString ButtonTile::displayLabel() const
{
    if (!m_label.isEmpty())
        return m_label;
    if (!m_flowId.isEmpty() && m_automation) {
        if (const Automation::Flow *flow = m_automation->findFlow(m_flowId)) return flow->name;
    }
    if (const Command *bound = boundCommand())
        return bound->name;
    return tr("按钮");
}

void ButtonTile::press()
{
    if (!m_flowId.isEmpty()) {
        if (m_automation && m_automation->findFlow(m_flowId)) emit flowRequested(m_flowId);
        else openSettings();
        return;
    }
    if (m_commandId.isEmpty()) {
        if (m_command.isEmpty()) {
            openSettings();  // 还没设置命令，先去设置
            return;
        }
        emit commandRequested(m_command.toUtf8() + m_lineEnding);
        return;
    }

    const Command *bound = boundCommand();
    if (!bound) {
        openSettings();  // 绑定的指令删掉了：打开设置重新选(设置里会显示「已删除的指令」)
        return;
    }
    bool ok = false;
    const QByteArray payload = bound->payload(&ok);
    if (!ok) {
        // 十六进制写错了：按钮下面浮出一行提示，不发
        QToolTip::showText(m_button->mapToGlobal(QPoint(0, m_button->height())),
                           tr("指令「%1」的十六进制写错了，到侧边栏「指令」里改").arg(bound->name), m_button);
        return;
    }
    emit commandRequested(payload);
}

void ButtonTile::refreshButton()
{
    m_button->setText(displayLabel());
    QString tip;
    if (!m_flowId.isEmpty())
        tip = m_automation && m_automation->findFlow(m_flowId)
                  ? tr("运行流程「%1」").arg(m_automation->findFlow(m_flowId)->name)
                  : tr("绑定的流程已删除，点一下重新选择");
    else if (m_commandId.isEmpty())
        tip = m_command.isEmpty() ? tr("还没设置命令，点一下去设置") : tr("发送：%1").arg(m_command);
    else if (const Command *bound = boundCommand())
        tip = tr("发送指令「%1」：%2").arg(bound->name, bound->content);
    else
        tip = tr("绑定的指令已经在侧边栏里删掉了，点一下重新选");
    m_button->setToolTip(tip + tr("\n按住拖动可以移动"));
}

// 设置对话框：现做现用，exec() 会等用户点了确定或取消才返回
void ButtonTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("按钮设置"));

    auto *label = new QLineEdit(m_label, &dialog);
    label->setMinimumWidth(240);
    auto *action = new QComboBox(&dialog);
    action->addItem(tr("发送指令"));
    action->addItem(tr("运行自动化流程"));
    action->setCurrentIndex(m_flowId.isEmpty() ? 0 : 1);
    auto *flow = new QComboBox(&dialog);
    if (m_automation) {
        for (const Automation::Flow &item : m_automation->flows())
            flow->addItem(item.name, item.id);
    }
    if (!m_flowId.isEmpty() && flow->findData(m_flowId) < 0)
        flow->addItem(tr("原流程已删除"), m_flowId);
    flow->setCurrentIndex(flow->findData(m_flowId));

    // 发什么：自己填一条命令，或者用侧边栏「指令」里的一条。下拉框每项带着指令编号(itemData)，空 = 自己填
    auto *source = new QComboBox(&dialog);
    source->addItem(tr("自己填写命令"), QString());
    if (m_commands) {
        for (int i = 0; i < m_commands->count(); ++i) {
            const Command &item = m_commands->at(i);
            source->addItem(tr("指令：%1").arg(item.name), item.id);
        }
    }
    if (!m_commandId.isEmpty()) {
        int index = source->findData(m_commandId);
        if (index < 0) {  // 绑定的指令删掉了：列一项出来，不然一打开设置就悄悄换成「自己填写」
            source->addItem(tr("(已删除的指令)"), m_commandId);
            index = source->count() - 1;
        }
        source->setCurrentIndex(index);
    }
    source->setToolTip(tr("用侧边栏「指令」里的指令：以后在侧边栏里改了指令，按钮发的跟着变"));

    auto *command = new QLineEdit(m_command, &dialog);
    command->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    command->setPlaceholderText(tr("比如 STOP"));
    command->setMinimumWidth(240);

    auto *ending = new QComboBox(&dialog);
    LineEnding::populate(ending, m_lineEnding);

    // 下面一行实时显示：点按钮会发什么；选了删掉的指令显示原因
    auto *preview = new QLabel(&dialog);
    preview->setWordWrap(true);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    QPushButton *ok = buttons->button(QDialogButtonBox::Save);
    ok->setText(tr("保存"));
    ok->setProperty("role", "primary");
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *form = new QFormLayout(&dialog);

    auto refresh = [&] {
        const bool runFlow = action->currentIndex() == 1;
        form->setRowVisible(flow, runFlow);
        form->setRowVisible(source, !runFlow);
        form->setRowVisible(command, !runFlow && source->currentData().toString().isEmpty());
        form->setRowVisible(ending, !runFlow && source->currentData().toString().isEmpty());
        if (runFlow) {
            const QString id = flow->currentData().toString();
            const Automation::Flow *chosen = m_automation ? m_automation->findFlow(id) : nullptr;
            preview->setText(chosen ? tr("点按钮运行流程：%1").arg(chosen->name) : tr("请选择现有流程"));
            ok->setEnabled(chosen != nullptr);
            return;
        }
        const QString id = source->currentData().toString();
        // 用指令时，自己填的命令和行尾用不上，藏起来(行尾跟着指令走，在侧边栏里改)
        form->setRowVisible(command, id.isEmpty());
        form->setRowVisible(ending, id.isEmpty());

        const Command *bound = nullptr;
        if (!id.isEmpty() && m_commands && m_commands->indexOf(id) >= 0)
            bound = &m_commands->at(m_commands->indexOf(id));
        // 按钮文字留空：绑定指令时显示指令名字。提示文字(placeholder)告诉用户留空会显示什么
        label->setPlaceholderText(bound ? tr("留空就显示「%1」").arg(bound->name) : tr("按钮"));

        QString error;
        if (!id.isEmpty() && !bound)
            error = tr("这条指令已经在侧边栏里删掉了，换一条");
        if (error.isEmpty()) {
            if (bound)
                preview->setText(tr("点按钮发送：%1").arg(bound->content));
            else if (command->text().trimmed().isEmpty())
                preview->setText(tr("还没填命令：点按钮会打开这个设置"));
            else
                preview->setText(tr("点按钮发送：%1").arg(command->text().trimmed()));
        } else {
            preview->setText(error);
        }
        // 平时是灰色小字(note)，出错变红(hintError)。属性改了要让样式表重新套一遍
        preview->setProperty("role", error.isEmpty() ? "note" : "hintError");
        Theme::repolish(preview);
        ok->setEnabled(error.isEmpty());
    };
    connect(source, &QComboBox::currentIndexChanged, &dialog, refresh);
    connect(action, &QComboBox::currentIndexChanged, &dialog, refresh);
    connect(flow, &QComboBox::currentIndexChanged, &dialog, refresh);
    connect(command, &QLineEdit::textChanged, &dialog, refresh);

    form->addRow(tr("按钮文字"), label);
    form->addRow(tr("点击后"), action);
    form->addRow(tr("流程"), flow);
    form->addRow(tr("发送"), source);
    form->addRow(tr("命令"), command);
    form->addRow(tr("行尾"), ending);
    form->addRow(preview);
    form->addRow(buttons);
    refresh();  // 表单排好之后再刷一次：要按选的发送方式藏起不用的行

    if (dialog.exec() != QDialog::Accepted)
        return;

    m_commandId = source->currentData().toString();
    m_flowId = action->currentIndex() == 1 ? flow->currentData().toString() : QString();
    m_label = label->text().trimmed();
    if (!m_flowId.isEmpty() && m_label == tr("按钮")) m_label.clear();
    if (m_label.isEmpty() && m_commandId.isEmpty() && m_flowId.isEmpty())
        m_label = tr("按钮");  // 没绑定指令时空着没意义，跟以前一样写「按钮」
    m_command = command->text().trimmed();  // 选了指令也留着自己填的，切回「自己填写」时还在
    m_lineEnding = ending->currentData().toByteArray();
    refreshButton();
}

// 保存：{"label": "停止", "command": "STOP", "lineEnding": "\r\n", "commandId": ""}
// commandId：绑定的侧边栏指令的编号，空 = 用 command 自己填的命令(老版本存的布局没有这一项，也是空)。
// label 空 = 显示绑定的指令名字
QJsonObject ButtonTile::saveSettings() const
{
    return {
        {"label", m_label},
        {"command", m_command},
        {"lineEnding", QString::fromLatin1(m_lineEnding)},
        {"commandId", m_commandId},
        {"flowId", m_flowId},
    };
}

void ButtonTile::loadSettings(const QJsonObject &settings)
{
    m_label = settings.value("label").toString(m_label);
    m_command = settings.value("command").toString();
    m_lineEnding = settings.value("lineEnding").toString(QStringLiteral("\r\n")).toLatin1();
    m_commandId = settings.value("commandId").toString();
    m_flowId = settings.value("flowId").toString();
    refreshButton();
}
