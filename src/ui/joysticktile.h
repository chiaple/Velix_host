#pragma once

#include <QPointF>
#include <QWidget>

#include "ui/tile.h"

class QTimer;

// 摇杆的面板：一块方形区域，中间一个圆把手，按住拖动；位置是 -1 ~ 1 的 (x, y)，往右、往上是正
class JoystickPad : public QWidget
{
    Q_OBJECT

public:
    explicit JoystickPad(QWidget *parent = nullptr);

    QPointF position() const { return m_position; }
    void setPosition(const QPointF &position);  // 不发信号(读布局、松手回中时用)
    bool isDragging() const { return m_dragging; }
    void setDeadZone(double ratio) { m_deadZone = ratio; update(); }  // 中间画一圈死区，好知道推多少才动

signals:
    void moved(const QPointF &position);  // 用户拖动了
    void released();

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;

private:
    QRectF padRect() const;
    QPointF positionAt(const QPointF &pixel) const;

    QPointF m_position;
    bool m_dragging = false;
    double m_deadZone = 0.0;
};

// 摇杆控件：拖动把手，把 X、Y 两个值填进命令发给设备，比如命令 "JOY ${x} ${y}"，推到右上角发 "JOY 100 100"。
// 遥控小车、云台、两轴电机调试用。量程、小数位数、死区、命令、行尾在右键「设置…」里改。
//
// 什么时候发：拖动时最多每「发送间隔」(默认 100 ms)一条，值没变不发；
// 松手回中(默认开)：松手时把手回到中间，再发一次中间值，设备不会停在最后那个位置上
class JoystickTile : public Tile
{
    Q_OBJECT

public:
    explicit JoystickTile(const QString &title, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("joystick"); }
    QSize defaultGridSize() const override { return {50, 44}; }
    QSize minimumGridSize() const override { return {30, 30}; }

    struct Axis
    {
        double minimum = -100.0;
        double maximum = 100.0;
    };
    // 面板位置(-1 ~ 1)换成发出去的值：先扣掉死区(死区里是 0，外面从 0 重新均匀铺到 ±1)，
    // 再按量程换算(-1 → 最小值，0 → 中间，1 → 最大值)
    static double valueOf(double position, double deadZone, const Axis &axis);
    QString payloadText() const;  // 按现在的位置填好的命令(不带行尾)

protected:
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;
    void fillContextMenu(QMenu *menu) override;

private:
    void send(bool force);
    void refreshToolTip();

    JoystickPad *m_pad;
    QTimer *m_sendTimer;
    Axis m_x;
    Axis m_y;
    int m_decimals = 0;
    double m_deadZone = 0.1;  // 0 ~ 0.9：推不到这么远算没推
    bool m_returnToCenter = true;
    int m_intervalMs = 100;
    QString m_command = QStringLiteral("JOY ${x} ${y}");
    QByteArray m_lineEnding = "\r\n";
    QString m_lastSent;  // 上次发出去的(没变就不重复发)
};
