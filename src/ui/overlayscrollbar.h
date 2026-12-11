#pragma once

#include <QPointer>
#include <QScrollBar>

class QAbstractScrollArea;
class QEnterEvent;
class QTimer;

// 放在滚动区右边空白缝里的竖直滚动条，不占滚动区的宽度。
//
// 普通滚动条出现时要占掉十几像素宽，里面的内容跟着变窄。工作台的控件按画布宽度分 240 列，
// 画布一变窄所有控件都往左缩一点；控件多到超出一屏、或者拖动时冒出滚动条，整个布局就抖一下。
// 这里把滚动区自带的滚动条藏起来(藏起来照样能用滚轮滚)，另放一条在滚动区右边外面那条缝里
// (工作台和侧边栏之间、或者窗口右边的留白)，跟自带的那条同步：范围、位置两边互相跟着变。
// 内容放得下、或者滚动区看不见(切到别的页面、工作台收起)时自己藏起来
class OverlayScrollBar : public QScrollBar
{
    Q_OBJECT

public:
    // gutter：滚动区右边那条缝有多宽，滚动条放在缝的正中间
    OverlayScrollBar(QAbstractScrollArea *area, int gutter);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    void place();           // 摆到缝里、跟滚动区一样高，顺便决定显示不显示
    void syncRange(int min, int max);
    void showTemporarily();  // 滚动 / 拖动时露出来，停一会儿自动隐藏

    QPointer<QAbstractScrollArea> m_area;  // QPointer：指向的对象删掉后自动变成空指针，不会变成野指针
    QTimer *m_hideTimer;
    int m_gutter;
    bool m_temporary = false;
    bool m_hovered = false;
};
