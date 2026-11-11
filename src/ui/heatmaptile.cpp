#include "ui/heatmaptile.h"

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QJsonArray>
#include <QListWidget>
#include <QPainter>
#include <QSpinBox>
#include <QTimer>

#include <algorithm>
#include <cmath>

#include "analysis/binning.h"
#include "data/channelstore.h"
#include "data/timewindow.h"
#include "ui/channelchecklist.h"
#include "ui/screenstyle.h"

namespace {

QColor mix(const QColor &a, const QColor &b, double t)
{
    t = std::clamp(t, 0.0, 1.0);
    return QColor::fromRgbF(float(a.redF() + (b.redF() - a.redF()) * t), float(a.greenF() + (b.greenF() - a.greenF()) * t),
                            float(a.blueF() + (b.blueF() - a.blueF()) * t));
}

}  // namespace

class HeatmapView : public QWidget
{
public:
    HeatmapView(ChannelStore *store, TimeWindow *window, QWidget *parent)
        : QWidget(parent)
        , m_store(store)
        , m_window(window)
    {
        auto *timer = new QTimer(this);
        connect(timer, &QTimer::timeout, this, [this] {
            if (isVisible())
                update();
        });
        timer->start(50);  // 20 次 / 秒，格子变色看得清
    }

    QList<int> channels;  // 空 = 全部
    int columns = 48;
    bool sharedRange = false;

protected:
    void paintEvent(QPaintEvent *) override;

private:
    ChannelStore *m_store;
    TimeWindow *m_window;
};

void HeatmapView::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    const ScreenStyle::Palette pal = ScreenStyle::palette(this);
    painter.fillRect(rect(), pal.background);

    const QList<int> shown = ChannelCheckList::resolve(m_store, channels);
    if (shown.isEmpty()) {
        painter.setPen(pal.dim);
        painter.setFont(ScreenStyle::font(11));
        painter.drawText(rect(), Qt::AlignCenter, tr("还没有通道\n连接后自动显示，右键「设置…」选通道"));
        return;
    }

    // 每行一组格子：按波形显示的那一段分格求平均
    const TimeWindow::Range range = m_window->currentRange();
    QList<Binning::Result> rows;
    float sharedLow = 0, sharedHigh = 0;
    bool sharedValid = false;
    for (int channel : shown) {
        rows.append(Binning::summarize(m_store->channel(channel).samples, range.first, range.count, columns));
        const Binning::Result &r = rows.last();
        if (!r.valid)
            continue;
        sharedLow = sharedValid ? std::min(sharedLow, r.minimum) : r.minimum;
        sharedHigh = sharedValid ? std::max(sharedHigh, r.maximum) : r.maximum;
        sharedValid = true;
    }

    // 左边通道名、右边最新值，宽度按字算(最多占三分之一)
    const int n = int(shown.size());
    const double top = 26;  // 左上角是名字标签
    const double rowHeight = std::max(4.0, (height() - top - 18) / n);
    const int textPx = std::clamp(int(rowHeight * 0.62), 8, 12);
    const QFont font = ScreenStyle::font(textPx);
    const QFont bold = ScreenStyle::font(textPx, true);
    const QFontMetricsF metrics(font);
    double nameWidth = 0;
    for (int channel : shown)
        nameWidth = std::max(nameWidth, metrics.horizontalAdvance(m_store->channel(channel).name));
    nameWidth = std::min(nameWidth + 12, width() / 3.0);
    const double valueWidth = std::min(QFontMetricsF(bold).horizontalAdvance(QStringLiteral("-0000.00")) + 10, width() / 4.0);
    const double gridLeft = 10 + nameWidth;
    const double gridRight = width() - 10 - valueWidth;
    if (gridRight - gridLeft < columns)
        return;
    const double cellWidth = (gridRight - gridLeft) / columns;
    const double gap = cellWidth > 6 && rowHeight > 6 ? 1.0 : 0.0;

    QColor low = pal.dim;
    low = mix(pal.background, low, 0.35);  // 最小值的格子：比底色亮一点点，空格子能分出来
    const bool showText = rowHeight >= 8;
    for (int r = 0; r < n; ++r) {
        const Binning::Result &row = rows[r];
        const double y = top + r * rowHeight;
        const float lo = sharedRange ? sharedLow : row.minimum;
        const float hi = sharedRange ? sharedHigh : row.maximum;
        const float span = hi - lo;
        for (int c = 0; c < columns; ++c) {
            const QRectF cell(gridLeft + c * cellWidth, y, cellWidth - gap, rowHeight - gap);
            const float value = row.means.value(c);
            if (!std::isfinite(value)) {
                QColor empty = pal.dim;
                empty.setAlphaF(0.12);
                painter.fillRect(cell, empty);
                continue;
            }
            // 暗 → 强调色 → 白：中间一段是强调色，最大的接近白
            const double t = span > 1e-12 ? (value - lo) / span : 0.5;
            painter.fillRect(cell, t < 0.6 ? mix(low, pal.accent, t / 0.6) : mix(pal.accent, pal.text, (t - 0.6) / 0.4));
        }
        if (!showText)
            continue;
        const ChannelStore::Channel &ch = m_store->channel(shown[r]);
        painter.setFont(font);
        painter.setPen(pal.dim);
        painter.drawText(QRectF(10, y, nameWidth - 8, rowHeight), Qt::AlignLeft | Qt::AlignVCenter,
                         metrics.elidedText(ch.name, Qt::ElideRight, nameWidth - 8));
        const float latest = m_store->latestValue(shown[r]);
        painter.setFont(bold);
        painter.setPen(pal.text);
        painter.drawText(QRectF(gridRight + 6, y, valueWidth - 6, rowHeight), Qt::AlignRight | Qt::AlignVCenter,
                         std::isfinite(latest) ? QString::number(latest, 'g', 5) : QStringLiteral("—"));
    }

    // 底下一行小字：格数、量程方式
    painter.setFont(ScreenStyle::font(9));
    painter.setPen(pal.dim);
    painter.drawText(QRectF(10, height() - 16, width() - 20, 14), Qt::AlignLeft | Qt::AlignVCenter,
                     tr("%1 路 · %2 格 · %3").arg(n).arg(columns).arg(sharedRange ? tr("同一量程") : tr("每行各自量程")));
}

// ---------- 控件 ----------

HeatmapTile::HeatmapTile(const QString &title, ChannelStore *store, TimeWindow *window, QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_view(new HeatmapView(store, window, this))
{
    enableSettings();
    setContent(m_view);
    m_view->setToolTip(tr("每行一个通道，横着是波形显示的那一段，颜色越亮值越大。右键「设置…」选通道、格数"));
}

void HeatmapTile::channelRemoved(int index)
{
    ChannelCheckList::channelRemoved(m_view->channels, index);
    m_view->update();
}

void HeatmapTile::channelInserted(int index)
{
    ChannelCheckList::channelInserted(m_view->channels, index);
    m_view->update();
}

void HeatmapTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("热力图设置"));
    QListWidget *list = ChannelCheckList::create(m_store, m_view->channels, &dialog);
    list->setToolTip(tr("一个都不勾 = 显示全部通道"));
    auto *columns = new QSpinBox(&dialog);
    columns->setRange(4, 200);
    columns->setValue(m_view->columns);
    columns->setToolTip(tr("波形显示的那一段横着分成几格"));
    auto *shared = new QCheckBox(tr("所有行用同一个量程(几路之间比大小)"), &dialog);
    shared->setChecked(m_view->sharedRange);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("通道"), list);
    form->addRow(tr("格数"), columns);
    form->addRow(QString(), shared);
    form->addRow(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return;

    m_view->channels = ChannelCheckList::checked(list);
    m_view->columns = columns->value();
    m_view->sharedRange = shared->isChecked();
    m_view->update();
}

// 保存：{"channels": [0, 2], "columns": 48, "sharedRange": false}
QJsonObject HeatmapTile::saveSettings() const
{
    QJsonArray channels;
    for (int channel : m_view->channels)
        channels.append(channel);
    return {{"channels", channels}, {"columns", m_view->columns}, {"sharedRange", m_view->sharedRange}};
}

void HeatmapTile::loadSettings(const QJsonObject &settings)
{
    m_view->channels.clear();
    for (const QJsonValue &value : settings.value("channels").toArray())
        m_view->channels.append(value.toInt());
    m_view->columns = qBound(4, settings.value("columns").toInt(48), 200);
    m_view->sharedRange = settings.value("sharedRange").toBool(false);
    m_view->update();
}
