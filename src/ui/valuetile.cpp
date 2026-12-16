#include "ui/valuetile.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QResizeEvent>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#include <cmath>

#include "data/channelstore.h"

ValueTile::ValueTile(const QString &title, ChannelStore *store, QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_content(new QWidget(this))
    , m_value(new QLabel(m_content))
    , m_unit(new QLabel(m_content))
{
    m_value->setProperty("role", "bigValue");
    m_value->setAlignment(Qt::AlignCenter);
    m_value->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_unit->setProperty("role", "unit");
    m_unit->setVisible(false);

    auto *row = new QHBoxLayout();
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(6);
    row->addStretch(1);
    row->addWidget(m_value, 0, Qt::AlignBottom);
    row->addWidget(m_unit, 0, Qt::AlignBottom);
    row->addStretch(1);

    auto *outer = new QVBoxLayout(m_content);
    outer->setContentsMargins(6, 16, 6, 4);
    outer->addStretch(1);
    outer->addLayout(row);
    outer->addStretch(1);

    enableSettings();
    setContent(m_content);

    m_timer = new QTimer(this);
    m_timer->setInterval(100);
    connect(m_timer, &QTimer::timeout, this, &ValueTile::refresh);
    refresh();
}

void ValueTile::showEvent(QShowEvent *event)
{
    Tile::showEvent(event);
    refresh();
    if (m_timer)
        m_timer->start();
}

void ValueTile::hideEvent(QHideEvent *event)
{
    if (m_timer)
        m_timer->stop();
    Tile::hideEvent(event);
}

void ValueTile::resizeEvent(QResizeEvent *event)
{
    Tile::resizeEvent(event);
    updateFontSize();
}

void ValueTile::titleSizeChanged(const QSize &size)
{
    m_titleHeight = size.height();
    if (auto *outer = qobject_cast<QVBoxLayout *>(m_content->layout()))
        outer->setContentsMargins(6, qMax(16, m_titleHeight + 4), 6, 4);
    updateFontSize();
}

void ValueTile::updateFontSize()
{
    const QSize box = m_content->size().isEmpty() ? size() : m_content->size();
    const int availW = qMax(60, box.width() - 16);
    const int availH = qMax(24, box.height() - qMax(16, m_titleHeight + 4) - 8);
    int px = qBound(18, int(availH * 0.56), 48);

    QFont valFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    valFont.setWeight(QFont::DemiBold);
    const QString unitText = m_unit->isVisible() ? m_unit->text() : QString();
    const QString valText = m_value->text();

    while (px > 18) {
        valFont.setPixelSize(px);
        QFont unitFont = font();
        unitFont.setPixelSize(qMax(12, qRound(px * 0.45)));
        const int w = QFontMetrics(valFont).horizontalAdvance(valText)
                      + (unitText.isEmpty() ? 0 : 6 + QFontMetrics(unitFont).horizontalAdvance(unitText));
        if (w <= availW)
            break;
        px -= 2;
    }

    valFont.setPixelSize(px);
    m_value->setFont(valFont);

    QFont unitFont = font();
    unitFont.setPixelSize(qMax(12, qRound(px * 0.45)));
    m_unit->setFont(unitFont);
    m_unit->setContentsMargins(0, 0, 0, qMax(1, px / 12));
}

void ValueTile::refresh()
{
    if (m_channel >= m_store->count() || m_store->channel(m_channel).samples.isEmpty()) {
        m_value->setText(QStringLiteral("—"));
        m_unit->clear();
        m_unit->setVisible(false);
        updateFontSize();
        return;
    }

    const ChannelStore::Channel &channel = m_store->channel(m_channel);
    const float value = m_store->displayValue(m_channel, displayLag(), 1);
    m_value->setText(std::isfinite(value) ? QString::number(value, 'f', m_decimals) : QStringLiteral("—"));
    m_unit->setText(channel.unit);
    m_unit->setVisible(!channel.unit.isEmpty());
    updateFontSize();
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
