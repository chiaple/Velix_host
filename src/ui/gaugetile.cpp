#include "ui/gaugetile.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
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
    double value = 0.0;
    QString name;
    QString unit;
    QColor color = accentColor();

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);

        const double pad = 4.0;  // 离控件边缘留一点，圆头和抗锯齿不会被切掉
        const double innerW = width() - pad * 2.0;
        const double innerH = height() - pad * 2.0;
        const double side = qMin(innerW, innerH);
        if (side < 40)
            return;

        // 数值 → 角度(0 在起点，1 在终点)
        const double span = maximum - minimum;
        auto fraction = [&](double v) { return span > 0 ? qBound(0.0, (v - minimum) / span, 1.0) : 0.0; };
        const double step = span > 0 ? PlotStyle::niceStep(span, 5) : 1.0;
        const double minor = step / 5.0;
        auto labelText = [&](double v) {
            return QString::number(std::abs(v) < minor * 1e-3 ? 0.0 : v, 'g', 4);
        };

        // 刻度数字的字号先定下来：圆弧的半径要把数字占的地方让出来，才不会被切掉
        QFont tickFont = painter.font();
        tickFont.setPixelSize(qMax(9, int(side * 0.045)));
        const QFontMetricsF tickMetrics(tickFont);
        const double halfLabel = span > 0
                                     ? qMax(tickMetrics.horizontalAdvance(labelText(minimum)),
                                            tickMetrics.horizontalAdvance(labelText(maximum)))
                                           / 2.0
                                     : 0.0;
        const double labelGap = qMax(3.0, side * 0.015);

        // 圆弧尽量大，只给外面的刻度数字留一条。横向要用上左右两边，纵向注意 270° 圆弧上下不对称：
        // 上面到圆心上方 R，下面只到圆心下方 0.707R，总高 1.707R
        const double bandX = labelGap + tickMetrics.height() / 2.0 + halfLabel;
        const double bandY = labelGap + tickMetrics.height() / 2.0;
        const double arcRadius = qMax(10.0, qMin(innerW / 2.0 - bandX, (innerH - 2.0 * bandY) / 1.70710678));
        // 圆心往下挪一点，上下留白才均匀(270° 圆弧下面缺一角)
        const QPointF center(width() / 2.0, height() / 2.0 + arcRadius * 0.1465);
        const double ring = qMax(2.0, side * 0.02);  // 圆弧粗细：细一点，像仪器的表盘
        const QRectF arcRect(center.x() - arcRadius, center.y() - arcRadius, 2 * arcRadius, 2 * arcRadius);
        const bool showLabels = side >= 110;  // 太小了数字挤成一团，只画刻度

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

        // 1. 底下灰色的整圈；警戒区那段在圆弧上标红(还没填到的地方也看得见，不用再往外贴一条线)
        drawArc(0, 1, trackColor(), ring);
        const bool warnShown = warnEnabled && span > 0 && warn < maximum;
        if (warnShown) {
            painter.setPen(QPen(dangerColor(), ring * 0.65, Qt::SolidLine, Qt::FlatCap));
            painter.drawArc(arcRect, int((kStartDeg - fraction(warn) * kSweepDeg) * 16),
                            int(-(1 - fraction(warn)) * kSweepDeg * 16));
        }

        // 2. 从最小值填到现在的值，两头是圆头
        const bool alarm = hasValue && warnEnabled && value >= warn;
        const QColor fill = alarm ? dangerColor() : color;
        if (hasValue) {
            const double f = fraction(value);
            if (f > 0.001) {
                painter.setPen(QPen(fill, ring, Qt::SolidLine, Qt::RoundCap));
                painter.drawArc(arcRect, int(kStartDeg * 16), int(-f * kSweepDeg * 16));
            }
        }

        // 3. 刻度：主刻度(1、2、5 × 10ⁿ 这种好看的间隔，大概 5 格)带数字，中间各 4 条小刻度。
        //    圆弧已经贴着控件边缘，刻度朝圆心方向画，画在外面会被切掉
        if (span > 0) {
            painter.setFont(tickFont);
            const double tickOuter = arcRadius - ring * 0.5;
            const double majorLength = qMax(5.0, side * 0.035);
            const double minorLength = majorLength * 0.5;
            const double labelRadius = arcRadius + labelGap + tickMetrics.height() / 2.0;
            const double first = std::ceil(minimum / minor - 1e-6) * minor;
            for (int i = 0;; ++i) {
                const double v = first + i * minor;
                if (v > maximum + minor * 1e-6)
                    break;
                const bool major = std::abs(std::remainder(v, step)) < minor * 1e-3;
                const QPointF dir = direction(fraction(v));
                const bool danger = warnShown && v >= warn - minor * 1e-6;
                painter.setPen(QPen(danger ? dangerColor() : (major ? tickMajorColor() : tickColor()), major ? 1.2 : 1.0));
                painter.drawLine(center + dir * tickOuter,
                                 center + dir * (tickOuter - (major ? majorLength : minorLength)));
                if (!major || !showLabels)
                    continue;
                painter.setPen(danger ? dangerColor() : PlotStyle::axisText());
                const QString label = labelText(v);
                const double textWidth = tickMetrics.horizontalAdvance(label);
                QRectF box(center + dir * labelRadius - QPointF(textWidth / 2.0 + 2.0, tickMetrics.height() / 2.0 + 1.0),
                           QSizeF(textWidth + 4.0, tickMetrics.height() + 2.0));
                // 极端位置的数字(左右两头)往控件里挪一点，保证整个数字都在画面里
                box.moveLeft(qBound(1.0, box.left(), qMax(1.0, width() - box.width() - 1.0)));
                box.moveTop(qBound(1.0, box.top(), qMax(1.0, height() - box.height() - 1.0)));
                painter.drawText(box, Qt::AlignCenter, label);
            }
        }

        // 4. 中间：数值(细一点的大字)、单位、通道名
        const QString text = hasValue && std::isfinite(value) ? QString::number(value, 'f', decimals) : QStringLiteral("—");
        QFont big = painter.font();
        big.setWeight(QFont::Light);
        // 数值能占的宽度：两边要避开圆弧和朝里的刻度
        const double maxTextWidth =
            qMax(20.0, 2.0 * arcRadius - 2.0 * (ring + qMax(5.0, side * 0.035)) - side * 0.06);
        int pixelSize = qMax(12, int(side * 0.19));
        auto valueTextWidth = [&](int pixels) {
            QFont font = big;
            font.setPixelSize(pixels);
            return QFontMetricsF(font).horizontalAdvance(text);
        };
        while (pixelSize > 10 && valueTextWidth(pixelSize) > maxTextWidth)
            --pixelSize;  // 数值太长(比如 -12345.678)就缩字号，不让它压到圆弧上
        big.setPixelSize(pixelSize);
        painter.setFont(big);
        painter.setPen(alarm ? dangerColor() : textColor());
        painter.drawText(QRectF(center.x() - arcRadius, center.y() - side * 0.14, 2 * arcRadius, side * 0.24),
                         Qt::AlignCenter, text);

        QFont small = painter.font();
        small.setPixelSize(qMax(9, int(side * 0.058)));
        small.setWeight(QFont::Normal);
        painter.setFont(small);
        painter.setPen(PlotStyle::axisText());
        const QString caption = unit.isEmpty() ? name : QStringLiteral("%1 (%2)").arg(name, unit);
        const QFontMetricsF smallMetrics(small);
        const QString captionText = smallMetrics.elidedText(caption, Qt::ElideRight, 2.0 * arcRadius - side * 0.06);
        painter.drawText(QRectF(center.x() - arcRadius, center.y() + side * 0.105, 2 * arcRadius, side * 0.09),
                         Qt::AlignCenter, captionText);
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

    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &GaugeTile::refresh);
    timer->start(16);  // 约 60 次 / 秒，跟屏幕刷新一样快；值没变就不重画(见 refresh)
    refresh();
}

void GaugeTile::refresh()
{
    const int channel = m_view->channel;
    if (channel < m_store->count() && !m_store->channel(channel).samples.isEmpty()) {
        const ChannelStore::Channel &data = m_store->channel(channel);
        const double value = data.samples.last();
        // 数据没变(比如断开了、暂停了)就不重画，一秒 60 次也不白费 CPU
        if (m_view->hasValue && value == m_view->value && m_view->name == data.name)
            return;
        m_view->hasValue = true;
        m_view->value = value;
        m_view->name = data.name;
        m_view->unit = data.unit;
        if (data.color.isValid())
            m_view->color = data.color;
    } else {
        m_view->hasValue = false;
        m_view->name = channel < m_store->count() ? m_store->channel(channel).name : QStringLiteral("CH%1").arg(channel);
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
    auto *warnEnabled = new QCheckBox(tr("超过就标红"), &dialog);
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
    refresh();
    m_view->update();
}
