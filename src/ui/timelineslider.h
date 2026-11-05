#pragma once

#include <QWidget>

// 时间轴的滑条：整条滑轨代表缓冲区里的全部数据，滑块的长度是正在显示的那一段，位置是正在看哪一段。
// 自己画，不用 Qt 的滚动条：滚动条的滑块只能按整像素摆、整像素变长短，数据一直进来时滑块一顿一顿地缩短；
// 这里位置、长度都按小数算、抗锯齿画，变化是连续的。
// 单位都是「往回翻了多少帧」(back)：0 = 最新(滑块在最右)，maxBack = 最老(滑块在最左)
class TimelineSlider : public QWidget
{
    Q_OBJECT

public:
    explicit TimelineSlider(QWidget *parent = nullptr);

    // maxBack：最多能往回翻多少帧；page：一屏显示多少帧(决定滑块长度)；back：现在往回翻了多少帧。
    // 拖动中不管 back(滑块跟着鼠标)
    void setState(double maxBack, double page, double back);
    bool isDragging() const { return m_dragging; }

    QSize sizeHint() const override { return {200, 14}; }
    QSize minimumSizeHint() const override { return {60, 14}; }

signals:
    void dragged(double back);   // 拖滑块：拖到往回第几帧
    void released();             // 拖完松手
    void paged(double frames);   // 点滑轨上滑块外面：往那边翻一屏(正数往更早)

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    QRectF innerRect() const;               // 滑块能走的范围(滑轨里面留 2 像素边)
    QRectF thumbRect(double back) const;    // 往回翻 back 帧时滑块在哪
    double backAt(double thumbLeft) const;  // 滑块左边在 thumbLeft 时是往回第几帧

    double m_maxBack = 0.0;
    double m_page = 1.0;
    double m_back = 0.0;
    bool m_dragging = false;
    double m_dragBack = 0.0;     // 拖动中滑块在哪(跟着鼠标)
    double m_grabOffset = 0.0;   // 按下时鼠标离滑块左边多远：拖的时候滑块不会一下跳到鼠标正中
    bool m_hovered = false;      // 鼠标在滑块上
};
