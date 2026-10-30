#include "ui/overlayscrollbar.h"

#include <QAbstractScrollArea>
#include <QEvent>

OverlayScrollBar::OverlayScrollBar(QAbstractScrollArea *area, int gutter)
    : QScrollBar(Qt::Vertical)
    , m_area(area)
    , m_gutter(gutter)
{
    setObjectName(QStringLiteral("overlayScrollBar"));
    hide();

    // 自带的滚动条永远不显示，也就不会占宽度。它还在，滚轮、键盘照样通过它滚动
    area->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    QScrollBar *inner = area->verticalScrollBar();

    // 两条互相同步。setValue 值没变时不发信号，所以不会你改我、我改你一直绕圈
    connect(inner, &QScrollBar::rangeChanged, this, &OverlayScrollBar::syncRange);
    connect(inner, &QScrollBar::valueChanged, this, &QScrollBar::setValue);
    connect(this, &QScrollBar::valueChanged, inner, &QScrollBar::setValue);

    // 滚动区删掉(关闭页面)时自己也删掉：父控件是窗口，不会跟着滚动区一起删
    connect(area, &QObject::destroyed, this, &QObject::deleteLater);

    // 滚动区大小、位置变了(窗口缩放、拖分隔条)，或者显示 / 藏起来(切页面、收起工作台)：重新摆
    area->installEventFilter(this);
    syncRange(inner->minimum(), inner->maximum());
}

void OverlayScrollBar::syncRange(int min, int max)
{
    QScrollBar *inner = m_area->verticalScrollBar();
    setRange(min, max);
    setPageStep(inner->pageStep());  // 一页多高决定把手多长
    setSingleStep(inner->singleStep());
    setValue(inner->value());
    place();
}

void OverlayScrollBar::place()
{
    if (!m_area)
        return;
    // 缝在滚动区外面，滚动区自己的地方画不到那里，所以挂在整个窗口上，按窗口坐标摆。
    // 滚动区刚建好、还没放进窗口时 window() 是它自己，等放进去再挂
    QWidget *host = m_area->window();
    if (host == m_area)
        return;
    if (parentWidget() != host)
        setParent(host);  // setParent 之后控件是藏着的，下面按情况再显示

    // mapTo：把滚动区左上角换算成窗口里的坐标(跟单片机里"相对地址加基址"一个意思)
    const QPoint topLeft = m_area->mapTo(host, QPoint(0, 0));
    const int width = qMin(sizeHint().width(), m_gutter);  // 宽度由 theme.qss 里的 QScrollBar:vertical 定
    setGeometry(topLeft.x() + m_area->width() + (m_gutter - width) / 2, topLeft.y(), width, m_area->height());

    const bool wanted = maximum() > minimum() && m_area->isVisible();
    setVisible(wanted);
    if (wanted)
        raise();  // 压在分隔条上面
}

bool OverlayScrollBar::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_area) {
        switch (event->type()) {
        case QEvent::Resize:
        case QEvent::Move:
        case QEvent::Show:
        case QEvent::Hide:
            place();
            break;
        default:
            break;
        }
    }
    return QScrollBar::eventFilter(watched, event);
}
