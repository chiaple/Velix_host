#include "ui/valuetile.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QSpinBox>
#include <QTimer>

#include <cmath>

#include "data/channelstore.h"

ValueTile::ValueTile(const QString &title, ChannelStore *store, QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_value(new QLabel(this))
    , m_unit(new QLabel(this))
{
    m_value->setProperty("role", "bigValue");
    m_value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_unit->setProperty("role", "unit");

    auto *content = new QWidget(this);
    auto *layout = new QHBoxLayout(content);
    layout->setContentsMargins(4, 0, 4, 0);  // 缩放把手平时藏着、移上来才浮在角上，不用另外留位置
    layout->setSpacing(6);
    layout->addWidget(m_value, 1);
    layout->addWidget(m_unit, 0, Qt::AlignBottom);

    enableSettings();
    setContent(content);

    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &ValueTile::refresh);
    timer->start(100);
    refresh();
}

void ValueTile::refresh()
{
    if (m_channel >= m_store->count() || m_store->channel(m_channel).samples.isEmpty()) {
        m_value->setText(QStringLiteral("—"));
        m_unit->clear();
        return;
    }

    const ChannelStore::Channel &channel = m_store->channel(m_channel);
    const float value = channel.samples.last();
    m_value->setText(std::isfinite(value) ? QString::number(value, 'f', m_decimals) : QStringLiteral("—"));
    m_unit->setText(channel.unit);
}

void ValueTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("数值显示设置"));

    // 列出现有通道；还没有数据时也能先按编号选好
    auto *channelBox = new QComboBox(&dialog);
    const int count = qMax(m_store->count(), m_channel + 1);
    for (int i = 0; i < count; ++i) {
        const QString name = i < m_store->count() ? m_store->channel(i).name : QStringLiteral("CH%1").arg(i);
        channelBox->addItem(QStringLiteral("%1  (CH%2)").arg(name).arg(i), i);
    }
    channelBox->setCurrentIndex(m_channel);

    auto *decimals = new QSpinBox(&dialog);
    decimals->setRange(0, 6);
    decimals->setValue(m_decimals);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("通道"), channelBox);
    form->addRow(tr("小数位数"), decimals);
    form->addRow(buttons);

    if (dialog.exec() != QDialog::Accepted)
        return;

    const int channel = channelBox->currentData().toInt();
    if (channel != m_channel && channel < m_store->count())
        setTitle(m_store->channel(channel).name);  // 换了通道，标题跟着换成通道名(之后还可以双击改)
    m_channel = channel;
    m_decimals = decimals->value();
    refresh();
}

// 保存：{"channel": 3, "decimals": 2}
QJsonObject ValueTile::saveSettings() const
{
    return {{"channel", m_channel}, {"decimals", m_decimals}};
}

void ValueTile::loadSettings(const QJsonObject &settings)
{
    m_channel = qMax(0, settings.value("channel").toInt());
    m_decimals = qBound(0, settings.value("decimals").toInt(3), 6);
    refresh();
}

// 删了 / 插了一个 function 通道：记着的编号跟着挪。正好删的是自己的通道时编号不动(这类控件总得指着一个通道)
void ValueTile::channelRemoved(int index)
{
    m_channel = afterRemoval(m_channel, index, m_channel);
    update();
}

void ValueTile::channelInserted(int index)
{
    m_channel = afterInsertion(m_channel, index);
    update();
}
