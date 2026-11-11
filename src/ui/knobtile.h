#pragma once

#include <QAbstractSlider>

#include "ui/slidertile.h"

// 旋钮：一段 270° 的圆弧，转过的部分是强调色，上面一个圆点指着现在的位置。
// 按住绕着圆心转，或者点一下以后用滚轮、方向键调。
// 继承 QAbstractSlider(QSlider 的父类)：取值范围、「拖动中 / 松手」这些信号都是现成的，只用自己画、自己处理鼠标
class KnobView : public QAbstractSlider
{
    Q_OBJECT

public:
    explicit KnobView(QWidget *parent = nullptr);
    QSize sizeHint() const override { return {72, 72}; }
    QSize minimumSizeHint() const override { return {40, 40}; }

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;

private:
    QRectF dialRect() const;  // 圆弧所在的正方形(控件中间最大的那一块)
    // 鼠标在 pos 时对应第几档；落在下面 90° 的缺口里返回 -1(不知道该算最小还是最大，不动)
    int positionAt(const QPointF &pos) const;
};

// 旋钮控件：跟滑条控件一模一样的用法(量程、步长、命令里写 ${value}、绑定指令或保留值变量、
// 松手才发 / 拖动时也发)，只是把滑条换成旋钮，比滑条更有仪表感，占的地方也更方
class KnobTile : public SliderTile
{
    Q_OBJECT

public:
    explicit KnobTile(const QString &title, CommandStore *commands, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("knob"); }
    QSize defaultGridSize() const override { return {40, 32}; }
    QSize minimumGridSize() const override { return {30, 24}; }  // 名字一行 + 旋钮 + 数值框一行

protected:
    QString settingsTitle() const override { return tr("旋钮设置"); }
};
