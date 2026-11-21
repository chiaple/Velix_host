#include "ui/rotortile.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QJsonArray>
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

QColor color(const char *key) { return Theme::color(QString::fromLatin1(key)); }

// 角度(度，0° 在 3 点钟方向、逆时针为正，跟数学课本一样)→ 屏幕上的方向(屏幕 y 朝下，sin 取负)
QPointF direction(double degrees)
{
    const double radians = qDegreesToRadians(degrees);
    return {std::cos(radians), -std::sin(radians)};
}

const char *const kUnitNames[] = {"rad", "deg", "counts"};

} // namespace

// 只管画：数据都从 RotorTile 现取
class RotorView : public QWidget
{
public:
    explicit RotorView(RotorTile *tile)
        : QWidget(tile), m_tile(tile)
    {
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const RotorTile::Settings &s = m_tile->m_settings;
        const ChannelStore *store = m_tile->m_store;

        const double side = qMin(width(), height()) - 8.0;
        if (side < 60)
            return;
        const QPointF center(width() / 2.0, height() / 2.0);
        const double stator = side / 2.0 * 0.86;    // 定子内圈(刻度在它外面)
        const double rotor = stator * 0.78;         // 转子外圈
        const double magnetDepth = rotor * 0.16;    // 磁钢厚度
        const bool mechanical = s.display == RotorAngle::Kind::Mechanical;
        const int pairs = mechanical ? qMax(1, s.polePairs) : 1;  // 电角度视图按一对极画

        // 转子跟着实测角转；没有实测角跟第一路估计角
        int reference = s.measured;
        if (!std::isfinite(m_tile->displayedAngle(reference)))  // 实测角没选 / 还没数据
            reference = -1;
        for (int i = 0; reference < 0 && i < RotorTile::kMaxEstimates; ++i) {
            if (std::isfinite(m_tile->displayedAngle(s.estimates[i])))
                reference = s.estimates[i];
        }
        const double rotorAngle = reference >= 0 ? m_tile->displayedAngle(reference) : 0.0;

        // 1. 定子：一圈细线，每 30° 一个刻度，0 / 90 / 180 / 270 写字
        painter.setPen(QPen(color("strongBorder"), qMax(1.5, side * 0.008)));
        painter.setBrush(Qt::NoBrush);
        painter.drawEllipse(center, stator, stator);
        QFont font = painter.font();
        font.setPixelSize(qMax(9, int(side * 0.04)));
        painter.setFont(font);
        const QFontMetricsF metrics(font);
        for (int deg = 0; deg < 360; deg += 10) {
            const bool major = deg % 30 == 0;
            const QPointF dir = direction(deg);
            painter.setPen(QPen(major ? color("disabledText") : color("border"), major ? 1.2 : 1.0));
            painter.drawLine(center + dir * stator, center + dir * (stator + (major ? side * 0.035 : side * 0.018)));
            if (deg % 90 == 0) {
                const QString label = QStringLiteral("%1°").arg(deg);
                const QPointF at = center + dir * (stator + side * 0.035 + metrics.height() * 0.7);
                painter.setPen(PlotStyle::axisText());
                painter.drawText(QRectF(at.x() - 30, at.y() - metrics.height() / 2, 60, metrics.height()), Qt::AlignCenter,
                                 label);
            }
        }

        // 2. 转子：圆盘 + 一圈磁钢(N / S 交替)，磁钢中心在 rotorAngle + k × 180° / 极对数
        painter.setPen(QPen(color("cardBorder"), 1.0));
        painter.setBrush(color("tileBg"));
        painter.drawEllipse(center, rotor, rotor);
        const double pitch = 180.0 / pairs;  // 一块磁钢占多少度
        for (int k = 0; k < 2 * pairs; ++k) {
            const double mid = rotorAngle + k * pitch;
            QPainterPath magnet;
            const QRectF outer(center.x() - rotor, center.y() - rotor, 2 * rotor, 2 * rotor);
            const double inner = rotor - magnetDepth;
            const QRectF innerRect(center.x() - inner, center.y() - inner, 2 * inner, 2 * inner);
            const double half = pitch * 0.42;
            magnet.arcMoveTo(outer, mid - half);
            magnet.arcTo(outer, mid - half, 2 * half);
            magnet.arcTo(innerRect, mid + half, -2 * half);
            magnet.closeSubpath();
            painter.setPen(Qt::NoPen);
            painter.setBrush(color(k % 2 == 0 ? "rotorNorth" : "rotorSouth"));
            painter.drawPath(magnet);
            if (rotor * qDegreesToRadians(2 * half) > metrics.height() * 1.4) {  // 磁钢够宽才写 N / S
                const QPointF at = center + direction(mid) * (rotor - magnetDepth / 2);
                painter.setPen(color("onAccent"));
                painter.drawText(QRectF(at.x() - 10, at.y() - metrics.height() / 2, 20, metrics.height()), Qt::AlignCenter,
                                 k % 2 == 0 ? QStringLiteral("N") : QStringLiteral("S"));
            }
        }

        // 3. d / q 轴：d 指向 N 极(转子角度)，q 超前 90° 电角度(机械角视图里是 90° / 极对数)
        auto axis = [&](double degrees, const QString &name, Qt::PenStyle style) {
            const QPointF tip = center + direction(degrees) * (rotor - magnetDepth - 4);
            painter.setPen(QPen(color("text"), qMax(1.2, side * 0.006), style, Qt::RoundCap));
            painter.drawLine(center, tip);
            painter.setPen(color("text"));
            const QPointF label = center + direction(degrees) * (rotor - magnetDepth - 4 - metrics.height());
            painter.drawText(QRectF(label.x() - 10, label.y() - metrics.height() / 2, 20, metrics.height()),
                             Qt::AlignCenter, name);
        };
        axis(rotorAngle, QStringLiteral("d"), Qt::SolidLine);
        axis(rotorAngle + 90.0 / pairs, QStringLiteral("q"), Qt::DashLine);

        // 4. 每一路一根指针：实测粗、估计细带圆点，颜色跟通道
        auto needle = [&](int channel, bool measured) {
            const double angle = m_tile->displayedAngle(channel);
            if (!std::isfinite(angle))
                return;
            const QColor c = store->channel(channel).color.isValid() ? store->channel(channel).color : color("accent");
            const QPointF tip = center + direction(angle) * (stator - 2);
            painter.setPen(QPen(c, measured ? qMax(2.5, side * 0.014) : qMax(1.5, side * 0.008), Qt::SolidLine, Qt::RoundCap));
            painter.drawLine(center, tip);
            painter.setPen(Qt::NoPen);
            painter.setBrush(c);
            painter.drawEllipse(tip, measured ? side * 0.012 : side * 0.018, measured ? side * 0.012 : side * 0.018);
        };
        for (int channel : s.estimates)
            needle(channel, false);
        needle(s.measured, true);
        painter.setBrush(color("text"));
        painter.setPen(Qt::NoPen);
        painter.drawEllipse(center, side * 0.012, side * 0.012);

        // 5. 左下角(左上角是控件标题)：每路角度，估计角后面写误差(电角度)
        QStringList lines;
        QList<QColor> colors;
        auto addLine = [&](int channel, int estimate) {
            if (channel < 0 || channel >= store->count())
                return;
            const double angle = m_tile->displayedAngle(channel);
            QString text = QStringLiteral("%1  %2").arg(store->channel(channel).name,
                                                       std::isfinite(angle) ? QStringLiteral("%1°").arg(angle, 0, 'f', 1)
                                                                            : QStringLiteral("—"));
            if (estimate >= 0) {
                const double error = m_tile->errorDegrees(estimate);
                if (std::isfinite(error))
                    text += RotorTile::tr("  误差 %1%2°").arg(error >= 0 ? QStringLiteral("+") : QString())
                                .arg(error, 0, 'f', 1);
            }
            lines << text;
            colors << (store->channel(channel).color.isValid() ? store->channel(channel).color : color("text"));
        };
        addLine(s.measured, -1);
        for (int i = 0; i < RotorTile::kMaxEstimates; ++i)
            addLine(s.estimates[i], i);
        lines << (mechanical ? RotorTile::tr("机械角 · %1 对极").arg(s.polePairs) : RotorTile::tr("电角度"));
        colors << PlotStyle::axisText();
        QFont small = font;
        small.setPixelSize(qMax(9, int(side * 0.038)));
        painter.setFont(small);
        const QFontMetricsF smallMetrics(small);
        double y = height() - 4 - smallMetrics.height() * lines.size();
        for (int i = 0; i < lines.size(); ++i) {
            painter.setPen(colors.at(i));
            painter.drawText(QPointF(6, y + smallMetrics.ascent()), smallMetrics.elidedText(lines.at(i), Qt::ElideRight, width() - 12));
            y += smallMetrics.height();
        }
        if (s.measured < 0 && s.estimates[0] < 0 && s.estimates[1] < 0 && s.estimates[2] < 0) {
            painter.setPen(PlotStyle::axisText());
            painter.drawText(rect(), Qt::AlignCenter, RotorTile::tr("右键「设置…」选角度通道"));
        }
    }

private:
    RotorTile *m_tile;
};

RotorTile::RotorTile(const QString &title, ChannelStore *store, QWidget *parent)
    : Tile(title, parent), m_store(store), m_view(new RotorView(this))
{
    m_view->setCursor(Qt::OpenHandCursor);
    enableSettings();
    setContent(m_view);
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &RotorTile::refresh);
    timer->start(16);
}

void RotorTile::refresh()
{
    if (isVisible())
        m_view->update();
}

double RotorTile::electricalAngle(int channel) const
{
    if (channel < 0 || channel >= m_store->count())
        return std::nan("");
    const float value = m_store->latestValue(channel);
    if (!std::isfinite(value))
        return std::nan("");
    const double degrees = RotorAngle::toDegrees(double(value), m_settings.unit, m_settings.fullScale);
    return RotorAngle::convert(degrees, m_settings.input, RotorAngle::Kind::Electrical, m_settings.polePairs);
}

double RotorTile::displayedAngle(int channel) const
{
    if (channel < 0 || channel >= m_store->count())
        return std::nan("");
    const float value = m_store->latestValue(channel);
    if (!std::isfinite(value))
        return std::nan("");
    const double degrees = RotorAngle::toDegrees(double(value), m_settings.unit, m_settings.fullScale);
    return RotorAngle::convert(degrees, m_settings.input, m_settings.display, m_settings.polePairs);
}

double RotorTile::errorDegrees(int estimate) const
{
    if (estimate < 0 || estimate >= kMaxEstimates)
        return std::nan("");
    return RotorAngle::wrap180(electricalAngle(m_settings.estimates[estimate]) - electricalAngle(m_settings.measured));
}

void RotorTile::setSettings(const Settings &settings)
{
    m_settings = settings;
    m_settings.polePairs = qBound(1, m_settings.polePairs, 256);
    if (!(m_settings.fullScale > 0.0))
        m_settings.fullScale = 4096.0;
    m_view->update();
}

void RotorTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("转子角度设置"));
    auto channelBox = [&](int current) {
        auto *box = new QComboBox(&dialog);
        box->addItem(tr("不用"), -1);
        for (int i = 0; i < m_store->count(); ++i)
            box->addItem(QStringLiteral("%1  (%2)").arg(m_store->channel(i).name, m_store->channel(i).address), i);
        box->setCurrentIndex(qMax(0, box->findData(current)));
        return box;
    };
    auto *measured = channelBox(m_settings.measured);
    measured->setObjectName(QStringLiteral("rotorMeasured"));
    QComboBox *estimates[kMaxEstimates];
    for (int i = 0; i < kMaxEstimates; ++i)
        estimates[i] = channelBox(m_settings.estimates[i]);

    auto *unit = new QComboBox(&dialog);
    unit->addItem(tr("弧度"), int(RotorAngle::Unit::Radians));
    unit->addItem(tr("度"), int(RotorAngle::Unit::Degrees));
    unit->addItem(tr("计数(编码器)"), int(RotorAngle::Unit::Counts));
    unit->setCurrentIndex(unit->findData(int(m_settings.unit)));
    auto *fullScale = new QDoubleSpinBox(&dialog);
    fullScale->setRange(1, 1e9);
    fullScale->setDecimals(0);
    fullScale->setValue(m_settings.fullScale);
    fullScale->setSuffix(tr(" / 圈"));
    auto updateScale = [=] { fullScale->setEnabled(unit->currentData().toInt() == int(RotorAngle::Unit::Counts)); };
    connect(unit, &QComboBox::currentIndexChanged, &dialog, updateScale);
    updateScale();

    auto kindBox = [&](RotorAngle::Kind current) {
        auto *box = new QComboBox(&dialog);
        box->addItem(tr("电角度"), int(RotorAngle::Kind::Electrical));
        box->addItem(tr("机械角"), int(RotorAngle::Kind::Mechanical));
        box->setCurrentIndex(box->findData(int(current)));
        return box;
    };
    auto *input = kindBox(m_settings.input);
    auto *display = kindBox(m_settings.display);
    auto *pairs = new QSpinBox(&dialog);
    pairs->setRange(1, 256);
    pairs->setValue(m_settings.polePairs);
    auto *hint = new QLabel(tr("电角度 = 机械角 × 极对数。设备发电角度、显示成机械角时，只能确定在一对极的范围里(第一对极上画)。\n"
                               "误差都按电角度算，绕一圈取近的那边(−180° ~ 180°)"),
                            &dialog);
    hint->setProperty("role", "hint");
    hint->setWordWrap(true);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Save)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("实测角(编码器)"), measured);
    for (int i = 0; i < kMaxEstimates; ++i)
        form->addRow(tr("估计角 %1").arg(i + 1), estimates[i]);
    form->addRow(tr("单位"), unit);
    form->addRow(tr("一圈的计数"), fullScale);
    form->addRow(tr("设备发的是"), input);
    form->addRow(tr("极对数"), pairs);
    form->addRow(tr("显示成"), display);
    form->addRow(hint);
    form->addRow(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return;
    Settings s;
    s.measured = measured->currentData().toInt();
    for (int i = 0; i < kMaxEstimates; ++i)
        s.estimates[i] = estimates[i]->currentData().toInt();
    s.unit = RotorAngle::Unit(unit->currentData().toInt());
    s.fullScale = fullScale->value();
    s.input = RotorAngle::Kind(input->currentData().toInt());
    s.display = RotorAngle::Kind(display->currentData().toInt());
    s.polePairs = pairs->value();
    setSettings(s);
}

// {"measured": 0, "estimates": [1, -1, -1], "unit": "rad", "fullScale": 4096,
//  "input": "electrical", "display": "mechanical", "polePairs": 4}
QJsonObject RotorTile::saveSettings() const
{
    QJsonArray estimates;
    for (int channel : m_settings.estimates)
        estimates.append(channel);
    return {{"measured", m_settings.measured},
            {"estimates", estimates},
            {"unit", QLatin1String(kUnitNames[int(m_settings.unit)])},
            {"fullScale", m_settings.fullScale},
            {"input", m_settings.input == RotorAngle::Kind::Mechanical ? "mechanical" : "electrical"},
            {"display", m_settings.display == RotorAngle::Kind::Mechanical ? "mechanical" : "electrical"},
            {"polePairs", m_settings.polePairs}};
}

void RotorTile::loadSettings(const QJsonObject &json)
{
    Settings s;
    s.measured = json.value("measured").toInt(-1);
    const QJsonArray estimates = json.value("estimates").toArray();
    for (int i = 0; i < kMaxEstimates; ++i)
        s.estimates[i] = estimates.at(i).toInt(-1);
    const QString unit = json.value("unit").toString();
    for (int i = 0; i < 3; ++i) {
        if (unit == QLatin1String(kUnitNames[i]))
            s.unit = RotorAngle::Unit(i);
    }
    s.fullScale = json.value("fullScale").toDouble(4096.0);
    s.input = json.value("input").toString() == QLatin1String("mechanical") ? RotorAngle::Kind::Mechanical
                                                                         : RotorAngle::Kind::Electrical;
    s.display = json.value("display").toString() == QLatin1String("mechanical") ? RotorAngle::Kind::Mechanical
                                                                             : RotorAngle::Kind::Electrical;
    s.polePairs = json.value("polePairs").toInt(4);
    setSettings(s);
}

// 删了 / 插了一个 function 通道：记着的编号跟着挪；删的正好是选的那一路就不用了(-1)
void RotorTile::channelRemoved(int index)
{
    m_settings.measured = afterRemoval(m_settings.measured, index, -1);
    for (int &channel : m_settings.estimates)
        channel = afterRemoval(channel, index, -1);
    m_view->update();
}

void RotorTile::channelInserted(int index)
{
    if (m_settings.measured >= 0)
        m_settings.measured = afterInsertion(m_settings.measured, index);
    for (int &channel : m_settings.estimates) {
        if (channel >= 0)
            channel = afterInsertion(channel, index);
    }
    m_view->update();
}
