#include "ui/joysticktile.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QSpinBox>
#include <QTimer>

#include <algorithm>
#include <cmath>

#include "ui/helptext.h"
#include "ui/lineending.h"
#include "ui/theme.h"

// ---------- 面板 ----------

JoystickPad::JoystickPad(QWidget *parent)
    : QWidget(parent)
{
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setMinimumSize(60, 60);
    setCursor(Qt::OpenHandCursor);
}

QRectF JoystickPad::padRect() const
{
    const double side = std::min(width(), height()) - 4.0;
    return QRectF((width() - side) / 2.0, (height() - side) / 2.0, side, side);
}

QPointF JoystickPad::positionAt(const QPointF &pixel) const
{
    const QRectF pad = padRect();
    const double half = pad.width() / 2.0;
    if (half <= 0.0)
        return {};
    // 屏幕的 y 朝下，取负：往上推是正
    return QPointF(std::clamp((pixel.x() - pad.center().x()) / half, -1.0, 1.0),
                   std::clamp(-(pixel.y() - pad.center().y()) / half, -1.0, 1.0));
}

void JoystickPad::setPosition(const QPointF &position)
{
    m_position = QPointF(std::clamp(position.x(), -1.0, 1.0), std::clamp(position.y(), -1.0, 1.0));
    update();
}

void JoystickPad::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(event);
        return;
    }
    m_dragging = true;
    setCursor(Qt::ClosedHandCursor);
    setPosition(positionAt(event->position()));
    emit moved(m_position);
}

void JoystickPad::mouseMoveEvent(QMouseEvent *event)
{
    if (!m_dragging)
        return;
    setPosition(positionAt(event->position()));
    emit moved(m_position);
}

void JoystickPad::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || !m_dragging)
        return;
    m_dragging = false;
    setCursor(Qt::OpenHandCursor);
    emit released();
}

void JoystickPad::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF pad = padRect();
    if (pad.width() < 20)
        return;
    const QColor border = Theme::color(QStringLiteral("border"));
    const QColor accent = Theme::color(isEnabled() ? QStringLiteral("accent") : QStringLiteral("disabledText"));

    // 底板、十字线、死区圈
    painter.setPen(QPen(border, 1));
    painter.setBrush(Theme::color(QStringLiteral("inputBg")));
    painter.drawRoundedRect(pad.adjusted(0.5, 0.5, -0.5, -0.5), 10, 10);
    painter.drawLine(QPointF(pad.center().x(), pad.top() + 6), QPointF(pad.center().x(), pad.bottom() - 6));
    painter.drawLine(QPointF(pad.left() + 6, pad.center().y()), QPointF(pad.right() - 6, pad.center().y()));
    if (m_deadZone > 0.0) {
        painter.setPen(QPen(border, 1, Qt::DashLine));
        painter.setBrush(Qt::NoBrush);
        const double r = m_deadZone * pad.width() / 2.0;
        painter.drawRect(QRectF(pad.center().x() - r, pad.center().y() - r, 2 * r, 2 * r));
    }

    // 从中间到把手的一段：推了多远一眼看出来
    const double half = pad.width() / 2.0;
    const QPointF knob(pad.center().x() + m_position.x() * half, pad.center().y() - m_position.y() * half);
    QColor trail = accent;
    trail.setAlphaF(0.45f);
    painter.setPen(QPen(trail, 3, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(pad.center(), knob);

    // 把手：拖动时外面多一圈淡的强调色
    const double radius = std::clamp(pad.width() * 0.09, 8.0, 22.0);
    if (m_dragging) {
        QColor halo = accent;
        halo.setAlphaF(0.25f);
        painter.setPen(Qt::NoPen);
        painter.setBrush(halo);
        painter.drawEllipse(knob, radius * 1.6, radius * 1.6);
    }
    painter.setPen(Qt::NoPen);
    painter.setBrush(accent);
    painter.drawEllipse(knob, radius, radius);
}

// ---------- 控件 ----------

JoystickTile::JoystickTile(const QString &title, QWidget *parent)
    : Tile(title, parent)
    , m_pad(new JoystickPad(this))
    , m_sendTimer(new QTimer(this))
{
    m_sendTimer->setSingleShot(true);
    connect(m_sendTimer, &QTimer::timeout, this, [this] { send(false); });
    connect(m_pad, &JoystickPad::moved, this, [this] {
        // 攒一下再发：一个发送间隔里的多次移动只发最后的位置
        if (!m_sendTimer->isActive())
            m_sendTimer->start(m_intervalMs);
    });
    connect(m_pad, &JoystickPad::released, this, [this] {
        m_sendTimer->stop();
        if (m_returnToCenter)
            m_pad->setPosition({});
        send(false);  // 松手的位置(或者回中后的中间值)一定发出去
    });

    auto *content = new QWidget(this);
    auto *layout = new QHBoxLayout(content);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->addWidget(m_pad);
    enableSettings();
    setContent(content);
    m_pad->setDeadZone(m_deadZone);
    refreshToolTip();
}

double JoystickTile::valueOf(double position, double deadZone, const Axis &axis)
{
    deadZone = std::clamp(deadZone, 0.0, 0.9);
    double p = std::clamp(position, -1.0, 1.0);
    if (std::abs(p) <= deadZone)
        p = 0.0;
    else
        p = (std::abs(p) - deadZone) / (1.0 - deadZone) * (p < 0 ? -1.0 : 1.0);
    const double middle = (axis.minimum + axis.maximum) / 2.0;
    const double half = (axis.maximum - axis.minimum) / 2.0;
    return middle + p * half;
}

QString JoystickTile::payloadText() const
{
    auto text = [this](double value) {
        QString s = QString::number(value, 'f', m_decimals);
        if (s.startsWith(QLatin1Char('-')) && s.toDouble() == 0.0)
            s.remove(0, 1);  // 不发 "-0"
        return s;
    };
    QString command = m_command;
    command.replace(QStringLiteral("${x}"), text(valueOf(m_pad->position().x(), m_deadZone, m_x)));
    command.replace(QStringLiteral("${y}"), text(valueOf(m_pad->position().y(), m_deadZone, m_y)));
    return command;
}

void JoystickTile::send(bool force)
{
    if (m_command.trimmed().isEmpty())
        return;
    const QString payload = payloadText();
    if (!force && payload == m_lastSent)
        return;
    m_lastSent = payload;
    emit commandRequested(payload.toUtf8() + m_lineEnding);
    // 还在拖：过一个间隔再看位置变了没有(手停住不动时不会再收到 moved)
    if (m_pad->isDragging() && !m_sendTimer->isActive())
        m_sendTimer->start(m_intervalMs);
}

void JoystickTile::refreshToolTip()
{
    m_pad->setToolTip(m_command.trimmed().isEmpty()
                          ? tr("尚未设置命令，请右键「设置…」填写，例如 JOY ${x} ${y}")
                          : tr("按住拖动，发送 %1\nX：%2 ~ %3，Y：%4 ~ %5%6")
                                .arg(m_command)
                                .arg(m_x.minimum)
                                .arg(m_x.maximum)
                                .arg(m_y.minimum)
                                .arg(m_y.maximum)
                                .arg(m_returnToCenter ? tr("，松手回中") : QString()));
}

void JoystickTile::fillContextMenu(QMenu *menu)
{
    menu->addAction(tr("复位居中并发送"), this, [this] {
        m_pad->setPosition({});
        send(true);
    })->setEnabled(!m_command.trimmed().isEmpty());
}

void JoystickTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("摇杆设置"));

    auto *command = new QLineEdit(m_command, &dialog);
    command->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    command->setPlaceholderText(tr("例如 JOY ${x} ${y}"));
    command->setMinimumWidth(260);
    auto *ending = new QComboBox(&dialog);
    LineEnding::populate(ending, m_lineEnding);

    auto rangeRow = [&dialog](const Axis &axis, QDoubleSpinBox **minimum, QDoubleSpinBox **maximum) {
        auto *row = new QHBoxLayout;
        *minimum = new QDoubleSpinBox(&dialog);
        *maximum = new QDoubleSpinBox(&dialog);
        for (QDoubleSpinBox *box : {*minimum, *maximum}) {
            box->setRange(-1e9, 1e9);
            box->setDecimals(3);
        }
        (*minimum)->setValue(axis.minimum);
        (*maximum)->setValue(axis.maximum);
        row->addWidget(*minimum);
        row->addWidget(new QLabel(QStringLiteral("~"), &dialog));
        row->addWidget(*maximum);
        return row;
    };
    QDoubleSpinBox *xMin = nullptr;
    QDoubleSpinBox *xMax = nullptr;
    QDoubleSpinBox *yMin = nullptr;
    QDoubleSpinBox *yMax = nullptr;
    QHBoxLayout *xRow = rangeRow(m_x, &xMin, &xMax);
    QHBoxLayout *yRow = rangeRow(m_y, &yMin, &yMax);

    auto *decimals = new QSpinBox(&dialog);
    decimals->setRange(0, 6);
    decimals->setValue(m_decimals);
    auto *deadZone = new QSpinBox(&dialog);
    deadZone->setRange(0, 90);
    deadZone->setSuffix(tr(" %"));
    deadZone->setValue(int(std::lround(m_deadZone * 100.0)));
    deadZone->setToolTip(tr("推动幅度小于此值时视为未推动(发送中间值)。手部抖动或回中不准时可适当调大"));
    auto *interval = new QSpinBox(&dialog);
    interval->setRange(20, 2000);
    interval->setSuffix(tr(" ms"));
    interval->setValue(m_intervalMs);
    interval->setToolTip(tr("拖动时最多多久发一条，值没变不发"));
    auto *center = new QCheckBox(tr("松开时自动回中并发送中值"), &dialog);
    center->setChecked(m_returnToCenter);

    auto *note = new QLabel(tr("命令里写 ${x}、${y}，发送时换成摇杆的值。往右、往上是最大值，正中间是两个量程的中间"),
                            &dialog);
    note->setProperty("role", "hint");
    note->setWordWrap(true);
    HelpText::attach(note);
    auto *error = new QLabel(&dialog);
    error->setProperty("role", "hintError");
    error->hide();

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        if (xMax->value() == xMin->value() || yMax->value() == yMin->value()) {
            error->setText(tr("量程两头不能一样"));
            error->show();
            return;
        }
        dialog.accept();
    });

    auto *form = new QFormLayout(&dialog);
    form->addRow(note);
    form->addRow(tr("命令"), command);
    form->addRow(tr("行尾"), ending);
    form->addRow(tr("X 量程"), xRow);
    form->addRow(tr("Y 量程"), yRow);
    form->addRow(tr("小数位数"), decimals);
    form->addRow(tr("死区"), deadZone);
    form->addRow(tr("发送间隔"), interval);
    form->addRow(QString(), center);
    form->addRow(error);
    form->addRow(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return;

    m_command = command->text().trimmed();
    m_lineEnding = ending->currentData().toByteArray();
    m_x = {xMin->value(), xMax->value()};
    m_y = {yMin->value(), yMax->value()};
    m_decimals = decimals->value();
    m_deadZone = deadZone->value() / 100.0;
    m_intervalMs = interval->value();
    m_returnToCenter = center->isChecked();
    m_pad->setDeadZone(m_deadZone);
    m_lastSent.clear();
    refreshToolTip();
}

// 保存：{"command": "JOY ${x} ${y}", "lineEnding": "\r\n", "xMin": -100, "xMax": 100, "yMin": -100, "yMax": 100,
//        "decimals": 0, "deadZone": 0.1, "intervalMs": 100, "returnToCenter": true}
// 把手的位置不存：重启后在中间，不会自己发
QJsonObject JoystickTile::saveSettings() const
{
    return {
        {"command", m_command},
        {"lineEnding", QString::fromLatin1(m_lineEnding)},
        {"xMin", m_x.minimum},
        {"xMax", m_x.maximum},
        {"yMin", m_y.minimum},
        {"yMax", m_y.maximum},
        {"decimals", m_decimals},
        {"deadZone", m_deadZone},
        {"intervalMs", m_intervalMs},
        {"returnToCenter", m_returnToCenter},
    };
}

void JoystickTile::loadSettings(const QJsonObject &settings)
{
    m_command = settings.value("command").toString(m_command);
    m_lineEnding = settings.value("lineEnding").toString(QStringLiteral("\r\n")).toLatin1();
    m_x = {settings.value("xMin").toDouble(-100.0), settings.value("xMax").toDouble(100.0)};
    m_y = {settings.value("yMin").toDouble(-100.0), settings.value("yMax").toDouble(100.0)};
    if (m_x.minimum == m_x.maximum)
        m_x = {};
    if (m_y.minimum == m_y.maximum)
        m_y = {};
    m_decimals = qBound(0, settings.value("decimals").toInt(0), 6);
    m_deadZone = qBound(0.0, settings.value("deadZone").toDouble(0.1), 0.9);
    m_intervalMs = qBound(20, settings.value("intervalMs").toInt(100), 2000);
    m_returnToCenter = settings.value("returnToCenter").toBool(true);
    m_pad->setDeadZone(m_deadZone);
    m_pad->setPosition({});
    m_lastSent.clear();
    refreshToolTip();
}
