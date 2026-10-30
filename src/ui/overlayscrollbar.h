#pragma once

#include <QScrollBar>

class QAbstractScrollArea;

// 浮在滚动区上面的竖直滚动条，不占地方(像 macOS 的滚动条)。
//
// 普通滚动条出现时要占掉十几像素宽，里面的内容跟着变窄。工作台的控件按画布宽度分 240 列，
// 画布一变窄所有控件都往左缩一点；控件多到超出一屏、或者拖动时冒出滚动条，整个布局就抖一下。
// 这里把滚动区自带的滚动条藏起来(藏起来照样能用滚轮滚)，另放一条盖在右边上，
// 跟自带的那条同步：范围、位置两边互相跟着变。内容放得下时这条也藏起来
class OverlayScrollBar : public QScrollBar
{
    Q_OBJECT

public:
    explicit OverlayScrollBar(QAbstractScrollArea *area);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void place();  // 贴着滚动区右边，跟它一样高
    void syncRange(int min, int max);

    QAbstractScrollArea *m_area;
};
