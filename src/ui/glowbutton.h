#pragma once

#include <QColor>
#include <QPushButton>

class QVariantAnimation;

// 会发光的按钮：在普通按钮上面叠画一圈光(边框 + 从四边往里渐淡的内发光)，亮度缓慢一明一暗("呼吸")。
// 光画在按钮自己的范围里，不会像外发光阴影那样被旁边的布局裁掉一半。
// 用在工作台底部的「Δt」上：设的间隔跟实测对不上时发光，差得越多越红
class GlowButton : public QPushButton
{
    Q_OBJECT

public:
    explicit GlowButton(QWidget *parent = nullptr);

    // 发光颜色；传无效颜色(QColor())就不发光
    void setGlowColor(const QColor &color);
    QColor glowColor() const { return m_color; }

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    QColor m_color;
    double m_breath = 1.0;            // 呼吸的亮度，0.45 ~ 1 之间来回变
    QVariantAnimation *m_animation;   // 驱动呼吸的动画，只在发光时跑
};
