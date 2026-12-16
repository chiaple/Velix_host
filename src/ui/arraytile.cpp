#include "ui/arraytile.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QPushButton>
#include <QLabel>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QSpinBox>
#include <QTimer>
#include <QToolTip>

#include <algorithm>
#include <cmath>
#include <limits>

#include "analysis/arraygrid.h"
#include <functional>

#include "data/channelstore.h"
#include "ui/screenstyle.h"

namespace {

QColor mix(const QColor &a, const QColor &b, double t)
{
    t = std::clamp(t, 0.0, 1.0);
    return QColor::fromRgbF(float(a.redF() + (b.redF() - a.redF()) * t), float(a.greenF() + (b.greenF() - a.greenF()) * t),
                            float(a.blueF() + (b.blueF() - a.blueF()) * t));
}

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

}  // namespace

class ArrayView : public QWidget
{
public:
    ArrayView(ChannelStore *store, QWidget *parent)
        : QWidget(parent)
        , m_store(store)
    {
        setMouseTracking(true);
        m_timer = new QTimer(this);
        m_timer->setInterval(50);
        connect(m_timer, &QTimer::timeout, this, [this] {
            if (!isVisible())
                return;
            // 画面那一刻的帧编号：暂停时新数据进来不变就不重画，往回翻看时跟着变
            const qint64 frames = m_store->totalFrames() - (lag ? lag() : 0);
            const quint64 rewrite = m_store->rewriteRevision();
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
    }

    int first = 0;
    int rows = 8;
    int columns = 8;
    bool autoRange = true;
    double minimum = 0.0;
    double maximum = 1.0;
    int thresholdPercent = 10;  // 偏差超过量程的百分之几算「不一样」
    int interpolation = 1;      // 插值细分：每格分成 n × n 小格显示(1 = 不插值，最多 4)
    QList<double> reference;    // 空 = 没有参考
    std::function<qsizetype()> lag;  // 最新的多少帧不算(暂停时跟示波器停在同一刻)，控件设

    int cellCount() const { return rows * columns; }

    QList<double> currentValues() const
    {
        QList<double> values(cellCount(), kNaN);
        for (int i = 0; i < cellCount(); ++i) {
            const int channel = first + i;
            if (channel < m_store->count()) {
                const float v = m_store->displayValue(channel, lag ? lag() : 0);
                values[i] = std::isfinite(v) ? double(v) : kNaN;
            }
        }
        return values;
    }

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
    // 两块格子(参考 / 实时)摆在哪：每次画的时候算好，悬停提示照着找格子
    struct Layout
    {
        QRectF reference;  // 没有参考时是空的
        QRectF live;
        double cellW = 0, cellH = 0, gap = 0;
    };
    Layout layout() const;
    void updateRange(const QList<double> &values);

    ChannelStore *m_store;
    QTimer *m_timer = nullptr;
    qint64 m_lastFrames = -1;
    quint64 m_lastRewrite = 0;
    bool m_rangeSettling = false;
    double m_low = 0.0, m_high = 1.0;
    bool m_rangeStarted = false;
};

ArrayView::Layout ArrayView::layout() const
{
    Layout l;
    const double top = reference.isEmpty() ? 0 : 18;  // 标题浮在图上，只为对照标签留一行
    const double bottom = height() - 20 - (reference.isEmpty() ? 0.0 : std::clamp(height() * 0.18, 18.0, 60.0) + 8);
    const double left = 0, right = width();
    const double panelGap = reference.isEmpty() ? 0.0 : 10.0;
    const double panelWidth = reference.isEmpty() ? right - left : (right - left - panelGap) / 2;
    if (bottom - top < 4 || panelWidth < 4)
        return l;
    l.cellW = panelWidth / columns;
    l.cellH = (bottom - top) / rows;
    l.gap = std::min(l.cellW, l.cellH) >= 7 ? 2.0 : std::min(l.cellW, l.cellH) >= 4 ? 1.0 : 0.0;
    if (reference.isEmpty()) {
        l.live = QRectF(left, top, panelWidth, bottom - top);
    } else {
        l.reference = QRectF(left, top, panelWidth, bottom - top);
        l.live = QRectF(left + panelWidth + panelGap, top, panelWidth, bottom - top);
    }
    return l;
}

// 自动量程：参考和实时一起算(两边同一把尺子才能比)，变大马上跟、变小慢慢收
void ArrayView::updateRange(const QList<double> &values)
{
    double low = std::numeric_limits<double>::max(), high = std::numeric_limits<double>::lowest();
    for (const QList<double> *list : {&values, static_cast<const QList<double> *>(&reference)}) {
        for (double v : *list) {
            if (std::isfinite(v)) {
                low = std::min(low, v);
                high = std::max(high, v);
            }
        }
    }
    if (low > high) {
        m_rangeSettling = false;
        return;
    }
    if (high - low < 1e-12)
        high = low + 1.0;
    if (!m_rangeStarted) {
        m_low = low;
        m_high = high;
        m_rangeStarted = true;
        m_rangeSettling = false;
        return;
    }
    const double nextLow = low < m_low ? low : m_low + (low - m_low) * 0.05;
    const double nextHigh = high > m_high ? high : m_high + (high - m_high) * 0.05;
    const double eps = 1e-4 * std::max(1.0, nextHigh - nextLow);
    m_rangeSettling = std::abs(nextLow - low) > eps || std::abs(nextHigh - high) > eps;
    m_low = nextLow;
    m_high = nextHigh;
}

void ArrayView::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    const ScreenStyle::Palette pal = ScreenStyle::palette(this);
    painter.fillRect(rect(), pal.background);

    const QList<double> values = currentValues();
    if (autoRange) {
        updateRange(values);
    } else {
        m_low = std::min(minimum, maximum);
        m_high = std::max(minimum, maximum);
        if (m_high - m_low < 1e-12)
            m_high = m_low + 1.0;
    }
    const double span = m_high - m_low;
    const double threshold = span * thresholdPercent / 100.0;
    const bool hasReference = !reference.isEmpty();
    const ArrayGrid::Comparison comparison =
        hasReference ? ArrayGrid::compare(values, reference, threshold) : ArrayGrid::Comparison{};

    const Layout l = layout();
    if (l.live.isEmpty())
        return;
    const QColor dark = mix(pal.background, pal.dim, 0.35);  // 最小值的格子
    QColor empty = pal.dim;
    empty.setAlphaF(0.10f);
    auto gray = [&](double v) { return mix(dark, pal.text, (v - m_low) / span * 0.92); };

    // 插值细分：两边都插成 (行·n) × (列·n) 的小格；跟参考比也按小格比，偏差大的地方是一团平滑的强调色。
    // 下面的偏差柱子、「几格超出」还是按实测的格子算
    const int factor = std::clamp(interpolation, 1, 4);
    const int fineRows = rows * factor, fineColumns = columns * factor;
    const double fineW = l.cellW / factor, fineH = l.cellH / factor;
    const double fineGap = factor == 1 ? l.gap : (std::min(fineW, fineH) >= 5 ? 1.0 : 0.0);
    const QList<double> fineLive = ArrayGrid::upsample(values, rows, columns, factor);
    const QList<double> fineReference = hasReference ? ArrayGrid::upsample(reference, rows, columns, factor) : QList<double>();

    auto drawPanel = [&](const QRectF &panel, const QList<double> &data, bool live, const QString &label) {
        painter.setFont(ScreenStyle::font(10, true));
        painter.setPen(pal.dim);
        if (hasReference)
            painter.drawText(QRectF(panel.left(), panel.top() - 16, panel.width(), 14), Qt::AlignRight | Qt::AlignVCenter,
                             factor > 1 ? tr("%1 · 插值 %2×%2").arg(label).arg(factor) : label);
        for (int r = 0; r < fineRows; ++r) {
            for (int c = 0; c < fineColumns; ++c) {
                const int i = r * fineColumns + c;
                const QRectF cell(panel.left() + c * fineW, panel.top() + r * fineH, fineW - fineGap, fineH - fineGap);
                const double v = data.value(i, kNaN);
                if (!std::isfinite(v)) {
                    painter.fillRect(cell, empty);
                    continue;
                }
                QColor color = gray(v);
                // 实时这边跟参考差得多的格子染成强调色，差得越多越粉
                if (live && hasReference) {
                    const double ref = fineReference.value(i, kNaN);
                    const double diff = std::isfinite(ref) ? std::abs(v - ref) : 0.0;
                    if (diff > threshold)
                        color = mix(color, pal.accent, 0.55 + 0.4 * std::min(1.0, diff / (threshold * 3)));
                }
                painter.fillRect(cell, color);
            }
        }
    };
    if (hasReference)
        drawPanel(l.reference, fineReference, false, tr("参考"));
    drawPanel(l.live, fineLive, true, tr("实时"));

    // 偏差柱子：每格一根(放不下时几格并一根取最大)，超过阈值的是强调色，几乎没差的是贴底的一道细线
    painter.setFont(ScreenStyle::font(10));
    QString caption;
    if (hasReference) {
        const QRectF bars(10, l.live.bottom() + 8, width() - 20, std::clamp(height() * 0.18, 18.0, 60.0));
        const int buckets = std::max(1, int(bars.width() / 7));
        const QList<double> merged = ArrayGrid::bucketMax(comparison.diffs, buckets);
        const double scale = std::max(comparison.maxDiff, threshold * 2);
        const double barPitch = bars.width() / merged.size();
        for (int b = 0; b < merged.size(); ++b) {
            const double d = merged[b];
            if (!std::isfinite(d))
                continue;
            const double h = std::max(2.0, d / scale * bars.height());
            const QRectF bar(bars.left() + b * barPitch, bars.bottom() - h, std::max(1.0, barPitch - 2), h);
            painter.fillRect(bar, d > threshold ? pal.accent : mix(pal.background, pal.dim, 0.9));
        }
        caption = tr("%1 格 · %2 格超出 %3% · 最大偏差 %4")
                      .arg(comparison.compared)
                      .arg(comparison.over)
                      .arg(thresholdPercent)
                      .arg(comparison.maxDiff, 0, 'g', 4);
    } else {
        caption = tr("%1×%2 · CH%3 ~ CH%4 · 右键「把现在的存为参考」可以跟参考比")
                      .arg(rows)
                      .arg(columns)
                      .arg(first)
                      .arg(first + cellCount() - 1);
    }
    painter.setPen(pal.dim);
    painter.drawText(QRectF(10, height() - 18, width() - 20, 16), Qt::AlignLeft | Qt::AlignVCenter,
                     QFontMetricsF(painter.font()).elidedText(caption, Qt::ElideRight, width() - 20));
}

// 悬停：哪一格、哪个通道、现在 / 参考 / 偏差
void ArrayView::mouseMoveEvent(QMouseEvent *event)
{
    const Layout l = layout();
    const QPointF pos = event->position();
    QRectF panel;
    if (l.live.contains(pos))
        panel = l.live;
    else if (l.reference.contains(pos))
        panel = l.reference;
    if (panel.isNull() || l.cellW <= 0 || l.cellH <= 0) {
        QToolTip::hideText();
        return QWidget::mouseMoveEvent(event);
    }
    const int c = std::clamp(int((pos.x() - panel.left()) / l.cellW), 0, columns - 1);
    const int r = std::clamp(int((pos.y() - panel.top()) / l.cellH), 0, rows - 1);
    const int i = r * columns + c;
    const int channel = first + i;
    const QString name = channel < m_store->count() ? m_store->channel(channel).name : QStringLiteral("CH%1").arg(channel);
    const double now = currentValues().value(i, kNaN);
    auto text = [](double v) { return std::isfinite(v) ? QString::number(v, 'g', 6) : QStringLiteral("—"); };
    QString tip = tr("第 %1 行第 %2 列 · %3\n实时 %4").arg(r + 1).arg(c + 1).arg(name, text(now));
    if (interpolation > 1)
        tip += tr("\n(插值显示：这里写的是这一格的实测值)");
    if (!reference.isEmpty()) {
        const double ref = reference.value(i, kNaN);
        tip += tr("\n参考 %1\n偏差 %2").arg(text(ref), text(std::isfinite(now) && std::isfinite(ref) ? now - ref : kNaN));
    }
    QToolTip::showText(event->globalPosition().toPoint(), tip, this);
    QWidget::mouseMoveEvent(event);
}

// ---------- 控件 ----------

ArrayTile::ArrayTile(const QString &title, ChannelStore *store, QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_view(new ArrayView(store, this))
{
    m_view->lag = [this] { return displayLag(); };
    enableSettings();
    setContent(m_view);
    // 刚放上来还没设置过：通道出来 / 换了时按名字认一次
    connect(store, &ChannelStore::channelsChanged, this, [this] {
        if (m_auto)
            autoDetect();
    });
    autoDetect();
}

bool ArrayTile::autoDetect()
{
    QStringList names;
    for (int i = 0; i < m_store->count(); ++i)
        names << m_store->channel(i).name;
    const ArrayGrid::Detected detected = ArrayGrid::detect(names);
    if (!detected.found)
        return false;
    if (detected.first != m_view->first || detected.rows != m_view->rows || detected.columns != m_view->columns) {
        m_view->first = detected.first;
        m_view->rows = detected.rows;
        m_view->columns = detected.columns;
        m_view->reference.clear();  // 格子换了，原来的参考对不上
        m_view->update();
    }
    return true;
}

void ArrayTile::fillContextMenu(QMenu *menu)
{
    menu->addAction(tr("将当前帧存为参考"), m_view, [this] {
        m_view->reference = m_view->currentValues();
        m_view->update();
    });
    QAction *clear = menu->addAction(tr("清除参考"), m_view, [this] {
        m_view->reference.clear();
        m_view->update();
    });
    clear->setEnabled(!m_view->reference.isEmpty());
}

void ArrayTile::channelRemoved(int index)
{
    m_view->first = afterRemoval(m_view->first, index, m_view->first);
}

void ArrayTile::channelInserted(int index)
{
    m_view->first = afterInsertion(m_view->first, index);
}

void ArrayTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("阵列图设置"));
    auto *first = new QComboBox(&dialog);
    const int count = qMax(m_store->count(), m_view->first + 1);
    for (int i = 0; i < count; ++i)
        first->addItem(QStringLiteral("%1  (CH%2)").arg(i < m_store->count() ? m_store->channel(i).name
                                                                             : QStringLiteral("CH%1").arg(i)).arg(i), i);
    first->setCurrentIndex(m_view->first);
    auto *rows = new QSpinBox(&dialog);
    auto *columns = new QSpinBox(&dialog);
    rows->setRange(1, 64);
    columns->setRange(1, 64);
    rows->setValue(m_view->rows);
    columns->setValue(m_view->columns);
    auto *autoRange = new QCheckBox(tr("自动量程"), &dialog);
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
    auto *interpolation = new QComboBox(&dialog);
    interpolation->addItem(tr("不插值"), 1);
    for (int n = 2; n <= 4; ++n)
        interpolation->addItem(tr("%1×%1(每格分成 %2 小格)").arg(n).arg(n * n), n);
    interpolation->setCurrentIndex(qMax(0, interpolation->findData(m_view->interpolation)));
    interpolation->setToolTip(tr("按相邻格子估出中间的值，显示成平滑的场(像红外热像仪)。估出来的不是实测值，"
                                 "偏差统计只按实测的格子算"));
    auto *threshold = new QSpinBox(&dialog);
    threshold->setRange(1, 100);
    threshold->setSuffix(QStringLiteral(" %"));
    threshold->setValue(m_view->thresholdPercent);
    threshold->setToolTip(tr("跟参考差多少算不一样：量程的百分之几"));

    // 「自动识别」：按通道名认出阵列，填进上面三项
    auto *detect = new QPushButton(tr("自动识别"), &dialog);
    detect->setToolTip(tr("按通道名认出阵列：T1-1 … T6-8(行-列)或 Z0 … Z63(编号)这种写法"));
    auto *detectNote = new QLabel(&dialog);
    detectNote->setProperty("role", "note");
    connect(detect, &QPushButton::clicked, &dialog, [this, detectNote, first, rows, columns] {
        QStringList names;
        for (int i = 0; i < m_store->count(); ++i)
            names << m_store->channel(i).name;
        const ArrayGrid::Detected detected = ArrayGrid::detect(names);
        if (!detected.found) {
            detectNote->setText(tr("没认出阵列：通道名要像 T1-1、T1-2 … 或 Z0、Z1 … 这样连着排"));
            return;
        }
        first->setCurrentIndex(qMax(0, first->findData(detected.first)));
        rows->setValue(detected.rows);
        columns->setValue(detected.columns);
        detectNote->setText(tr("认出 %1 行 × %2 列，从「%3」开始")
                                .arg(detected.rows)
                                .arg(detected.columns)
                                .arg(m_store->channel(detected.first).name));
    });
    auto *detectRow = new QHBoxLayout;
    detectRow->addWidget(detect);
    detectRow->addWidget(detectNote, 1);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *form = new QFormLayout(&dialog);
    form->addRow(QString(), detectRow);
    form->addRow(tr("起始通道"), first);
    form->addRow(tr("行数"), rows);
    form->addRow(tr("列数"), columns);
    form->addRow(QString(), autoRange);
    form->addRow(tr("最小"), minimum);
    form->addRow(tr("最大"), maximum);
    form->addRow(tr("插值"), interpolation);
    form->addRow(tr("偏差阈值"), threshold);
    form->addRow(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return;

    m_auto = false;  // 用户定过了，以后不再自动改
    const bool shapeChanged = rows->value() != m_view->rows || columns->value() != m_view->columns
                              || first->currentData().toInt() != m_view->first;
    m_view->first = first->currentData().toInt();
    m_view->rows = rows->value();
    m_view->columns = columns->value();
    m_view->autoRange = autoRange->isChecked();
    m_view->minimum = minimum->value();
    m_view->maximum = maximum->value();
    m_view->thresholdPercent = threshold->value();
    m_view->interpolation = interpolation->currentData().toInt();
    if (shapeChanged)
        m_view->reference.clear();  // 格子换了，原来的参考对不上
    m_view->update();
}

// 保存：{"first": 0, "rows": 8, "columns": 8, "autoRange": true, "min": 0, "max": 1, "threshold": 10, "interpolation": 1,
//        "reference": [0.1, null, ...](没有参考时不写；空值存成 null), "auto": true(还没手动设置过，自动识别)}
QJsonObject ArrayTile::saveSettings() const
{
    QJsonObject settings{{"first", m_view->first},         {"rows", m_view->rows},
                         {"columns", m_view->columns},     {"autoRange", m_view->autoRange},
                         {"min", m_view->minimum},         {"max", m_view->maximum},
                         {"threshold", m_view->thresholdPercent}, {"interpolation", m_view->interpolation}};
    if (m_auto)
        settings.insert("auto", true);  // 还没手动设置过：重启后通道出来时照样自动识别
    if (!m_view->reference.isEmpty()) {
        QJsonArray reference;
        for (double v : m_view->reference)
            reference.append(std::isfinite(v) ? QJsonValue(v) : QJsonValue());
        settings.insert("reference", reference);
    }
    return settings;
}

void ArrayTile::loadSettings(const QJsonObject &settings)
{
    // 模板、布局里写了起始通道就照它的；只有写了 "auto": true(没手动设置过)才继续自动识别
    m_auto = settings.value("auto").toBool(!settings.contains("first"));
    m_view->first = qMax(0, settings.value("first").toInt(0));
    m_view->rows = qBound(1, settings.value("rows").toInt(8), 64);
    m_view->columns = qBound(1, settings.value("columns").toInt(8), 64);
    m_view->autoRange = settings.value("autoRange").toBool(true);
    m_view->minimum = settings.value("min").toDouble(0.0);
    m_view->maximum = settings.value("max").toDouble(1.0);
    m_view->thresholdPercent = qBound(1, settings.value("threshold").toInt(10), 100);
    m_view->interpolation = qBound(1, settings.value("interpolation").toInt(1), 4);
    m_view->reference.clear();
    for (const QJsonValue &value : settings.value("reference").toArray())
        m_view->reference.append(value.isDouble() ? value.toDouble() : kNaN);
    m_view->update();
}
