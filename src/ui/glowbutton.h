#pragma once

#include <QColor>
#include <QPushButton>

#include <functional>

class QTimer;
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

    // 悬停提示由 provider 现算(比如要写当时的实测值)，提示开着时每半秒重算一次、原地更新文字。
    // 不用定时 setToolTip：定时改提示文字，刚弹出来的提示可能被刷掉
    void setToolTipProvider(std::function<QString()> provider) { m_toolTipProvider = std::move(provider); }

protected:
    void paintEvent(QPaintEvent *event) override;
    bool event(QEvent *event) override;

private:
    QColor m_color;
    double m_breath = 1.0;            // 呼吸的亮度，0.45 ~ 1 之间来回变
    QVariantAnimation *m_animation;   // 驱动呼吸的动画，只在发光时跑
    std::function<QString()> m_toolTipProvider;
    QTimer *m_toolTipTimer;           // 提示开着时定时刷新文字
    QPoint m_toolTipPos;              // 提示弹出的位置(屏幕坐标)，刷新时原地更新
};
