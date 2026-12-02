#include "ui/connectionpopover.h"
#include "ui/theme.h"

#include <QApplication>
#include <QGraphicsDropShadowEffect>
#include <QIcon>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QStyle>
#include <QStyleOptionButton>

ConnectionChip::ConnectionChip(QWidget *parent)
    : QPushButton(parent)
{
    setObjectName(QStringLiteral("connectionChip"));
    setFixedWidth(260);
}

void ConnectionChip::setFullText(const QString &text)
{
    m_fullText = text;
    setToolTip(tr("%1\n点一下选择连接方式、改参数").arg(text));
    updateElided();
}

void ConnectionChip::resizeEvent(QResizeEvent *event)
{
    QPushButton::resizeEvent(event);
    updateElided();
}

void ConnectionChip::updateElided()
{
    // 左右内边距 + 右边箭头的位置(theme.qss 里 QPushButton#connectionChip 的 padding)
    const int available = width() - 44;
    setText(fontMetrics().elidedText(m_fullText, Qt::ElideRight, qMax(20, available)));
}

void ConnectionChip::paintEvent(QPaintEvent *event)
{
    QPushButton::paintEvent(event);
    QPainter painter(this);
    const QRect arrow(width() - 22, (height() - 6) / 2, 10, 6);
    QIcon(QStringLiteral(":/style/chevron-down.svg")).paint(&painter, arrow);
}

ConnectionPopover::ConnectionPopover(QWidget *window)
    : QFrame(window)
{
    setObjectName(QStringLiteral("connectionPopover"));
    setAttribute(Qt::WA_StyledBackground);
    auto *shadow = new QGraphicsDropShadowEffect(this);
    shadow->setBlurRadius(24);
    shadow->setOffset(0, 6);
    setGraphicsEffect(shadow);
    hide();
}

void ConnectionPopover::popUp(QWidget *anchor)
{
    // 阴影颜色每次弹出时按当前主题取(白天浅一点、夜间深一点，见 colors.json)，切换主题后跟着变
    if (auto *shadow = qobject_cast<QGraphicsDropShadowEffect *>(graphicsEffect()))
        shadow->setColor(Theme::color(QStringLiteral("popoverShadow")));
    m_anchor = anchor;
    reposition();
    show();
    raise();
    qApp->installEventFilter(this);
    // 第一个能输入的地方拿到焦点，键盘直接能用
    focusNextChild();
}

void ConnectionPopover::reposition()
{
    if (!m_anchor)
        return;
    adjustSize();
    QWidget *window = parentWidget();
    // 用屏幕坐标换算：工具栏在 macOS 上可能跟标题栏合在一起，不一定是窗口内容的子控件
    QPoint at = window->mapFromGlobal(m_anchor->mapToGlobal(QPoint(0, m_anchor->height() + 6)));
    at.setX(qBound(8, at.x(), qMax(8, window->width() - width() - 8)));
    move(at);
}

void ConnectionPopover::hideEvent(QHideEvent *event)
{
    qApp->removeEventFilter(this);
    QFrame::hideEvent(event);
    emit hidden();
}

bool ConnectionPopover::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) {
        auto *widget = qobject_cast<QWidget *>(watched);
        // 下拉框展开着时 Esc 先收下拉列表；对话框里的 Esc 归对话框
        if (widget && widget->window() == window() && isAncestorOf(widget)) {
            hide();
            return true;
        }
    }
    // 窗口大小变了(工具栏的按钮可能挪了位置)：跟着按钮走
    if (event->type() == QEvent::Resize && watched == window())
        reposition();
    if (event->type() == QEvent::MouseButtonPress) {
        auto *widget = qobject_cast<QWidget *>(watched);
        // 只管主窗口里的点击：下拉列表、对话框、选文件窗口是别的窗口，点它们不收起
        if (widget && widget->window() == window() && widget != this && !isAncestorOf(widget)
            && widget != m_anchor && !(m_anchor && m_anchor->isAncestorOf(widget))) {
            hide();
        }
    }
    return QFrame::eventFilter(watched, event);
}
