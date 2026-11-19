#include "ui/elidedlabel.h"

#include <QEvent>

ElidedLabel::ElidedLabel(const QString &text, QWidget *parent) : QLabel(parent)
{
    // Preferred：空间够时按 sizeHint(整段文字)，不够时最窄缩到 minimumSizeHint
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    setTextFormat(Qt::PlainText);
    setFullText(text);
}

void ElidedLabel::setFullText(const QString &text)
{
    m_full = text;
    setToolTip(text);
    updateText();
    updateGeometry();
}

QSize ElidedLabel::sizeHint() const
{
    const QMargins margins = contentsMargins();
    return {fontMetrics().horizontalAdvance(m_full) + margins.left() + margins.right() + 2,
            QLabel::sizeHint().height()};
}

QSize ElidedLabel::minimumSizeHint() const
{
    return {fontMetrics().horizontalAdvance(QStringLiteral("W…")), QLabel::minimumSizeHint().height()};
}

void ElidedLabel::resizeEvent(QResizeEvent *event)
{
    QLabel::resizeEvent(event);
    updateText();
}

void ElidedLabel::changeEvent(QEvent *event)
{
    QLabel::changeEvent(event);
    // 样式表换了字体(加粗、字号)：按新字体重新截
    if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange)
        updateText();
}

void ElidedLabel::updateText()
{
    const QString elided = fontMetrics().elidedText(m_full, Qt::ElideRight, qMax(0, contentsRect().width()));
    if (elided != text())
        setText(elided);
}
