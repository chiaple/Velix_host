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
    int columns = 0;  // 0 = 自动：按宽度能放几个正方形格子就分几格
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

    // 格子是正方形：行高先定(最高 22 像素)，「格数」是自动时按宽度能放几格就分几格
    const int n = int(shown.size());
    const double top = 30;  // 左上角是名字标签
    const double captionHeight = 18;
    const double rowPitch = std::clamp((height() - top - captionHeight) / n, 3.0, 22.0);
    const int textPx = std::clamp(int(rowPitch * 0.6), 8, 12);
    const QFont bold = ScreenStyle::font(textPx, true);
    const QFontMetricsF metrics(bold);
    double nameWidth = 0;
    for (int channel : shown)
        nameWidth = std::max(nameWidth, metrics.horizontalAdvance(m_store->channel(channel).name));
    nameWidth = std::min(nameWidth + 12, width() / 3.0);
    const double valueWidth = std::min(metrics.horizontalAdvance(QStringLiteral("-0000.0")) + 12, width() / 4.0);
    const double gridLeft = 10 + nameWidth;
    const double available = width() - 10 - valueWidth - gridLeft;
    const int bins = columns > 0 ? std::max(4, columns) : std::max(4, int(available / rowPitch));
    const double pitch = std::min(rowPitch, available / bins);  // 一格(连缝)多宽多高，保持正方形
    if (pitch < 2)
        return;
    const double gap = pitch >= 10 ? 3.0 : pitch >= 6 ? 2.0 : pitch >= 4 ? 1.0 : 0.0;
    const double gridRight = gridLeft + bins * pitch;

    // 每行按波形显示的那一段分格求平均
    const TimeWindow::Range range = m_window->currentRange();
    QList<Binning::Result> rows;
    float sharedLow = 0, sharedHigh = 0;
    bool sharedValid = false;
    for (int channel : shown) {
        rows.append(Binning::summarize(m_store->channel(channel).samples, range.first, range.count, bins));
        const Binning::Result &r = rows.last();
        if (!r.valid)
            continue;
        sharedLow = sharedValid ? std::min(sharedLow, r.minimum) : r.minimum;
        sharedHigh = sharedValid ? std::max(sharedHigh, r.maximum) : r.maximum;
        sharedValid = true;
    }

    // 颜色分档：小的是深浅几种灰，大的是粉(强调色)，最大的接近白。分档比连续渐变更像大屏上的格子
    const QColor levels[] = {mix(pal.background, pal.dim, 0.22), mix(pal.background, pal.dim, 0.45),
                             mix(pal.background, pal.dim, 0.8),  mix(pal.background, pal.accent, 0.5),
                             pal.accent,                         pal.text};
    auto levelOf = [](double t) {
        return t < 0.3 ? 0 : t < 0.5 ? 1 : t < 0.68 ? 2 : t < 0.82 ? 3 : t < 0.96 ? 4 : 5;
    };
    QColor empty = pal.dim;
    empty.setAlphaF(0.10f);
    const bool showText = rowPitch >= 8;
    for (int r = 0; r < n; ++r) {
        const Binning::Result &row = rows[r];
        const double y = top + r * rowPitch;
        const float lo = sharedRange ? sharedLow : row.minimum;
        const float hi = sharedRange ? sharedHigh : row.maximum;
        const float span = hi - lo;
        auto ratio = [&](float value) { return span > 1e-12 ? double(value - lo) / span : 0.5; };
        for (int c = 0; c < bins; ++c) {
            const QRectF cell(gridLeft + c * pitch, y + (rowPitch - pitch) / 2, pitch - gap, pitch - gap);
            const float value = row.means.value(c);
            painter.fillRect(cell, std::isfinite(value) ? levels[levelOf(ratio(value))] : empty);
        }
        if (!showText)
            continue;
        // 左边名字(粗体)，右边最新值：偏高(到了粉色那几档)时用强调色，像大屏上标出来要注意的那几行
        const ChannelStore::Channel &ch = m_store->channel(shown[r]);
        const QRectF line(0, y, width(), rowPitch);
        painter.setFont(bold);
        painter.setPen(pal.text);
        painter.drawText(QRectF(10, line.top(), nameWidth - 8, line.height()), Qt::AlignLeft | Qt::AlignVCenter,
                         metrics.elidedText(ch.name, Qt::ElideRight, nameWidth - 8));
        const float latest = m_store->latestValue(shown[r]);
        const bool high = std::isfinite(latest) && row.valid && levelOf(ratio(latest)) >= 3;
        painter.setPen(high ? pal.accent : pal.text);
        painter.drawText(QRectF(gridRight + 6, line.top(), width() - 10 - gridRight - 6, line.height()),
                         Qt::AlignLeft | Qt::AlignVCenter,
                         std::isfinite(latest) ? QString::number(latest, 'g', 5) : QStringLiteral("—"));
    }

    // 底下一行小字：几路、几格、量程方式
    painter.setFont(ScreenStyle::font(10));
    painter.setPen(pal.dim);
    painter.drawText(QRectF(10, top + n * rowPitch + 4, width() - 20, 14), Qt::AlignLeft | Qt::AlignVCenter,
                     tr("%1 路 · %2 格 · %3").arg(n).arg(bins).arg(sharedRange ? tr("同一量程") : tr("每行各自量程")));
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
    columns->setRange(3, 200);
    columns->setSpecialValueText(tr("自动"));  // 最小值 3 显示成「自动」
    columns->setValue(m_view->columns > 0 ? m_view->columns : 3);
    columns->setToolTip(tr("波形显示的那一段横着分成几格；「自动」按控件宽度放正方形格子"));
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
    m_view->columns = columns->value() <= 3 ? 0 : columns->value();
    m_view->sharedRange = shared->isChecked();
    m_view->update();
}

// 保存：{"channels": [0, 2], "columns": 0(自动) 或 4 ~ 200, "sharedRange": false}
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
    const int saved = settings.value("columns").toInt(0);
    m_view->columns = saved <= 0 ? 0 : qBound(4, saved, 200);
    m_view->sharedRange = settings.value("sharedRange").toBool(false);
    m_view->update();
}
