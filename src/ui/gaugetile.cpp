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

        // 正方形表盘放在正中间。圆弧下面缺一角(270°)，所以圆心往下挪一点，上下留白才均匀
        const double side = qMin<double>(width(), height() * 1.12) - 12.0;
        if (side < 40)
            return;
        const double radius = side / 2.0;
        const QPointF center(width() / 2.0, height() / 2.0 + radius * 0.12);
        const double ring = qMax(2.0, side * 0.018);  // 圆弧粗细：细一点，像仪器的表盘
        const double arcRadius = radius * 0.74;       // 圆弧缩进去一圈，外面放刻度和数字
        const QRectF arcRect(center.x() - arcRadius, center.y() - arcRadius, 2 * arcRadius, 2 * arcRadius);
        const bool showLabels = side >= 150;  // 太小了数字挤成一团，只画刻度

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
            const double outer = arcRadius + ring * 1.5;
            painter.setPen(QPen(dangerColor(), ring * 0.8, Qt::SolidLine, Qt::FlatCap));
            painter.drawArc(QRectF(center.x() - outer, center.y() - outer, 2 * outer, 2 * outer),
                            int((kStartDeg - fraction(warn) * kSweepDeg) * 16),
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

        // 3. 刻度：主刻度(1、2、5 × 10ⁿ 这种好看的间隔，大概 5 格)带数字，中间各 4 条小刻度
        if (span > 0) {
            const double step = PlotStyle::niceStep(span, 5);
            const double minor = step / 5;
            QFont font = painter.font();
            font.setPixelSize(qMax(9, int(side * 0.042)));
            painter.setFont(font);
            const double tickInner = arcRadius + ring * 2.5;  // 刻度从圆弧外侧往外画
            const double majorLength = qMax(5.0, side * 0.035);
            const double minorLength = majorLength * 0.5;
            const double labelRadius = tickInner + majorLength + side * 0.055;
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
                const QRectF box(center + dir * labelRadius - QPointF(30, 10), QSizeF(60, 20));
                painter.drawText(box, Qt::AlignCenter, label);
            }
        }

        // 4. 中间：数值(细一点的大字)、单位、通道名
        QFont big = painter.font();
        big.setPixelSize(qMax(12, int(side * 0.12)));
        big.setWeight(QFont::Light);
        painter.setFont(big);
        painter.setPen(alarm ? dangerColor() : textColor());
        const QString text = hasValue && std::isfinite(value) ? QString::number(value, 'f', decimals) : QStringLiteral("—");
        painter.drawText(QRectF(center.x() - arcRadius, center.y() - side * 0.11, 2 * arcRadius, side * 0.16), Qt::AlignCenter, text);

        QFont small = painter.font();
        small.setPixelSize(qMax(9, int(side * 0.045)));
        small.setWeight(QFont::Normal);
        painter.setFont(small);
        painter.setPen(PlotStyle::axisText());
        const QString caption = unit.isEmpty() ? name : QStringLiteral("%1 (%2)").arg(name, unit);
        painter.drawText(QRectF(center.x() - arcRadius, center.y() + side * 0.06, 2 * arcRadius, side * 0.08), Qt::AlignCenter, caption);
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
