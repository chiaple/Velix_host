#include "ui/heatmaptile.h"

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QListWidget>
#include <QPainter>
#include <QSpinBox>
#include <QTimer>
#include <QMouseEvent>
#include <QToolTip>

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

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
        setMouseTracking(true);
        m_timer = new QTimer(this);
        m_timer->setInterval(50);  // 20 次 / 秒，格子变色看得清
        connect(m_timer, &QTimer::timeout, this, [this] {
            if (!isVisible())
                return;
            const qint64 frames = m_store->totalFrames();
            const quint64 rewrite = m_store->rewriteRevision();
            if (m_lastFrames >= 0 && m_window->isPaused() && rewrite == m_lastRewrite)
                return;
            if (frames == m_lastFrames && rewrite == m_lastRewrite)
                return;
            m_lastFrames = frames;
            m_lastRewrite = rewrite;
            update();
        });
        connect(m_store, &ChannelStore::channelsChanged, this, [this] {
            m_lastFrames = -1;
            m_binCache.clear();
            if (isVisible())
                update();
        });
        connect(m_window, &TimeWindow::changed, this, [this] {
            m_lastFrames = -1;
            if (isVisible())
                update();
        });
    }

    QList<int> channels;  // 空 = 全部
    int columns = 0;  // 0 = 自动：按可用空间分格
    bool sharedRange = false;

protected:
    void showEvent(QShowEvent *event) override
    {
        QWidget::showEvent(event);
        m_lastFrames = -1;
        m_timer->start();
        update();
    }
    void hideEvent(QHideEvent *event) override
    {
        m_timer->stop();
        QWidget::hideEvent(event);
    }
    void paintEvent(QPaintEvent *) override;
    void mouseMoveEvent(QMouseEvent *event) override;

private:
    struct BinCacheKey
    {
        qint64 totalFrames = 0;
        quint64 rewriteRevision = 0;
        qsizetype rangeFirst = 0;
        qsizetype rangeCount = 0;
        int bins = 0;
        quint64 sampleRev = 0;

        bool operator==(const BinCacheKey &o) const
        {
            return totalFrames == o.totalFrames && rewriteRevision == o.rewriteRevision
                   && rangeFirst == o.rangeFirst && rangeCount == o.rangeCount
                   && bins == o.bins && sampleRev == o.sampleRev;
        }
    };
    struct BinCacheEntry
    {
        BinCacheKey key;
        Binning::Result result;
    };

    ChannelStore *m_store;
    TimeWindow *m_window;
    QTimer *m_timer = nullptr;
    qint64 m_lastFrames = -1;
    quint64 m_lastRewrite = 0;
    QHash<int, BinCacheEntry> m_binCache;
    std::vector<Binning::Result> m_rows;
    std::array<std::vector<QRectF>, 7> m_rectBuckets;
    QImage m_gridImage;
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
        painter.drawText(rect(), Qt::AlignCenter, tr("尚无通道\n连接后自动显示，可右键「设置…」选择通道"));
        return;
    }

    // 行高和列宽独立分配，数据区随控件铺满；行太密时把文字移到悬停提示。
    const int n = int(shown.size());
    const double top = 0;
    const double captionHeight = 18;
    const double rowPitch = std::max(0.0, (height() - captionHeight) / n);
    const bool showText = rowPitch >= 12 && width() >= 240;
    const int textPx = std::clamp(int(rowPitch * 0.6), 9, 12);
    const QFont bold = ScreenStyle::font(textPx, true);
    const QFontMetricsF metrics(bold);
    double nameWidth = 0;
    if (showText) {
        for (int channel : shown)
            nameWidth = std::max(nameWidth, metrics.horizontalAdvance(m_store->channel(channel).name));
        nameWidth = std::min(nameWidth + 8, width() * 0.2);
    }
    const double valueWidth = showText ? std::min(metrics.horizontalAdvance(QStringLiteral("-0000.0")) + 8, width() * 0.16) : 0;
    const double gridLeft = nameWidth;
    const double available = width() - valueWidth - gridLeft;
    const int bins = columns > 0 ? std::max(4, columns)
        : std::clamp(int(available / std::clamp(rowPitch, 4.0, 16.0)), 4, 200);
    const double pitch = available / bins;
    if (pitch <= 0 || rowPitch <= 0) return;
    const double gap = std::min(pitch, rowPitch) >= 10 ? 2.0 : std::min(pitch, rowPitch) >= 4 ? 1.0 : 0.0;
    const double gridRight = gridLeft + bins * pitch;

    // 每行按波形显示的那一段分格求平均（按版本缓存 Binning::Result）
    const TimeWindow::Range range = m_window->currentRange();
    const qint64 totalFrames = m_store->totalFrames();
    const quint64 rewriteRev = m_store->rewriteRevision();
    m_rows.resize(size_t(n));
    float sharedLow = 0, sharedHigh = 0;
    bool sharedValid = false;
    for (int rowIdx = 0; rowIdx < n; ++rowIdx) {
        const int channel = shown[rowIdx];
        const auto &samples = m_store->channel(channel).samples;
        const BinCacheKey key{totalFrames, rewriteRev, range.first, range.count, bins,
                              samples.rangeRevision(range.first, range.count)};
        auto it = m_binCache.find(channel);
        if (it == m_binCache.end() || !(it->key == key)) {
            Binning::Result res = Binning::summarize(samples, range.first, range.count, bins);
            it = m_binCache.insert(channel, BinCacheEntry{key, std::move(res)});
        }
        const Binning::Result &r = m_rows[size_t(rowIdx)] = it->result;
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

    if (gap == 0.0) {
        if (m_gridImage.isNull() || m_gridImage.width() != bins || m_gridImage.height() != n
            || m_gridImage.format() != QImage::Format_ARGB32_Premultiplied) {
            m_gridImage = QImage(bins, n, QImage::Format_ARGB32_Premultiplied);
        }
        std::array<QRgb, 7> lut{};
        for (int i = 0; i < 6; ++i)
            lut[size_t(i)] = qPremultiply(levels[i].rgba());
        lut[6] = qPremultiply(empty.rgba());
        for (int r = 0; r < n; ++r) {
            const Binning::Result &row = m_rows[size_t(r)];
            const float lo = sharedRange ? sharedLow : row.minimum;
            const float hi = sharedRange ? sharedHigh : row.maximum;
            const float span = hi - lo;
            const double invSpan = span > 1e-12f ? 1.0 / double(span) : 0.0;
            auto *line = reinterpret_cast<QRgb *>(m_gridImage.scanLine(r));
            for (int c = 0; c < bins; ++c) {
                const float value = row.means.value(c);
                const int bucket = std::isfinite(value)
                    ? levelOf(span > 1e-12f ? double(value - lo) * invSpan : 0.5)
                    : 6;
                line[c] = lut[size_t(bucket)];
            }
        }
        painter.drawImage(QRectF(gridLeft, top, gridRight - gridLeft, n * rowPitch), m_gridImage);
    } else {
        for (auto &bucket : m_rectBuckets)
            bucket.clear();
        const double cellW = pitch - gap;
        const double cellH = rowPitch - gap;
        for (int r = 0; r < n; ++r) {
            const Binning::Result &row = m_rows[size_t(r)];
            const double y = top + r * rowPitch;
            const float lo = sharedRange ? sharedLow : row.minimum;
            const float hi = sharedRange ? sharedHigh : row.maximum;
            const float span = hi - lo;
            const double invSpan = span > 1e-12f ? 1.0 / double(span) : 0.0;
            for (int c = 0; c < bins; ++c) {
                const float value = row.means.value(c);
                const int bucket = std::isfinite(value)
                    ? levelOf(span > 1e-12f ? double(value - lo) * invSpan : 0.5)
                    : 6;
                m_rectBuckets[size_t(bucket)].emplace_back(gridLeft + c * pitch, y, cellW, cellH);
            }
        }
        painter.setPen(Qt::NoPen);
        for (int b = 0; b < 7; ++b) {
            const auto &rects = m_rectBuckets[size_t(b)];
            if (rects.empty())
                continue;
            painter.setBrush(b < 6 ? levels[b] : empty);
            painter.drawRects(rects.data(), int(rects.size()));
        }
    }

    for (int r = 0; r < n; ++r) {
        if (!showText)
            break;
        const Binning::Result &row = m_rows[size_t(r)];
        const double y = top + r * rowPitch;
        const float lo = sharedRange ? sharedLow : row.minimum;
        const float hi = sharedRange ? sharedHigh : row.maximum;
        const float span = hi - lo;
        auto ratio = [&](float value) { return span > 1e-12 ? double(value - lo) / span : 0.5; };
        // 左边名字(粗体)，右边最新值：偏高(到了粉色那几档)时用强调色，像大屏上标出来要注意的那几行
        const ChannelStore::Channel &ch = m_store->channel(shown[r]);
        const QRectF line(0, y, width(), rowPitch);
        painter.setFont(bold);
        painter.setPen(pal.text);
        painter.drawText(QRectF(4, line.top(), std::max(0.0, nameWidth - 8), line.height()), Qt::AlignLeft | Qt::AlignVCenter,
                         metrics.elidedText(ch.name, Qt::ElideRight, nameWidth - 8));
        const float latest = m_store->displayValue(shown[r], m_window->displayLag());
        const bool high = std::isfinite(latest) && row.valid && levelOf(ratio(latest)) >= 3;
        painter.setPen(high ? pal.accent : pal.text);
        painter.drawText(QRectF(gridRight + 4, line.top(), std::max(0.0, width() - gridRight - 4), line.height()),
                         Qt::AlignLeft | Qt::AlignVCenter,
                         std::isfinite(latest) ? QString::number(latest, 'g', 5) : QStringLiteral("—"));
    }

    // 底下一行小字：几路、几格、量程方式
    painter.setFont(ScreenStyle::font(10));
    painter.setPen(pal.dim);
    painter.drawText(QRectF(4, height() - captionHeight, width() - 8, captionHeight), Qt::AlignLeft | Qt::AlignVCenter,
                     tr("%1 路 · %2 格 · %3").arg(n).arg(bins).arg(sharedRange ? tr("同一量程") : tr("每行各自量程")));
}

void HeatmapView::mouseMoveEvent(QMouseEvent *event)
{
    const auto shown = ChannelCheckList::resolve(m_store, channels);
    const double gridHeight = height() - 18.0;
    if (shown.isEmpty() || event->position().y() < 0 || event->position().y() >= gridHeight) {
        QToolTip::hideText(); return;
    }
    const int row = std::clamp(int(event->position().y() * shown.size() / gridHeight), 0, int(shown.size()) - 1);
    const auto &channel = m_store->channel(shown[row]);
    QToolTip::showText(event->globalPosition().toPoint(),
        QStringLiteral("%1 · CH%2\n%3 %4").arg(channel.name).arg(shown[row])
            .arg(m_store->displayValue(shown[row], m_window->displayLag()), 0, 'g', 6).arg(channel.unit), this);
}

// ---------- 控件 ----------

HeatmapTile::HeatmapTile(const QString &title, ChannelStore *store, TimeWindow *window, QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_view(new HeatmapView(store, window, this))
{
    enableSettings();
    setContent(m_view);
    m_view->setToolTip(tr("每行一个通道，横着是示波器显示的那一段，颜色越亮值越大。可右键「设置…」选择通道、格数"));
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
    columns->setToolTip(tr("示波器显示的那一段横着分成几格；「自动」根据控件宽度和通道数分格，格子铺满绘图区"));
    auto *shared = new QCheckBox(tr("所有行共用同一量程"), &dialog);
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
