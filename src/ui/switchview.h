#pragma once

#include <QAbstractButton>

class QVariantAnimation;

// 拨动开关：一条圆角的槽，里面一个圆钮，开的时候圆钮在右边、槽变成强调色，切换时圆钮滑过去。
// 继承 QAbstractButton(Qt 所有按钮的基类)：点击、键盘空格、clicked 信号它都管好了，这里只管画。
// 没用它自带的"勾选"(checkable)：有的地方点了不能马上翻过去(比如开关控件跟着通道走)，所以开 / 关自己记。
// 默认 48×26(工作台的开关控件)，小一点的地方(规则卡片)用 setFixedSize 改，画的时候按实际大小来
class SwitchView : public QAbstractButton
{
    Q_OBJECT

public:
    explicit SwitchView(QWidget *parent = nullptr);

    bool isOn() const { return m_on; }
    void setOn(bool on);  // 圆钮滑过去(动画)

protected:
    void paintEvent(QPaintEvent *event) override;
    void enterEvent(QEnterEvent *event) override;  // 鼠标移进移出时边框颜色要变
    void leaveEvent(QEvent *event) override;

private:
    QVariantAnimation *m_animation;
    bool m_on = false;
    double m_position = 0.0;  // 圆钮现在的位置：0 = 最左(关)，1 = 最右(开)
};
