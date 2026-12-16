#include "ui/indicatortile.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

#include <cmath>

#include "automation/automationstore.h"
#include "data/channelstore.h"
#include "ui/theme.h"
#include "ui/helptext.h"

IndicatorTile::IndicatorTile(const QString &title, ChannelStore *channels,
                             Automation::AutomationStore *automation, QWidget *parent)
    : Tile(title, parent), m_channels(channels), m_automation(automation), m_label(new QLabel(this))
{
    m_label->setProperty("role", "enumText");
    m_label->setAlignment(Qt::AlignCenter);
    auto *content = new QWidget(this);
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(5, 16, 5, 4);
    layout->addWidget(m_label);
    enableSettings();
    setContent(content);
    m_timer = new QTimer(this);
    m_timer->setInterval(100);
    connect(m_timer, &QTimer::timeout, this, &IndicatorTile::refresh);
    refresh();
}

void IndicatorTile::showEvent(QShowEvent *event)
{
    Tile::showEvent(event);
    refresh();
    if (m_timer)
        m_timer->start();
}

void IndicatorTile::hideEvent(QHideEvent *event)
{
    if (m_timer)
        m_timer->stop();
    Tile::hideEvent(event);
}

void IndicatorTile::refresh()
{
    double value = 0;
    bool valid = false;
    if (!m_variable.isEmpty() && m_automation && m_automation->variables().contains(m_variable)) {
        value = m_automation->variables().value(m_variable).toDouble(&valid);
    } else if (!m_channel.isEmpty()) {
        for (int i = 0; i < m_channels->count(); ++i) {
            const auto &channel = m_channels->channel(i);
            if (channel.name != m_channel) continue;
            if (isTimeFrozen()) {  // 示波器暂停：停在同一刻(扫描缓存留着，继续后接着用)
                value = m_channels->displayValue(i, displayLag());
                valid = std::isfinite(value);
                break;
            }
            const qint64 total = m_channels->totalFrames();
            const qint64 oldest = total - m_channels->bufferedFrames();
            if (i != m_scannedIndex || total < m_scannedTotal) {
                m_scannedIndex = i;
                m_scannedTotal = oldest;
                m_hasValue = false;
            }
            for (qint64 frame = total - 1; frame >= qMax(oldest, m_scannedTotal); --frame) {
                const double sample = m_channels->valueAt(i, frame);
                if (std::isfinite(sample)) {
                    m_lastValue = sample;
                    m_hasValue = true;
                    break;
                }
            }
            m_scannedTotal = total;
            value = m_lastValue;
            valid = m_hasValue;
            break;
        }
    }
    valid = valid && std::isfinite(value);
    const bool ascending = m_danger >= m_warning;
    const QString state = !valid ? QString() :
        ((ascending ? value >= m_danger : value <= m_danger) ? QStringLiteral("danger") :
         (ascending ? value >= m_warning : value <= m_warning) ? QStringLiteral("warning") : QStringLiteral("success"));
    m_label->setText(!valid ? tr("无数据") : state == QLatin1String("danger") ? tr("● 故障")
                     : state == QLatin1String("warning") ? tr("● 警告") : tr("● 正常"));
    m_label->setToolTip(valid ? QString::number(value, 'g', 8) : tr("没有有效数值"));
    if (m_label->property("state").toString() != state) {
        m_label->setProperty("state", state);
        Theme::repolish(m_label);
    }
}

void IndicatorTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("状态灯设置"));
    auto *form = new QFormLayout(&dialog);
    auto *source = new QComboBox(&dialog);
    source->addItem(tr("通道"));
    source->addItem(tr("共享变量"));
    source->setCurrentIndex(m_variable.isEmpty() ? 0 : 1);
    auto *channel = new QComboBox(&dialog);
    for (int i = 0; i < m_channels->count(); ++i)
        channel->addItem(m_channels->channel(i).name);
    if (!m_channel.isEmpty() && channel->findText(m_channel) < 0) channel->addItem(m_channel);
    channel->setCurrentText(m_channel);
    auto *variable = new QComboBox(&dialog);
    if (m_automation) {
        for (auto it = m_automation->variables().cbegin(); it != m_automation->variables().cend(); ++it)
            variable->addItem(it.key());
    }
    if (!m_variable.isEmpty() && variable->findText(m_variable) < 0) variable->addItem(m_variable);
    variable->setCurrentText(m_variable);
    auto number = [&dialog](double value) {
        auto *box = new QDoubleSpinBox(&dialog);
        box->setRange(-1e12, 1e12);
        box->setDecimals(6);
        box->setValue(value);
        return box;
    };
    auto *warning = number(m_warning);
    auto *danger = number(m_danger);
    auto *note = new QLabel(tr("故障阈值大于警告阈值时监测上限；小于时监测下限。"), &dialog);
    note->setWordWrap(true);
    HelpText::attach(note);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Save)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    form->addRow(tr("数据来源"), source);
    form->addRow(tr("通道"), channel);
    form->addRow(tr("变量"), variable);
    form->addRow(tr("警告阈值"), warning);
    form->addRow(tr("故障阈值"), danger);
    form->addRow(note);
    form->addRow(buttons);
    auto refreshSource = [=] {
        form->setRowVisible(channel, source->currentIndex() == 0);
        form->setRowVisible(variable, source->currentIndex() == 1);
        buttons->button(QDialogButtonBox::Save)->setEnabled(source->currentIndex() == 0
            ? !channel->currentText().isEmpty() : !variable->currentText().isEmpty());
    };
    connect(source, &QComboBox::currentIndexChanged, &dialog, refreshSource);
    connect(channel, &QComboBox::currentIndexChanged, &dialog, refreshSource);
    connect(variable, &QComboBox::currentIndexChanged, &dialog, refreshSource);
    refreshSource();
    if (dialog.exec() != QDialog::Accepted) return;
    m_channel = source->currentIndex() == 0 ? channel->currentText() : QString();
    m_variable = source->currentIndex() == 1 ? variable->currentText() : QString();
    if (m_automation && !m_variable.isEmpty())
        m_automation->share(m_variable);  // 绑定了就是共享的：流程改了它，灯跟着变
    m_warning = warning->value();
    m_danger = danger->value();
    m_scannedIndex = -1;
    refresh();
}

QJsonObject IndicatorTile::saveSettings() const
{
    return {{"channel", m_channel}, {"variable", m_variable}, {"warning", m_warning}, {"danger", m_danger}};
}

void IndicatorTile::loadSettings(const QJsonObject &settings)
{
    m_channel = settings.value("channel").toString();
    m_variable = settings.value("variable").toString();
    m_warning = settings.value("warning").toDouble(70);
    m_danger = settings.value("danger").toDouble(90);
    m_scannedIndex = -1;
    refresh();
}
