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
#include <QTimer>

#include <cmath>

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

void SwitchTile::press()
{
    if (m_onCommand.isEmpty() && m_offCommand.isEmpty()) {
        openSettings();  // 还没设置命令，先去设置
        return;
    }

    const bool turnOn = !m_switch->isOn();
    const QString &command = turnOn ? m_onCommand : m_offCommand;
    if (!command.isEmpty())  // 只设了一条也行(比如只有「开」的命令)，另一边就只切换不发
        emit commandRequested(command.toUtf8() + m_lineEnding);
    if (m_feedbackChannel < 0)
        m_switch->setOn(turnOn);  // 不跟通道：点了马上切换。跟通道的话等设备回报(refreshFromChannel)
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
    const QString &command = on ? m_onCommand : m_offCommand;
    if (command.isEmpty()) {
        if (error) *error = on ? tr("「%1」没有设置「开」的命令").arg(title()) : tr("「%1」没有设置「关」的命令").arg(title());
        return false;
    }
    // 跟点一下一样发对应的命令；不跟通道时开关马上切换，跟通道时等设备回报
    emit commandRequested(command.toUtf8() + m_lineEnding);
    if (m_feedbackChannel < 0)
        m_switch->setOn(on);
    return true;
}

void SwitchTile::refreshFromChannel()
{
    if (m_feedbackChannel < 0 || m_feedbackChannel >= m_store->count())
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
    m_label->setText(m_text);
    m_label->setVisible(!m_text.isEmpty());
    QStringList tips;
    if (!m_onCommand.isEmpty())
        tips << tr("开：发送 %1").arg(m_onCommand);
    if (!m_offCommand.isEmpty())
        tips << tr("关：发送 %1").arg(m_offCommand);
    if (m_feedbackChannel >= 0)
        tips << tr("开关的状态跟着通道 CH%1(0 = 关，1 = 开)").arg(m_feedbackChannel);
    m_switch->setToolTip(tips.isEmpty() ? tr("尚未设置命令，单击进行设置") : tips.join(QLatin1Char('\n')));
}

void SwitchTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("开关设置"));

    auto *text = new QLineEdit(m_text, &dialog);
    text->setPlaceholderText(tr("开关旁显示的文字，例如 电机使能"));

    // 两条命令用等宽字体，看清空格和大小写
    auto commandEdit = [&dialog](const QString &value, const QString &placeholder) {
        auto *edit = new QLineEdit(value, &dialog);
        edit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        edit->setPlaceholderText(placeholder);
        edit->setMinimumWidth(240);
        return edit;
    };
    auto *onCommand = commandEdit(m_onCommand, tr("例如 MOTOR ON"));
    auto *offCommand = commandEdit(m_offCommand, tr("例如 MOTOR OFF"));

    auto *ending = new QComboBox(&dialog);
    LineEnding::populate(ending, m_lineEnding);

    // 「状态跟着」：第一项是不跟，后面列出现有通道；还没有数据时也能先按编号选好
    auto *feedback = new QComboBox(&dialog);
    feedback->addItem(tr("不绑定(点击即切换)"), -1);
    const int count = qMax(m_store->count(), m_feedbackChannel + 1);
    for (int i = 0; i < count; ++i) {
        const QString name = i < m_store->count() ? m_store->channel(i).name : QStringLiteral("CH%1").arg(i);
        feedback->addItem(QStringLiteral("%1  (CH%2)").arg(name).arg(i), i);
    }
    feedback->setCurrentIndex(feedback->findData(m_feedbackChannel));
    auto *feedbackHint = new QLabel(tr("设备把开关的真实状态当一路通道发回来时选它：0 是关，1 是开(四舍五入后不是 0 都算开)。\n"
                                       "开关只显示设备说的状态，点了只发命令，等设备回报了才变"),
                                    &dialog);
    feedbackHint->setProperty("role", "note");
    feedbackHint->setWordWrap(true);
    HelpText::attach(feedbackHint);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Save)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("文字"), text);
    form->addRow(tr("开启时发送"), onCommand);
    form->addRow(tr("关闭时发送"), offCommand);
    form->addRow(tr("行尾"), ending);
    form->addRow(tr("状态绑定通道"), feedback);
    form->addRow(feedbackHint);
    form->addRow(buttons);

    if (dialog.exec() != QDialog::Accepted)
        return;

    m_text = text->text().trimmed();
    m_onCommand = onCommand->text().trimmed();
    m_offCommand = offCommand->text().trimmed();
    m_lineEnding = ending->currentData().toByteArray();
    m_feedbackChannel = feedback->currentData().toInt();
    refreshText();
    refreshFromChannel();
}

// 保存：{"text": "电机使能", "onCommand": "MOTOR ON", "offCommand": "MOTOR OFF", "lineEnding": "\r\n", "feedbackChannel": -1}
// 开 / 关的状态不存：重启以后设备不一定还是那个状态，从「关」开始(跟着通道走的话马上按设备回报的来)
QJsonObject SwitchTile::saveSettings() const
{
    return {
        {"text", m_text},
        {"onCommand", m_onCommand},
        {"offCommand", m_offCommand},
        {"lineEnding", QString::fromLatin1(m_lineEnding)},
        {"feedbackChannel", m_feedbackChannel},
    };
}

void SwitchTile::loadSettings(const QJsonObject &settings)
{
    m_text = settings.value("text").toString(m_text);
    m_onCommand = settings.value("onCommand").toString();
    m_offCommand = settings.value("offCommand").toString();
    m_lineEnding = settings.value("lineEnding").toString(QStringLiteral("\r\n")).toLatin1();
    m_feedbackChannel = qMax(-1, settings.value("feedbackChannel").toInt(-1));
    refreshText();
    refreshFromChannel();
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
