#include "ui/gaugetile.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>

#include <cmath>

#include "data/channelstore.h"
#include "ui/gaugearc.h"
#include "ui/plotstyle.h"
#include "ui/theme.h"

namespace {

// 表盘从左下(225°)顺时针转到右下(-45°)，一共 270°。Qt 的角度 0° 在 3 点钟方向、逆时针为正
constexpr double kStartDeg = 225.0;
constexpr double kSweepDeg = 270.0;

// 颜色从当前外观里现取(见 Theme::color)，切换白天 / 夜间后下次重画就变
QColor trackColor() { return Theme::color(QStringLiteral("border")); }            // 没填到的圆弧
QColor tickColor() { return Theme::color(QStringLiteral("strongBorder")); }       // 小刻度
QColor tickMajorColor() { return Theme::color(QStringLiteral("disabledText")); }  // 主刻度
QColor textColor() { return Theme::color(QStringLiteral("text")); }
QColor dangerColor() { return Theme::color(QStringLiteral("danger")); }  // 警戒区
QColor accentColor() { return Theme::color(QStringLiteral("accent")); }  // 通道还没有颜色时用

} // namespace

// 表盘本身：只管画，数据由 GaugeTile 定时塞进来
class GaugeView : public QWidget
{
public:
    explicit GaugeView(QWidget *parent = nullptr)
        : QWidget(parent)
    {
    }

    // 量程和警戒值(设置里改)
    double minimum = -1.0;
    double maximum = 1.0;
    bool warnEnabled = false;
    double warn = 0.8;
    int decimals = 3;
    int channel = 0;

    // 现在显示的内容(每次刷新更新)
    bool hasValue = false;
    GaugeArc arc;
    QElapsedTimer clock;
    double value = 0.0;
    QString name;
    QString unit;
    QColor color = accentColor();

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);

        // 正方形表盘尽量占满控件：只留 4 像素。高度乘 1.12，控件扁一点时圆弧也能画大些
        const double side = qMin<double>(width(), height() * 1.12) - 8.0;
        if (side < 40)
            return;
        const double radius = side / 2.0;

        // 刻度数字太小会挤成一团：小控件不写一圈数字，只在圆弧两头写最小值 / 最大值(见第 4 步)
        const bool showLabels = side >= 170;

        const double ring = qMax(3.0, side * 0.018);  // 圆弧粗细：细一点，像仪器的表盘
        // 没有一圈数字要放时，圆弧不用在外面留出那一圈，可以再大一圈，方块里就少空一块
        const double arcRadius = radius * (showLabels ? 0.72 : 0.82);
        // 270° 的圆弧上面比下面高出 (1 - 0.707) 个半径，圆心往下挪一半，上下留白才均匀
        const QPointF center(width() / 2.0, height() / 2.0 + arcRadius * 0.146);
        const QRectF arcRect(center.x() - arcRadius, center.y() - arcRadius, 2 * arcRadius, 2 * arcRadius);

        // 数值 → 角度(0 在起点，1 在终点)
        const double span = maximum - minimum;
        auto fraction = [&](double v) { return span > 0 ? qBound(0.0, (v - minimum) / span, 1.0) : 0.0; };
        // 表盘上某个比例处的方向。屏幕的 y 轴朝下，所以 sin 取负
        auto direction = [&](double f) {
            const double angle = qDegreesToRadians(kStartDeg - f * kSweepDeg);
            return QPointF(std::cos(angle), -std::sin(angle));
        };
        // Qt 画弧的角度单位是 1/16 度，顺时针画是负的
        auto drawArc = [&](double from, double to, const QColor &c, double width) {
            painter.setPen(QPen(c, width, Qt::SolidLine, Qt::FlatCap));
            painter.drawArc(arcRect, int((kStartDeg - from * kSweepDeg) * 16), int(-(to - from) * kSweepDeg * 16));
        };

        // 1. 底下灰色的整圈；警戒区在圆弧外侧贴一条细红线
        drawArc(0, 1, trackColor(), ring);
        const bool warnShown = warnEnabled && span > 0 && warn < maximum;
        if (warnShown) {
            const double outer = arcRadius + ring * 1.2;
            painter.setPen(QPen(dangerColor(), ring * 0.8, Qt::SolidLine, Qt::FlatCap));
            painter.drawArc(QRectF(center.x() - outer, center.y() - outer, 2 * outer, 2 * outer),
                            int((kStartDeg - fraction(warn) * kSweepDeg) * 16),
                            int(-(1 - fraction(warn)) * kSweepDeg * 16));
        }

        // 2. 从最小值填到现在的值，两头是圆头
        const bool alarm = hasValue && warnEnabled && value >= warn;
        const QColor fill = alarm ? dangerColor() : color;
        if (hasValue) {
            const double f = arc.position();
            if (f > 0.001) {
                painter.setPen(QPen(fill, ring, Qt::SolidLine, Qt::RoundCap));
                painter.drawArc(arcRect, int(kStartDeg * 16), int(-f * kSweepDeg * 16));
            }
        }

        // 3. 刻度：主刻度(1、2、5 × 10ⁿ 这种好看的间隔，大概 5 格)带数字，中间各 4 条小刻度
        if (span > 0) {
            const double step = PlotStyle::niceStep(span, 5);
            const double minor = step / 5;
            QFont font = painter.font();
            font.setPixelSize(qMax(9, int(side * 0.042)));
            painter.setFont(font);
            const QFontMetricsF tickMetrics(font);
            const double tickInner = arcRadius + ring * 2.0;  // 刻度从圆弧外侧往外画
            const double majorLength = qMax(5.0, side * 0.032);
            const double minorLength = majorLength * 0.55;
            const double labelRadius = tickInner + majorLength + tickMetrics.height() * 0.75;
            const double first = std::ceil(minimum / minor - 1e-6) * minor;
            for (int i = 0;; ++i) {
                const double v = first + i * minor;
                if (v > maximum + minor * 1e-6)
                    break;
                const bool major = std::abs(std::remainder(v, step)) < minor * 1e-3;
                const QPointF dir = direction(fraction(v));
                const bool danger = warnShown && v >= warn - minor * 1e-6;
                painter.setPen(QPen(danger ? dangerColor() : (major ? tickMajorColor() : tickColor()), major ? 1.2 : 1.0));
                painter.drawLine(center + dir * tickInner, center + dir * (tickInner + (major ? majorLength : minorLength)));
                if (!major || !showLabels)
                    continue;
                painter.setPen(danger ? dangerColor() : PlotStyle::axisText());
                const QString label = QString::number(std::abs(v) < minor * 1e-3 ? 0.0 : v, 'g', 4);
                // 数字框以刻度外侧为中心；贴到控件边上时往里挪一点，别被切掉
                const double textWidth = tickMetrics.horizontalAdvance(label);
                QRectF box(center + dir * labelRadius - QPointF(textWidth / 2.0, tickMetrics.height() / 2.0),
                           QSizeF(textWidth, tickMetrics.height()));
                box.moveLeft(qBound(0.0, box.left(), width() - box.width()));
                box.moveTop(qBound(0.0, box.top(), height() - box.height()));
                painter.drawText(box, Qt::AlignCenter, label);
            }
        }

        // 4. 小控件：没有一圈刻度数字，就在圆弧两头写最小值、最大值 —— 左下、右下这两个角本来空着，
        //    正好用上；看一眼也知道现在这个数在量程里的位置
        if (!showLabels && span > 0) {
            QFont endFont = painter.font();
            endFont.setPixelSize(qMax(9, int(arcRadius * 0.17)));
            painter.setFont(endFont);
            const QFontMetricsF metrics(endFont);
            const double endX = arcRadius * 0.707;  // 圆弧两个端点在横向上的偏移
            const double endY = center.y() + endX;  // 竖向也是 0.707 个半径，在圆心下面
            // 两个端点下面各写一个数，宽度最多到中间，不会挤在一起，也不会被控件边缘切掉
            const double labelWidth = qMax(10.0, 2 * endX - 8.0);
            const double textTop = qMin(endY + ring * 0.8 + metrics.height() * 0.2,
                                        height() - metrics.height() - 1.0);
            const QString minText = metrics.elidedText(QString::number(minimum, 'g', 4), Qt::ElideRight, labelWidth);
            const QString maxText = metrics.elidedText(QString::number(maximum, 'g', 4), Qt::ElideRight, labelWidth);
            painter.setPen(PlotStyle::axisText());
            painter.drawText(QRectF(center.x() - endX - labelWidth / 2, textTop, labelWidth, metrics.height()),
                             Qt::AlignCenter, minText);
            // 最大值一定落在警戒区里(警戒值比最大值小)，跟着刻度一起标红
            painter.setPen(warnShown ? dangerColor() : PlotStyle::axisText());
            painter.drawText(QRectF(center.x() + endX - labelWidth / 2, textTop, labelWidth, metrics.height()),
                             Qt::AlignCenter, maxText);
        }

        // 5. 中间：数值(细一点的大字)，下面一行是通道名和单位
        const QString text = hasValue && std::isfinite(value) ? QString::number(value, 'f', decimals) : QStringLiteral("—");
        const double maxTextWidth = 2 * arcRadius - ring * 2.0 - 6.0;  // 圆弧内圈能放字的宽度

        QFont valueFont = painter.font();
        valueFont.setWeight(QFont::Light);
        double valueSize = qMax(12.0, arcRadius * 0.37);
        valueFont.setPixelSize(int(valueSize));
        // 数值很长(比如 -12345.678)时按宽度缩小字号，别顶到圆弧上
        QFontMetricsF valueMetrics(valueFont);
        const double measured = valueMetrics.horizontalAdvance(text);
        if (measured > maxTextWidth && measured > 0) {
            valueSize = qMax(9.0, valueSize * maxTextWidth / measured);
            valueFont.setPixelSize(int(valueSize));
            valueMetrics = QFontMetricsF(valueFont);
        }

        QFont captionFont = valueFont;
        captionFont.setWeight(QFont::Normal);
        captionFont.setPixelSize(qMax(9, int(arcRadius * 0.14)));
        const QFontMetricsF captionMetrics(captionFont);
        const QString caption = unit.isEmpty() ? name : QStringLiteral("%1 (%2)").arg(name, unit);
        // 通道名字很长时用省略号收尾，不要盖到圆弧上
        const QString captionShown =
            captionMetrics.elidedText(caption, Qt::ElideRight, qMax(10.0, 2 * arcRadius - ring * 2.0));

        // 数值和下面那行字当成一整块，放在圆心的上下正中间
        const double blockGap = qMax(1.0, arcRadius * 0.02);
        const double blockTop = center.y() - (valueMetrics.height() + blockGap + captionMetrics.height()) / 2.0;
        painter.setFont(valueFont);
        painter.setPen(alarm ? dangerColor() : textColor());
        painter.drawText(QRectF(center.x() - arcRadius, blockTop, 2 * arcRadius, valueMetrics.height()),
                         Qt::AlignCenter, text);
        painter.setFont(captionFont);
        painter.setPen(PlotStyle::axisText());
        painter.drawText(QRectF(center.x() - arcRadius, blockTop + valueMetrics.height() + blockGap, 2 * arcRadius,
                                captionMetrics.height()),
                         Qt::AlignCenter, captionShown);
    }
};

GaugeTile::GaugeTile(const QString &title, ChannelStore *store, QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_view(new GaugeView(this))
{
    m_view->setCursor(Qt::OpenHandCursor);  // 提示：按住可以拖
    enableSettings();
    setContent(m_view);

    m_timer = new QTimer(this);
    m_timer->setTimerType(Qt::PreciseTimer);
    connect(store, &ChannelStore::dataCleared, this, [this] { m_view->arc.reset(); });
    m_timer->setInterval(16);  // 约 60 次 / 秒，跟屏幕刷新一样快；仅可见时运行，值没变就不重画
    connect(m_timer, &QTimer::timeout, this, &GaugeTile::refresh);
    refresh();
}

void GaugeTile::showEvent(QShowEvent *event)
{
    Tile::showEvent(event);
    m_view->arc.reset();
    refresh();
    if (m_timer)
        m_timer->start();
}

void GaugeTile::hideEvent(QHideEvent *event)
{
    if (m_timer)
        m_timer->stop();
    Tile::hideEvent(event);
}

void GaugeTile::refresh()
{
    const int channel = m_view->channel;
    if (channel < m_store->count() && !m_store->channel(channel).samples.isEmpty()) {
        const ChannelStore::Channel &data = m_store->channel(channel);
        const double value = m_store->displayValue(channel, displayLag(), 1);
        const bool finite = std::isfinite(value);
        const QColor color = data.color.isValid() ? data.color : m_view->color;
        const auto elapsed = m_view->clock.isValid() ? m_view->clock.restart() : 0;
        if (!m_view->clock.isValid())
            m_view->clock.start();
        if (!finite)
            m_view->arc.reset();
        const double span = m_view->maximum - m_view->minimum;
        const bool moving = finite && m_view->arc.advance(span > 0 ? (value - m_view->minimum) / span : 0,
                                                          qMin<qint64>(elapsed, 48), isTimeFrozen());
        const bool sameValue = finite ? (m_view->hasValue && value == m_view->value) : !m_view->hasValue;
        if (!moving && sameValue && m_view->name == data.name && m_view->unit == data.unit && m_view->color == color)
            return;
        m_view->hasValue = finite;
        m_view->value = finite ? value : 0.0;
        m_view->name = data.name;
        m_view->unit = data.unit;
        m_view->color = color;
    } else {
        m_view->arc.reset();
        const QString name = channel < m_store->count() ? m_store->channel(channel).name
                                                        : QStringLiteral("CH%1").arg(channel);
        if (!m_view->hasValue && m_view->name == name && m_view->unit.isEmpty())
            return;
        m_view->hasValue = false;
        m_view->name = name;
        m_view->unit.clear();
    }
    m_view->update();
}

void GaugeTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("仪表设置"));

    auto *channelBox = new QComboBox(&dialog);
    const int count = qMax(m_store->count(), m_view->channel + 1);
    for (int i = 0; i < count; ++i) {
        const QString name = i < m_store->count() ? m_store->channel(i).name : QStringLiteral("CH%1").arg(i);
        channelBox->addItem(QStringLiteral("%1  (CH%2)").arg(name).arg(i), i);
    }
    channelBox->setCurrentIndex(m_view->channel);

    // 数值输入框：范围放得很宽，小数 4 位够用
    auto number = [&dialog](double value) {
        auto *box = new QDoubleSpinBox(&dialog);
        box->setRange(-1e9, 1e9);
        box->setDecimals(4);
        box->setValue(value);
        return box;
    };
    auto *minimum = number(m_view->minimum);
    auto *maximum = number(m_view->maximum);
    auto *warn = number(m_view->warn);
    auto *warnEnabled = new QCheckBox(tr("超过警戒值时标红"), &dialog);
    warnEnabled->setChecked(m_view->warnEnabled);
    warn->setEnabled(m_view->warnEnabled);
    connect(warnEnabled, &QCheckBox::toggled, warn, &QWidget::setEnabled);
    auto *warnRow = new QHBoxLayout;
    warnRow->addWidget(warn, 1);
    warnRow->addWidget(warnEnabled);

    auto *decimals = new QSpinBox(&dialog);
    decimals->setRange(0, 6);
    decimals->setValue(m_view->decimals);

    auto *error = new QLabel(&dialog);
    error->setProperty("role", "hint");
    error->setProperty("error", true);
    error->hide();

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Save)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        if (maximum->value() <= minimum->value()) {  // 量程反了：不关窗口，说清楚
            error->setText(tr("最大值要比最小值大"));
            error->show();
            return;
        }
        dialog.accept();
    });

    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("通道"), channelBox);
    form->addRow(tr("最小值"), minimum);
    form->addRow(tr("最大值"), maximum);
    form->addRow(tr("警戒值"), warnRow);
    form->addRow(tr("小数位数"), decimals);
    form->addRow(error);
    form->addRow(buttons);

    if (dialog.exec() != QDialog::Accepted)
        return;

    const int channel = channelBox->currentData().toInt();
    if (channel != m_view->channel && channel < m_store->count())
        setTitle(m_store->channel(channel).name);  // 换了通道，标题跟着换成通道名
    m_view->channel = channel;
    m_view->minimum = minimum->value();
    m_view->maximum = maximum->value();
    m_view->warnEnabled = warnEnabled->isChecked();
    m_view->warn = warn->value();
    m_view->decimals = decimals->value();
    m_view->arc.reset();
    refresh();
    m_view->update();  // 量程、警戒值变了：值没变也要重画
}

// 保存：{"channel": 0, "min": -1, "max": 1, "warnEnabled": true, "warn": 0.8, "decimals": 3}
QJsonObject GaugeTile::saveSettings() const
{
    return {{"channel", m_view->channel},       {"min", m_view->minimum},  {"max", m_view->maximum},
            {"warnEnabled", m_view->warnEnabled}, {"warn", m_view->warn}, {"decimals", m_view->decimals}};
}

void GaugeTile::loadSettings(const QJsonObject &settings)
{
    m_view->channel = qMax(0, settings.value("channel").toInt());
    m_view->minimum = settings.value("min").toDouble(-1.0);
    m_view->maximum = settings.value("max").toDouble(1.0);
    if (m_view->maximum <= m_view->minimum)  // 手改坏了：恢复默认量程
        m_view->maximum = m_view->minimum + 1.0;
    m_view->warnEnabled = settings.value("warnEnabled").toBool(false);
    m_view->warn = settings.value("warn").toDouble(0.8);
    m_view->decimals = qBound(0, settings.value("decimals").toInt(3), 6);
    m_view->arc.reset();
    refresh();
    m_view->update();
}

// 删了 / 插了一个 function 通道：记着的编号跟着挪。正好删的是自己的通道时编号不动(这类控件总得指着一个通道)
void GaugeTile::channelRemoved(int index)
{
    if (index == m_view->channel)
        m_view->arc.reset();
    m_view->channel = afterRemoval(m_view->channel, index, m_view->channel);
    update();
}

void GaugeTile::channelInserted(int index)
{
    m_view->channel = afterInsertion(m_view->channel, index);
    update();
}
