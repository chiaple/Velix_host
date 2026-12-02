#include "ui/statictile.h"

#include <QCheckBox>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHelpEvent>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QRegularExpression>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#include <cmath>

#include "data/channelstore.h"
#include "ui/helptext.h"
#include "ui/theme.h"

namespace {

QColor color(const char *key) { return Theme::color(QString::fromLatin1(key)); }

QColor mix(const QColor &a, const QColor &b, double t)
{
    t = qBound(0.0, t, 1.0);
    return QColor::fromRgbF(float(a.redF() + (b.redF() - a.redF()) * t), float(a.greenF() + (b.greenF() - a.greenF()) * t),
                            float(a.blueF() + (b.blueF() - a.blueF()) * t));
}

QString ageText(qint64 updatedMs)
{
    const qint64 seconds = (QDateTime::currentMSecsSinceEpoch() - updatedMs) / 1000;
    if (seconds < 1)
        return StaticTile::tr("刚刚");
    if (seconds < 60)
        return StaticTile::tr("%1 秒前").arg(seconds);
    if (seconds < 3600)
        return StaticTile::tr("%1 分钟前").arg(seconds / 60);
    return StaticTile::tr("%1 小时前").arg(seconds / 3600);
}

constexpr qint64 kFlashMs = 1500;  // 值变了，边框亮这么久慢慢褪掉

} // namespace

// 只管画：一格一格排开，宽度够就多排几列
class StaticView : public QWidget
{
public:
    explicit StaticView(StaticTile *tile) : QWidget(tile), m_tile(tile) { setMouseTracking(true); }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const QList<int> shown = m_tile->shownChannels();
        if (shown.isEmpty()) {
            painter.setPen(color("mutedText"));
            painter.drawText(rect().adjusted(8, 8, -8, -8), Qt::AlignCenter | Qt::TextWordWrap,
                             m_tile->m_store->staticChannelCount() == 0
                                 ? StaticTile::tr("还没有静态通道\n下位机发一行「#VAL 名字=值」就会出现在这里")
                                 : StaticTile::tr("选的静态通道还没出现"));
            return;
        }
        const int gap = 6;
        const int columns = qBound(1, width() / 140, int(shown.size()));
        const int rows = int((shown.size() + columns - 1) / columns);
        const double cellW = (width() - gap * (columns + 1)) / double(columns);
        const double cellH = qMax(36.0, (height() - gap * (rows + 1)) / double(rows));
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        m_cells.clear();
        for (int i = 0; i < shown.size(); ++i) {
            const ChannelStore::Channel &channel = m_tile->m_store->channel(shown.at(i));
            const QRectF cell(gap + (i % columns) * (cellW + gap), gap + (i / columns) * (cellH + gap), cellW, cellH);
            m_cells.append({cell.toRect(), shown.at(i)});
            // 边框：值刚变过就是强调色，慢慢褪回普通边框
            const double flash = channel.changedMs > 0 ? 1.0 - double(now - channel.changedMs) / double(kFlashMs) : 0.0;
            painter.setPen(QPen(flash > 0 ? mix(color("cardBorder"), color("accent"), flash) : color("cardBorder"),
                                flash > 0 ? 2.0 : 1.0));
            painter.setBrush(color("inputBg"));
            painter.drawRoundedRect(cell.adjusted(0.5, 0.5, -0.5, -0.5), 8, 8);

            const QRectF inner = cell.adjusted(10, 6, -10, -6);
            QFont small = font();
            small.setPixelSize(qBound(10, int(cellH * 0.2), 13));
            painter.setFont(small);
            const QFontMetricsF smallMetrics(small);
            painter.setPen(color("mutedText"));
            const QString age = channel.stale ? StaticTile::tr("上次的值") : channel.updatedMs > 0 ? ageText(channel.updatedMs) : QString();
            const double ageWidth = smallMetrics.horizontalAdvance(age);
            painter.drawText(QRectF(inner.left(), inner.top(), inner.width() - ageWidth - 6, smallMetrics.height()),
                             Qt::AlignLeft | Qt::AlignVCenter,
                             smallMetrics.elidedText(channel.name, Qt::ElideRight, inner.width() - ageWidth - 6));
            painter.drawText(QRectF(inner.left(), inner.top(), inner.width(), smallMetrics.height()),
                             Qt::AlignRight | Qt::AlignVCenter, age);

            QFont big = font();
            big.setPixelSize(qBound(14, int(cellH * 0.42), 40));
            big.setBold(true);
            const QString value = m_tile->valueText(channel.name, channel.heldValue);
            const QRectF valueRect(inner.left(), inner.top() + smallMetrics.height(), inner.width(),
                                   inner.height() - smallMetrics.height());
            QFontMetricsF bigMetrics(big);
            const double unitWidth = channel.unit.isEmpty() ? 0.0 : smallMetrics.horizontalAdvance(channel.unit) + 6;
            while (big.pixelSize() > 10 && bigMetrics.horizontalAdvance(value) > valueRect.width() - unitWidth) {
                big.setPixelSize(big.pixelSize() - 1);
                bigMetrics = QFontMetricsF(big);
            }
            painter.setFont(big);
            painter.setPen(channel.stale ? color("disabledText") : color("text"));
            const double valueWidth = bigMetrics.horizontalAdvance(value);
            painter.drawText(QRectF(valueRect.left(), valueRect.top(), valueWidth + 1, valueRect.height()),
                             Qt::AlignLeft | Qt::AlignVCenter, value);
            if (!channel.unit.isEmpty()) {
                painter.setFont(small);
                painter.setPen(color("mutedText"));
                painter.drawText(QRectF(valueRect.left() + valueWidth + 6, valueRect.top(), unitWidth, valueRect.height()),
                                 Qt::AlignLeft | Qt::AlignVCenter, channel.unit);
            }
        }
    }

    bool event(QEvent *event) override
    {
        if (event->type() == QEvent::ToolTip) {
            const QPoint pos = static_cast<QHelpEvent *>(event)->pos();
            for (const auto &[rect, index] : std::as_const(m_cells)) {
                if (!rect.contains(pos) || index >= m_tile->m_store->count())
                    continue;
                const ChannelStore::Channel &channel = m_tile->m_store->channel(index);
                setToolTip(StaticTile::tr("%1 = %2 %3\n%4")
                               .arg(channel.name)
                               .arg(double(channel.heldValue), 0, 'g', 10)
                               .arg(channel.unit,
                                    channel.stale ? StaticTile::tr("上次连接时的值，设备这次还没发")
                                    : channel.updatedMs > 0
                                        ? StaticTile::tr("%1更新").arg(QDateTime::fromMSecsSinceEpoch(channel.updatedMs).toString(QStringLiteral("HH:mm:ss ")))
                                        : QString()));
                return QWidget::event(event);
            }
            setToolTip(QString());
        }
        return QWidget::event(event);
    }

private:
    StaticTile *m_tile;
    QList<std::pair<QRect, int>> m_cells;
};

StaticTile::StaticTile(const QString &title, ChannelStore *store, QWidget *parent)
    : Tile(title, parent), m_store(store), m_view(new StaticView(this))
{
    auto *content = new QWidget(this);
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(4, 16, 4, 4);
    layout->addWidget(m_view);
    enableSettings();
    setContent(content);
    // 每 0.2 秒检查一次：边框闪烁期间流畅褪色，平时只在「几秒前」跳秒或数据更新时重画
    m_timer = new QTimer(this);
    m_timer->setInterval(200);
    connect(m_timer, &QTimer::timeout, this, &StaticTile::refresh);
    connect(m_store, &ChannelStore::channelsChanged, this, [this] {
        m_lastUpdatedMs = -1;
        if (isVisible())
            m_view->update();
    });
}

void StaticTile::showEvent(QShowEvent *event)
{
    Tile::showEvent(event);
    m_lastUpdatedMs = -1;
    m_timer->start();
    m_view->update();
}

void StaticTile::hideEvent(QHideEvent *event)
{
    m_timer->stop();
    Tile::hideEvent(event);
}

void StaticTile::refresh()
{
    if (!isVisible())
        return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    qint64 newestUpdate = 0;
    bool flashing = false;
    for (int index : shownChannels()) {
        const ChannelStore::Channel &channel = m_store->channel(index);
        newestUpdate = qMax(newestUpdate, channel.updatedMs);
        if (channel.changedMs > 0 && now - channel.changedMs <= kFlashMs + 200)
            flashing = true;
    }
    const qint64 second = now / 1000;
    const bool ageTick = newestUpdate > 0 && second != m_lastSecond;
    if (!flashing && newestUpdate == m_lastUpdatedMs && !ageTick)
        return;
    m_lastSecond = second;
    m_lastUpdatedMs = newestUpdate;
    m_view->update();
}

void StaticTile::setChannels(const QStringList &channels)
{
    m_channels = channels;
    m_lastUpdatedMs = -1;
    m_view->update();
}

void StaticTile::setValueLabels(const QString &channel, const QString &labels)
{
    if (labels.trimmed().isEmpty())
        m_labels.remove(channel);
    else
        m_labels.insert(channel, labels.trimmed());
}

QString StaticTile::valueText(const QString &channel, float value) const
{
    if (!std::isfinite(value))
        return QStringLiteral("—");
    const QString labels = m_labels.value(channel);
    if (!labels.isEmpty()) {
        static const QRegularExpression separator(QStringLiteral("[,，;；\\n]"));
        const long long key = std::llround(double(value));
        for (const QString &item : labels.split(separator, Qt::SkipEmptyParts)) {
            const qsizetype equal = item.indexOf(QLatin1Char('='));
            if (equal <= 0)
                continue;
            bool ok = false;
            const QString number = item.left(equal).trimmed();
            const long long k = number.startsWith(QLatin1String("0x"), Qt::CaseInsensitive) ? number.mid(2).toLongLong(&ok, 16)
                                                                                            : number.toLongLong(&ok);
            if (ok && k == key)
                return item.mid(equal + 1).trimmed();
        }
    }
    return m_decimals >= 0 ? QString::number(double(value), 'f', m_decimals) : QString::number(double(value), 'g', 6);
}

QList<int> StaticTile::shownChannels() const
{
    QList<int> shown;
    if (m_channels.isEmpty()) {
        for (int i = 0; i < m_store->count(); ++i) {
            if (m_store->channel(i).staticChannel)
                shown.append(i);
        }
        return shown;
    }
    for (const QString &name : m_channels) {
        for (int i = 0; i < m_store->count(); ++i) {
            const ChannelStore::Channel &channel = m_store->channel(i);
            if (channel.staticChannel && (channel.name == name || channel.deviceName == name)) {
                shown.append(i);
                break;
            }
        }
    }
    return shown;
}

// {"channels": ["模式", "故障码"], "labels": {"模式": "0=停机, 1=运行"}, "decimals": -1}
QJsonObject StaticTile::saveSettings() const
{
    QJsonObject labels;
    for (auto it = m_labels.cbegin(); it != m_labels.cend(); ++it)
        labels.insert(it.key(), it.value());
    return {{"channels", QJsonArray::fromStringList(m_channels)}, {"labels", labels}, {"decimals", m_decimals}};
}

void StaticTile::loadSettings(const QJsonObject &settings)
{
    m_channels.clear();
    for (const QJsonValue &value : settings.value("channels").toArray())
        m_channels.append(value.toString());
    m_labels.clear();
    const QJsonObject labels = settings.value("labels").toObject();
    for (auto it = labels.constBegin(); it != labels.constEnd(); ++it)
        m_labels.insert(it.key(), it.value().toString());
    m_decimals = qBound(-1, settings.value("decimals").toInt(-1), 6);
    update();
}

void StaticTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("静态通道设置"));
    auto *note = new QLabel(tr("下位机发「#VAL 名字=值」的静态通道。勾「全部」时新出现的也自动列出来；"
                               "「显示成」里写「0=停机, 1=运行」把数换成文字(按四舍五入后的整数，0x 十六进制也行)"),
                            &dialog);
    note->setProperty("role", "note");
    note->setWordWrap(true);
    HelpText::attach(note);
    auto *all = new QCheckBox(tr("全部静态通道"), &dialog);
    all->setChecked(m_channels.isEmpty());
    auto *list = new QListWidget(&dialog);
    QStringList names;
    for (int i = 0; i < m_store->count(); ++i) {
        if (m_store->channel(i).staticChannel)
            names << m_store->channel(i).name;
    }
    for (const QString &name : std::as_const(m_channels)) {
        if (!names.contains(name))
            names << name;  // 选过、现在还没出现的也留着
    }
    QHash<QString, QLineEdit *> labelEdits;
    auto *labelsForm = new QFormLayout;
    for (const QString &name : std::as_const(names)) {
        auto *item = new QListWidgetItem(name, list);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(m_channels.contains(name) ? Qt::Checked : Qt::Unchecked);
        auto *edit = new QLineEdit(m_labels.value(name), &dialog);
        edit->setPlaceholderText(tr("比如 0=停机, 1=运行"));
        labelsForm->addRow(name, edit);
        labelEdits.insert(name, edit);
    }
    list->setEnabled(!all->isChecked());
    connect(all, &QCheckBox::toggled, list, [list](bool on) { list->setEnabled(!on); });
    auto *decimals = new QSpinBox(&dialog);
    decimals->setRange(-1, 6);
    decimals->setSpecialValueText(tr("自动"));
    decimals->setValue(m_decimals);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Ok)->setProperty("role", "primary");
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *form = new QFormLayout(&dialog);
    form->addRow(note);
    form->addRow(all);
    form->addRow(tr("筛选通道"), list);
    if (!names.isEmpty())
        form->addRow(tr("显示格式"), new QWidget(&dialog));
    form->addRow(labelsForm);
    form->addRow(tr("小数位数"), decimals);
    form->addRow(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return;
    QStringList chosen;
    if (!all->isChecked()) {
        for (int i = 0; i < list->count(); ++i) {
            if (list->item(i)->checkState() == Qt::Checked)
                chosen << list->item(i)->text();
        }
    }
    for (auto it = labelEdits.cbegin(); it != labelEdits.cend(); ++it)
        setValueLabels(it.key(), it.value()->text());
    m_decimals = decimals->value();
    setChannels(chosen);
}
