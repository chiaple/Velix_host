#include "ui/barstile.h"

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QJsonArray>
#include <QListWidget>
#include <QPainter>
#include <QSpinBox>
#include <QTimer>
#include <QMouseEvent>
#include <QToolTip>

#include <algorithm>
#include <cmath>

#include "analysis/binning.h"
#include "data/channelstore.h"
#include "data/timewindow.h"
#include "ui/channelchecklist.h"
#include "ui/screenstyle.h"

// 柱子本身：只管画，数据每次重画时现取
class BarsView : public QWidget
{
public:
    BarsView(ChannelStore *store, TimeWindow *window, QWidget *parent)
        : QWidget(parent)
        , m_store(store)
        , m_window(window)
    {
        setMouseTracking(true);
        m_timer = new QTimer(this);
        m_timer->setInterval(33);  // 约 30 次 / 秒：柱子跳动看得清，又不费电
        connect(m_timer, &QTimer::timeout, this, [this] {
            if (!isVisible())
                return;
            const qint64 frames = m_store->totalFrames();
            const quint64 rewrite = m_store->rewriteRevision();
            // 暂停时画面停在那一刻，新数据进来不用重画(翻看历史走 TimeWindow::changed)
            if (m_lastFrames >= 0 && m_window->isPaused() && rewrite == m_lastRewrite && !m_rangeSettling)
                return;
            if (frames == m_lastFrames && rewrite == m_lastRewrite && !m_rangeSettling)
                return;
            m_lastFrames = frames;
            m_lastRewrite = rewrite;
            update();
        });
        connect(m_store, &ChannelStore::channelsChanged, this, [this] {
            m_lastFrames = -1;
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
    bool autoRange = true;
    double minimum = 0.0;
    double maximum = 1.0;
    int decimals = 2;
    bool segmented = true;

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
    void updateRange(const QList<int> &shown);

    ChannelStore *m_store;
    TimeWindow *m_window;
    QTimer *m_timer = nullptr;
    qint64 m_lastFrames = -1;
    quint64 m_lastRewrite = 0;
    bool m_rangeSettling = false;
    double m_low = 0.0;   // 自动量程现在用的上下限(平滑过的)
    double m_high = 1.0;
    bool m_rangeStarted = false;
};

// 自动量程：看波形显示的那一段，包含 0(柱子从 0 往上 / 往下长)。变大马上跟，变小每次收一点，柱子不会忽大忽小
void BarsView::updateRange(const QList<int> &shown)
{
    const TimeWindow::Range range = m_window->currentRange();
    double low = 0.0, high = 0.0;
    bool any = false;
    for (int channel : shown) {
        const Binning::Result r = Binning::summarize(m_store->channel(channel).samples, range.first, range.count, 1, 2048);
        if (!r.valid)
            continue;
        low = std::min(low, double(r.minimum));
        high = std::max(high, double(r.maximum));
        any = true;
    }
    if (!any) {
        m_rangeSettling = false;
        return;
    }
    if (high - low < 1e-9)
        high = low + 1.0;
    // 上下各留一点空，最高的柱子不顶到头
    const double pad = (high - low) * 0.08;
    high = high > 0 ? high + pad : high;
    low = low < 0 ? low - pad : low;
    if (!m_rangeStarted) {
        m_low = low;
        m_high = high;
        m_rangeStarted = true;
        m_rangeSettling = false;
        return;
    }
    const double nextHigh = high > m_high ? high : m_high + (high - m_high) * 0.04;
    const double nextLow = low < m_low ? low : m_low + (low - m_low) * 0.04;
    const double eps = 1e-4 * std::max(1.0, nextHigh - nextLow);
    m_rangeSettling = std::abs(nextHigh - high) > eps || std::abs(nextLow - low) > eps;
    m_high = nextHigh;
    m_low = nextLow;
}

void BarsView::paintEvent(QPaintEvent *)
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

    if (autoRange) {
        updateRange(shown);
    } else {
        m_low = std::min(minimum, maximum);
        m_high = std::max(minimum, maximum);
        if (m_high - m_low < 1e-12)
            m_high = m_low + 1.0;
    }

    // 数值贴着柱端显示；密集时文字改由悬停提示，不预留整行空白。
    const int valuePx = std::clamp(height() / 14, 10, 16);
    const int namePx = std::clamp(height() / 18, 9, 12);
    const QFont valueFont = ScreenStyle::font(valuePx, true);
    const QFont nameFont = ScreenStyle::font(namePx);
    const double column = double(width()) / shown.size();
    const bool showNames = column >= 28;
    const double top = 0;
    const double bottom = height() - (showNames ? namePx * 1.4 + 4 : 1);
    const double left = 0, right = width();
    if (bottom - top < 10)
        return;

    const double span = m_high - m_low;
    auto yOf = [&](double v) { return bottom - (std::clamp(v, m_low, m_high) - m_low) / span * (bottom - top); };
    const double zeroY = yOf(std::clamp(0.0, m_low, m_high));

    const int n = int(shown.size());
    const double barWidth = std::max(1.0, column - std::clamp(column * 0.12, 1.0, 6.0));
    constexpr double kSegment = 4.0, kGap = 2.0;

    // 0 那条基线
    painter.fillRect(QRectF(left, zeroY, right - left, 1), pal.line);

    for (int i = 0; i < n; ++i) {
        const ChannelStore::Channel &ch = m_store->channel(shown[i]);
        const double cx = left + column * (i + 0.5);
        const QRectF track(cx - barWidth / 2, top, barWidth, bottom - top);
        const float value = m_store->displayValue(shown[i], m_window->displayLag());
        const bool valid = std::isfinite(value);
        QColor color = ch.color.isValid() ? ch.color : pal.accent;

        if (segmented) {
            // 一格一格：先画整条暗格当底，再把有值的那段点亮，离 0 最远的一格更亮
            QColor empty = pal.dim;
            empty.setAlphaF(0.18);
            for (double y = bottom - kSegment; y >= top - 0.5; y -= kSegment + kGap)
                painter.fillRect(QRectF(track.left(), y, track.width(), kSegment), empty);
            if (valid) {
                const double valueY = yOf(value);
                const double from = std::min(zeroY, valueY), to = std::max(zeroY, valueY);
                QRectF last;
                for (double y = bottom - kSegment; y >= top - 0.5; y -= kSegment + kGap) {
                    const double mid = y + kSegment / 2;
                    if (mid < from || mid > to)
                        continue;
                    const QRectF cell(track.left(), y, track.width(), kSegment);
                    painter.fillRect(cell, color);
                    if (last.isNull() || (valueY < zeroY ? y < last.top() : y > last.top()))
                        last = cell;
                }
                if (!last.isNull())
                    painter.fillRect(last, color.lighter(150));
            }
        } else if (valid) {
            const double valueY = yOf(value);
            painter.fillRect(QRectF(track.left(), std::min(zeroY, valueY), track.width(), std::abs(zeroY - valueY)), color);
        }

        // 数值写在柱子上面一行，名字写在下面
        const QRectF cell(left + column * i, 0, column, height());
        painter.setFont(valueFont);
        painter.setPen(pal.text);
        const QString text = valid ? QString::number(value, 'f', decimals) : QStringLiteral("—");
        if (column >= QFontMetricsF(valueFont).horizontalAdvance(QStringLiteral("000")) + 4) {
            const double labelHeight = valuePx * 1.4;
            const double y = std::clamp(valid ? yOf(value) - labelHeight : top, top, std::max(top, bottom - labelHeight));
            const QRectF label(cell.left(), y, cell.width(), labelHeight);
            QColor backing = pal.background; backing.setAlphaF(0.8);
            painter.fillRect(label, backing);
            painter.drawText(label, Qt::AlignCenter,
                QFontMetricsF(valueFont).elidedText(text, Qt::ElideRight, cell.width() - 4));
        }
        if (showNames) {
            painter.setFont(nameFont);
            painter.setPen(pal.dim);
            painter.drawText(QRectF(cell.left(), bottom + 2, cell.width(), namePx * 1.4), Qt::AlignHCenter | Qt::AlignTop,
                             QFontMetricsF(nameFont).elidedText(ch.name, Qt::ElideRight, cell.width() - 4));
        }
    }
}

void BarsView::mouseMoveEvent(QMouseEvent *event)
{
    const auto shown = ChannelCheckList::resolve(m_store, channels);
    if (shown.isEmpty() || width() <= 0) return;
    const int index = std::clamp(int(event->position().x() * shown.size() / width()), 0, int(shown.size()) - 1);
    const auto &channel = m_store->channel(shown[index]);
    QToolTip::showText(event->globalPosition().toPoint(),
        QStringLiteral("%1 · CH%2\n%3 %4").arg(channel.name).arg(shown[index])
            .arg(m_store->displayValue(shown[index], m_window->displayLag()), 0, 'g', 6).arg(channel.unit), this);
}

// ---------- 控件 ----------

BarsTile::BarsTile(const QString &title, ChannelStore *store, TimeWindow *window, QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_view(new BarsView(store, window, this))
{
    enableSettings();
    setContent(m_view);
}

void BarsTile::channelRemoved(int index)
{
    ChannelCheckList::channelRemoved(m_view->channels, index);
    m_view->update();
}

void BarsTile::channelInserted(int index)
{
    ChannelCheckList::channelInserted(m_view->channels, index);
    m_view->update();
}

void BarsTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("柱状图设置"));
    QListWidget *list = ChannelCheckList::create(m_store, m_view->channels, &dialog);
    list->setToolTip(tr("一个都不勾 = 显示全部通道"));
    auto *autoRange = new QCheckBox(tr("自动量程(按示波器当前窗口)"), &dialog);
    autoRange->setChecked(m_view->autoRange);
    auto *minimum = new QDoubleSpinBox(&dialog);
    auto *maximum = new QDoubleSpinBox(&dialog);
    for (QDoubleSpinBox *box : {minimum, maximum}) {
        box->setRange(-1e9, 1e9);
        box->setDecimals(3);
    }
    minimum->setValue(m_view->minimum);
    maximum->setValue(m_view->maximum);
    auto syncRange = [=] {
        minimum->setEnabled(!autoRange->isChecked());
        maximum->setEnabled(!autoRange->isChecked());
    };
    connect(autoRange, &QCheckBox::toggled, &dialog, syncRange);
    syncRange();
    auto *decimals = new QSpinBox(&dialog);
    decimals->setRange(0, 6);
    decimals->setValue(m_view->decimals);
    auto *segmented = new QCheckBox(tr("分格显示(电平表样式)"), &dialog);
    segmented->setChecked(m_view->segmented);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("通道"), list);
    form->addRow(QString(), autoRange);
    form->addRow(tr("最小"), minimum);
    form->addRow(tr("最大"), maximum);
    form->addRow(tr("小数位数"), decimals);
    form->addRow(QString(), segmented);
    form->addRow(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return;

    m_view->channels = ChannelCheckList::checked(list);
    m_view->autoRange = autoRange->isChecked();
    m_view->minimum = minimum->value();
    m_view->maximum = maximum->value();
    m_view->decimals = decimals->value();
    m_view->segmented = segmented->isChecked();
    m_view->update();
}

// 保存：{"channels": [0, 2], "autoRange": true, "min": 0, "max": 1, "decimals": 2, "segmented": true}
QJsonObject BarsTile::saveSettings() const
{
    QJsonArray channels;
    for (int channel : m_view->channels)
        channels.append(channel);
    return {{"channels", channels},     {"autoRange", m_view->autoRange}, {"min", m_view->minimum},
            {"max", m_view->maximum},   {"decimals", m_view->decimals},   {"segmented", m_view->segmented}};
}

void BarsTile::loadSettings(const QJsonObject &settings)
{
    m_view->channels.clear();
    for (const QJsonValue &value : settings.value("channels").toArray())
        m_view->channels.append(value.toInt());
    m_view->autoRange = settings.value("autoRange").toBool(true);
    m_view->minimum = settings.value("min").toDouble(0.0);
    m_view->maximum = settings.value("max").toDouble(1.0);
    m_view->decimals = qBound(0, settings.value("decimals").toInt(2), 6);
    m_view->segmented = settings.value("segmented").toBool(true);
    m_view->update();
}
