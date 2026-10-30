#include "ui/overlayscrollbar.h"

#include <QAbstractScrollArea>
#include <QEvent>

OverlayScrollBar::OverlayScrollBar(QAbstractScrollArea *area)
    : QScrollBar(Qt::Vertical, area)  // 父控件是滚动区本身(不是里面的画布)，所以不跟着内容一起滚走
    , m_area(area)
{
    setObjectName(QStringLiteral("overlayScrollBar"));

    // 自带的滚动条永远不显示，也就不会占宽度。它还在，滚轮、键盘照样通过它滚动
    area->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    QScrollBar *inner = area->verticalScrollBar();

    // 两条互相同步。setValue 值没变时不发信号，所以不会你改我、我改你一直绕圈
    connect(inner, &QScrollBar::rangeChanged, this, &OverlayScrollBar::syncRange);
    connect(inner, &QScrollBar::valueChanged, this, &QScrollBar::setValue);
    connect(this, &QScrollBar::valueChanged, inner, &QScrollBar::setValue);
    syncRange(inner->minimum(), inner->maximum());

    // 滚动区大小变了(窗口缩放、侧边栏收起)：重新贴到右边
    area->installEventFilter(this);
    place();
}

void OverlayScrollBar::syncRange(int min, int max)
{
    QScrollBar *inner = m_area->verticalScrollBar();
    setRange(min, max);
    setPageStep(inner->pageStep());  // 一页多高决定把手多长
    setSingleStep(inner->singleStep());
    setValue(inner->value());
    setVisible(max > min);  // 放得下就不显示
    raise();                // 压在画布上面
}

void OverlayScrollBar::place()
{
    const int width = sizeHint().width();  // 宽度由 theme.qss 里的 QScrollBar:vertical 定
    setGeometry(m_area->width() - width, 0, width, m_area->height());
    raise();
}

bool OverlayScrollBar::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_area && event->type() == QEvent::Resize)
        place();
    return QScrollBar::eventFilter(watched, event);
}
