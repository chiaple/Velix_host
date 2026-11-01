#include "ui/attitudetile.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineF>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QRadialGradient>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QtMath>

#include <cmath>

#include "analysis/attitudemath.h"
#include "data/channelstore.h"
#include "ui/plotstyle.h"
#include "ui/theme.h"

namespace {

QColor skyColor() { return Theme::color(QStringLiteral("attitudeSky")); }
QColor groundColor() { return Theme::color(QStringLiteral("attitudeGround")); }
QColor bezelColor() { return Theme::color(QStringLiteral("attitudeBezel")); }
QColor markerColor() { return Theme::color(QStringLiteral("warning")); }

// 一条刻度线的颜色：从主题颜色派生，不写死
QColor shade(const QColor &base, int alpha, bool darker)
{
    QColor color = darker ? base.darker(180) : base.lighter(170);
    color.setAlpha(alpha);
    return color;
}

} // namespace

// 表盘本身：只管画，数据由 AttitudeTile 定时塞进来
class AttitudeView : public QWidget
{
public:
    explicit AttitudeView(QWidget *parent = nullptr)
        : QWidget(parent)
    {
    }

    // 设置里绑的通道和选项
    int rollChannel = 0;
    int pitchChannel = 1;
    int yawChannel = 2;
    bool invertRoll = false;
    bool invertPitch = false;
    int pitchRange = 30;     // 纵向可见的角度范围（±多少度）
    bool showValues = true;

    // 现在的姿态（平滑后的显示值，度）和通道有没有数据
    bool hasRoll = false;
    bool hasPitch = false;
    bool hasYaw = false;
    double roll = 0.0;
    double pitch = 0.0;
    double yaw = 0.0;
    bool initialized = false;  // 第一次拿到数据时直接定位，不从 0 慢慢转过去

    void resetSmoothing() { initialized = false; }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);

        // 下面要留一行写 R / P / Y；太小的控件就不写了
        const bool valuesRow = showValues && height() >= 110;
        const double reserve = valuesRow ? qBound(16.0, height() * 0.09, 26.0) : 0.0;
        const double available = height() - reserve;
        const double side = qMin<double>(width() - 10.0, available - 10.0);
        if (side < 60.0)
            return;

        const double radius = side / 2.0;
        const QPointF center(width() / 2.0, available / 2.0);
        const double bezel = qMax(5.0, radius * 0.07);  // 表框宽度
        const double glassR = radius - bezel;
        if (glassR < 20.0)
            return;

        // 1. 表框底下的影子 + 带高光的表框
        QColor shadow = bezelColor().darker(220);
        shadow.setAlpha(90);
        painter.setPen(Qt::NoPen);
        painter.setBrush(shadow);
        painter.drawEllipse(center + QPointF(0, 3), radius, radius);

        QPainterPath ring;
        ring.setFillRule(Qt::OddEvenFill);
        ring.addEllipse(center, radius, radius);
        ring.addEllipse(center, glassR, glassR);
        QLinearGradient bezelGradient(center.x() - radius, center.y() - radius,
                                      center.x() + radius, center.y() + radius);
        bezelGradient.setColorAt(0.0, bezelColor().lighter(155));
        bezelGradient.setColorAt(0.45, bezelColor());
        bezelGradient.setColorAt(1.0, bezelColor().darker(170));
        painter.fillPath(ring, bezelGradient);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(Theme::color(QStringLiteral("border")), 1.0));
        painter.drawEllipse(center, radius, radius);
        painter.drawEllipse(center, glassR, glassR);

        // 2. 玻璃里面的天空 / 地面、俯仰刻度、地平线
        QPainterPath glass;
        glass.addEllipse(center, glassR, glassR);
        painter.save();
        painter.setClipPath(glass);

        const double ppd = glassR / qMax(5, pitchRange);  // 每度多少像素
        const double big = glassR * 3.0;
        painter.save();
        painter.translate(center);
        painter.rotate(-roll);
        painter.translate(0, AttitudeMath::clampPitch(pitch) * ppd);

        QLinearGradient skyGradient(0, -big, 0, 0);
        skyGradient.setColorAt(0.0, skyColor().lighter(120));
        skyGradient.setColorAt(1.0, skyColor().darker(135));
        painter.fillRect(QRectF(-big, -big, 2 * big, big), skyGradient);

        QLinearGradient groundGradient(0, 0, 0, big);
        groundGradient.setColorAt(0.0, groundColor().lighter(115));
        groundGradient.setColorAt(1.0, groundColor().darker(145));
        painter.fillRect(QRectF(-big, 0, 2 * big, big), groundGradient);

        QColor horizon = Theme::color(QStringLiteral("text"));
        horizon.setAlpha(220);
        painter.setPen(QPen(horizon, qMax(1.0, glassR * 0.012)));
        painter.drawLine(QPointF(-big, 0), QPointF(big, 0));

        drawPitchLadder(painter, glassR, ppd);
        painter.restore();

        // 3. 航向带（不跟着横滚转）
        drawHeadingTape(painter, center, glassR);

        // 4. 玻璃的暗角和一道高光，看起来像弧面
        QRadialGradient vignette(center, glassR);
        vignette.setColorAt(0.62, Qt::transparent);
        vignette.setColorAt(1.0, shade(bezelColor(), 100, true));
        painter.fillPath(glass, vignette);

        QColor highlight = shade(bezelColor(), 45, false);
        painter.setPen(QPen(highlight, qMax(1.0, glassR * 0.02)));
        painter.setBrush(Qt::NoBrush);
        painter.drawArc(QRectF(center.x() - glassR * 0.86, center.y() - glassR * 0.86,
                               glassR * 1.72, glassR * 1.72),
                        40 * 16, 80 * 16);
        painter.restore();  // 取消玻璃裁剪

        // 5. 顶部坡度刻度 + 指针
        drawBankScale(painter, center, radius, glassR, bezel);

        // 6. 中间固定的飞机符号
        drawAircraft(painter, center, glassR);

        // 7. 下面一行数值（或未绑定提示）
        if (valuesRow) {
            QFont font = painter.font();
            font.setPixelSize(qBound(9, int(radius * 0.085), 14));
            font.setWeight(QFont::Normal);
            painter.setFont(font);
            painter.setPen(Theme::color(QStringLiteral("mutedText")));

            QString text;
            if (hasRoll || hasPitch || hasYaw) {
                const QString rollText = hasRoll ? QString::number(AttitudeMath::wrap180(roll), 'f', 1)
                                                 : QStringLiteral("—");
                const QString pitchText = hasPitch ? QString::number(AttitudeMath::clampPitch(pitch), 'f', 1)
                                                   : QStringLiteral("—");
                const QString yawText = hasYaw ? QString::number(AttitudeMath::wrap360(yaw), 'f', 1)
                                               : QStringLiteral("—");
                text = QStringLiteral("R %1°   P %2°   Y %3°").arg(rollText, pitchText, yawText);
            } else {
                text = tr("未绑定通道 · 右键设置");
            }
            painter.drawText(QRectF(0, height() - reserve, width(), reserve), Qt::AlignCenter, text);
        }
    }

private:
    // 俯仰刻度线：每 5° / 10° 一条，中间留出飞机符号的位置
    void drawPitchLadder(QPainter &painter, double glassR, double ppd) const
    {
        QFont font = painter.font();
        font.setPixelSize(qMax(8, int(glassR * 0.06)));
        painter.setFont(font);

        const int step = glassR < 110.0 ? 10 : 5;
        for (int degrees = -60; degrees <= 60; degrees += step) {
            if (degrees == 0)
                continue;
            const double y = (AttitudeMath::clampPitch(pitch) - degrees) * ppd;
            if (std::abs(y) > glassR * 1.1)
                continue;

            const bool major = (degrees % 10 == 0);
            const double half = major ? glassR * 0.50 : glassR * 0.38;
            const double gap = glassR * 0.16;

            QColor color = Theme::color(QStringLiteral("text"));
            color.setAlpha(major ? 180 : 110);
            painter.setPen(QPen(color, major ? 1.5 : 1.0));
            painter.drawLine(QPointF(-half, y), QPointF(-gap, y));
            painter.drawLine(QPointF(gap, y), QPointF(half, y));

            if (!major || glassR < 80.0)
                continue;
            painter.setPen(Theme::color(QStringLiteral("mutedText")));
            const QString label = QString::number(std::abs(degrees));
            painter.drawText(QRectF(-half - glassR * 0.16, y - 8, glassR * 0.14, 16),
                             Qt::AlignRight | Qt::AlignVCenter, label);
            painter.drawText(QRectF(half + glassR * 0.02, y - 8, glassR * 0.14, 16),
                             Qt::AlignLeft | Qt::AlignVCenter, label);
        }
    }

    // 底部的航向带：N / E / S / W 和 30° 刻度，随航向左右滑
    void drawHeadingTape(QPainter &painter, const QPointF &center, double glassR) const
    {
        if (!hasYaw)
            return;

        const double tapeWidth = glassR * 1.15;
        const double tapeHeight = glassR * 0.17;
        const QRectF tape(center.x() - tapeWidth / 2.0, center.y() + glassR * 0.50 - tapeHeight / 2.0,
                          tapeWidth, tapeHeight);

        QPainterPath background;
        background.addRoundedRect(tape, tapeHeight * 0.35, tapeHeight * 0.35);
        painter.fillPath(background, Theme::color(QStringLiteral("surfaceBg")));  // 不透明：底下俯仰刻度的线不要透出来
        painter.setPen(QPen(Theme::color(QStringLiteral("border")), 1.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(background);

        QFont font = painter.font();
        font.setPixelSize(qMax(8, int(glassR * 0.055)));
        painter.setFont(font);

        const double span = 45.0;  // 左右各显示多少度
        const double pxPerDegree = (tape.width() / 2.0 - 5.0) / span;
        for (int heading = 0; heading < 360; heading += 5) {
            const double delta = AttitudeMath::shortestDelta(yaw, heading);
            if (std::abs(delta) > span)
                continue;
            const double x = tape.center().x() + delta * pxPerDegree;
            const bool major = (heading % 30 == 0);
            const double length = tape.height() * (major ? 0.46 : 0.28);

            QColor tick = Theme::color(major ? QStringLiteral("text") : QStringLiteral("mutedText"));
            tick.setAlpha(major ? 220 : 150);
            painter.setPen(QPen(tick, major ? 1.4 : 1.0));
            painter.drawLine(QPointF(x, tape.top() + 2), QPointF(x, tape.top() + 2 + length));

            if (!major)
                continue;
            QString label;
            if (heading == 0)
                label = QStringLiteral("N");
            else if (heading == 90)
                label = QStringLiteral("E");
            else if (heading == 180)
                label = QStringLiteral("S");
            else if (heading == 270)
                label = QStringLiteral("W");
            else
                label = QString::number(heading);
            painter.setPen(Theme::color(QStringLiteral("text")));
            painter.drawText(QRectF(x - 16, tape.bottom() - tape.height() * 0.5, 32, tape.height() * 0.45),
                             Qt::AlignCenter, label);
        }

        // 中间的三角指针
        QPolygonF marker;
        marker << QPointF(tape.center().x(), tape.top() + 1)
               << QPointF(tape.center().x() - 4, tape.top() - 5)
               << QPointF(tape.center().x() + 4, tape.top() - 5);
        painter.setPen(Qt::NoPen);
        painter.setBrush(markerColor());
        painter.drawPolygon(marker);
    }

    // 表框顶部的坡度刻度，指针指着现在的横滚
    void drawBankScale(QPainter &painter, const QPointF &center, double radius, double glassR, double bezel) const
    {
        const double rInner = glassR + bezel * 0.15;
        const double rOuter = radius - bezel * 0.20;
        for (int bank = -60; bank <= 60; bank += 10) {
            const double angle = qDegreesToRadians(90.0 - bank);
            const QPointF direction(std::cos(angle), -std::sin(angle));
            const bool major = (bank % 30 == 0);
            QColor color = Theme::color(major ? QStringLiteral("text") : QStringLiteral("mutedText"));
            color.setAlpha(major ? 220 : 180);
            painter.setPen(QPen(color, major ? 1.6 : 1.0));
            painter.drawLine(center + direction * rInner,
                             center + direction * (major ? rOuter : rInner + (rOuter - rInner) * 0.6));
        }

        // 指针：横滚 30° 指向右上
        const double angle = qDegreesToRadians(90.0 - roll);
        const QPointF direction(std::cos(angle), -std::sin(angle));
        const QPointF tangent(-direction.y(), direction.x());
        QPolygonF pointer;
        pointer << center + direction * (rInner + (rOuter - rInner) * 0.9)
                << center + direction * (rInner + (rOuter - rInner) * 0.2) + tangent * 4
                << center + direction * (rInner + (rOuter - rInner) * 0.2) - tangent * 4;
        painter.setPen(Qt::NoPen);
        painter.setBrush(markerColor());
        painter.drawPolygon(pointer);
    }

    // 固定在中间的飞机符号
    void drawAircraft(QPainter &painter, const QPointF &center, double glassR) const
    {
        const double wing = glassR * 0.34;
        const double arm = glassR * 0.06;
        const QList<QLineF> lines{
            QLineF(center.x() - wing, center.y(), center.x() - arm, center.y()),
            QLineF(center.x() + arm, center.y(), center.x() + wing, center.y()),
            QLineF(center.x() - wing, center.y(), center.x() - wing, center.y() + arm * 0.7),
            QLineF(center.x() + wing, center.y(), center.x() + wing, center.y() + arm * 0.7),
        };

        // 先描一圈底色，深浅天空 / 地面上都看得清
        QColor outline = Theme::color(QStringLiteral("windowBg"));
        outline.setAlpha(220);
        painter.setPen(QPen(outline, qMax(4.0, glassR * 0.035), Qt::SolidLine, Qt::RoundCap));
        for (const QLineF &line : lines)
            painter.drawLine(line);
        painter.setPen(QPen(markerColor(), qMax(2.0, glassR * 0.018), Qt::SolidLine, Qt::RoundCap));
        for (const QLineF &line : lines)
            painter.drawLine(line);

        painter.setPen(Qt::NoPen);
        painter.setBrush(markerColor());
        painter.drawEllipse(center, glassR * 0.025, glassR * 0.025);
    }
};

AttitudeTile::AttitudeTile(const QString &title, ChannelStore *store, QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_view(new AttitudeView(this))
{
    m_view->setCursor(Qt::OpenHandCursor);  // 提示：按住可以拖
    enableSettings();
    setContent(m_view);

    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &AttitudeTile::refresh);
    timer->start(16);  // 约 60 次 / 秒；值没变就不重画(见 refresh)
    refresh();
}

void AttitudeTile::refresh()
{
    auto read = [this](int channel, bool *ok) {
        if (channel < 0 || channel >= m_store->count() || m_store->channel(channel).samples.isEmpty()) {
            *ok = false;
            return 0.0;
        }
        const float value = m_store->channel(channel).samples.last();
        if (!std::isfinite(value)) {
            *ok = false;
            return 0.0;
        }
        *ok = true;
        return double(value);
    };

    bool rollOk = false;
    bool pitchOk = false;
    bool yawOk = false;
    double roll = read(m_view->rollChannel, &rollOk);
    double pitch = read(m_view->pitchChannel, &pitchOk);
    const double yaw = read(m_view->yawChannel, &yawOk);

    if (m_view->invertRoll)
        roll = -roll;
    if (m_view->invertPitch)
        pitch = -pitch;

    const bool flagsChanged = rollOk != m_view->hasRoll || pitchOk != m_view->hasPitch
                              || yawOk != m_view->hasYaw;
    m_view->hasRoll = rollOk;
    m_view->hasPitch = pitchOk;
    m_view->hasYaw = yawOk;

    const double oldRoll = m_view->roll;
    const double oldPitch = m_view->pitch;
    const double oldYaw = m_view->yaw;

    if (rollOk || pitchOk || yawOk) {
        if (!m_view->initialized) {
            // 第一次拿到数据：直接摆到位，不从 0° 慢慢转过去
            if (rollOk)
                m_view->roll = AttitudeMath::wrap360(roll);
            if (pitchOk)
                m_view->pitch = AttitudeMath::clampPitch(pitch);
            if (yawOk)
                m_view->yaw = AttitudeMath::wrap360(yaw);
            m_view->initialized = true;
        } else {
            // 约 60 帧/秒下，0.18 大约 90 ms 跟上，看起来顺滑但不拖沓
            if (rollOk)
                m_view->roll = AttitudeMath::smoothAngle(m_view->roll, roll, 0.18);
            if (pitchOk)
                m_view->pitch = AttitudeMath::approach(m_view->pitch, pitch, 0.18);
            if (yawOk)
                m_view->yaw = AttitudeMath::smoothAngle(m_view->yaw, yaw, 0.18);
        }
    }

    const double rollDelta = std::abs(AttitudeMath::shortestDelta(oldRoll, m_view->roll));
    const double pitchDelta = std::abs(m_view->pitch - oldPitch);
    const double yawDelta = std::abs(AttitudeMath::shortestDelta(oldYaw, m_view->yaw));
    if (flagsChanged || rollDelta > 0.01 || pitchDelta > 0.01 || yawDelta > 0.01)
        m_view->update();
}

void AttitudeTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("姿态仪设置"));

    const int maxChannel = qMax(m_view->rollChannel, qMax(m_view->pitchChannel, m_view->yawChannel));
    const int count = qMax(qMax(m_store->count(), maxChannel + 1), 3);
    auto makeChannelBox = [this, count, &dialog](int current) {
        auto *box = new QComboBox(&dialog);
        for (int i = 0; i < count; ++i) {
            const QString name = i < m_store->count() ? m_store->channel(i).name
                                                       : QStringLiteral("CH%1").arg(i);
            box->addItem(QStringLiteral("%1  (CH%2)").arg(name).arg(i), i);
        }
        box->setCurrentIndex(qBound(0, current, count - 1));
        return box;
    };
    auto *rollBox = makeChannelBox(m_view->rollChannel);
    auto *pitchBox = makeChannelBox(m_view->pitchChannel);
    auto *yawBox = makeChannelBox(m_view->yawChannel);

    auto *invertRoll = new QCheckBox(tr("横滚反向"), &dialog);
    invertRoll->setChecked(m_view->invertRoll);
    auto *invertPitch = new QCheckBox(tr("俯仰反向"), &dialog);
    invertPitch->setChecked(m_view->invertPitch);

    auto *pitchRange = new QSpinBox(&dialog);
    pitchRange->setRange(10, 60);
    pitchRange->setSingleStep(5);
    pitchRange->setValue(m_view->pitchRange);
    pitchRange->setSuffix(tr(" °"));
    pitchRange->setToolTip(tr("表盘上下能显示多少度；数值越大，同样的俯仰角看起来越小"));

    auto *showValues = new QCheckBox(tr("在下面显示横滚 / 俯仰 / 航向数值"), &dialog);
    showValues->setChecked(m_view->showValues);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Save)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("横滚通道"), rollBox);
    form->addRow(QString(), invertRoll);
    form->addRow(tr("俯仰通道"), pitchBox);
    form->addRow(QString(), invertPitch);
    form->addRow(tr("航向通道"), yawBox);
    form->addRow(tr("俯仰刻度范围"), pitchRange);
    form->addRow(QString(), showValues);
    form->addRow(buttons);

    if (dialog.exec() != QDialog::Accepted)
        return;

    m_view->rollChannel = rollBox->currentData().toInt();
    m_view->pitchChannel = pitchBox->currentData().toInt();
    m_view->yawChannel = yawBox->currentData().toInt();
    m_view->invertRoll = invertRoll->isChecked();
    m_view->invertPitch = invertPitch->isChecked();
    m_view->pitchRange = pitchRange->value();
    m_view->showValues = showValues->isChecked();
    m_view->resetSmoothing();
    refresh();
    m_view->update();
}

// 保存：{"roll": 0, "pitch": 1, "yaw": 2, "invertRoll": false, "invertPitch": false,
//        "pitchRange": 30, "showValues": true}
QJsonObject AttitudeTile::saveSettings() const
{
    return {{"roll", m_view->rollChannel},           {"pitch", m_view->pitchChannel},
            {"yaw", m_view->yawChannel},             {"invertRoll", m_view->invertRoll},
            {"invertPitch", m_view->invertPitch},    {"pitchRange", m_view->pitchRange},
            {"showValues", m_view->showValues}};
}

void AttitudeTile::loadSettings(const QJsonObject &settings)
{
    m_view->rollChannel = qMax(0, settings.value("roll").toInt(0));
    m_view->pitchChannel = qMax(0, settings.value("pitch").toInt(1));
    m_view->yawChannel = qMax(0, settings.value("yaw").toInt(2));
    m_view->invertRoll = settings.value("invertRoll").toBool(false);
    m_view->invertPitch = settings.value("invertPitch").toBool(false);
    m_view->pitchRange = qBound(10, settings.value("pitchRange").toInt(30), 60);
    m_view->showValues = settings.value("showValues").toBool(true);
    m_view->resetSmoothing();
    refresh();
    m_view->update();
}
