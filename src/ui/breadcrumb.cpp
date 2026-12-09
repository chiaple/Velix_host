#include "ui/breadcrumb.h"
#include "ui/theme.h"

#include <QEvent>
#include <QLabel>
#include <QMenu>
#include <QToolButton>

Breadcrumb::Breadcrumb(QWidget *parent) : QWidget(parent), m_more(new QToolButton(this)), m_plain(new QLabel(this))
{
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_more->setText(QStringLiteral("…"));
    m_more->setProperty("role", "breadcrumb");
    m_more->setToolTip(tr("更多上级文件夹"));
    m_more->setFocusPolicy(Qt::NoFocus);
    m_more->hide();
    connect(m_more, &QToolButton::clicked, this, [this] {
        // 收起来的几级：近的在上
        QMenu menu(this);
        for (int i = int(m_buttons.size()) - 1; i >= 0; --i) {
            if (m_buttons.at(i)->isHidden())
                menu.addAction(m_names.at(i), this, [this, i] { emit activated(i); });
        }
        menu.exec(m_more->mapToGlobal(QPoint(0, m_more->height())));
    });
    m_plain->setProperty("role", "commandName");
    m_plain->hide();
}

void Breadcrumb::clear()
{
    qDeleteAll(m_buttons);
    qDeleteAll(m_separators);
    m_buttons.clear();
    m_separators.clear();
    m_names.clear();
}

void Breadcrumb::setPath(const QString &root, const QStringList &segments)
{
    const QStringList names = QStringList{root} + segments;
    if (names == m_names)
        return;
    clear();
    m_names = names;
    m_plain->hide();
    for (int i = 0; i < m_names.size(); ++i) {
        auto *separator = new QLabel(QStringLiteral("›"), this);  // 「…」也要一个，所以每段一个
        separator->setProperty("role", "breadcrumbSeparator");
        m_separators.append(separator);
        auto *button = new QToolButton(this);
        button->setText(m_names.at(i));
        button->setProperty("role", "breadcrumb");
        button->setProperty("current", i == m_names.size() - 1);
        button->setFocusPolicy(Qt::NoFocus);
        connect(button, &QToolButton::clicked, this, [this, i] { emit activated(i); });
        button->show();
        m_buttons.append(button);
    }
    setToolTip(text());
    relayout();
}

void Breadcrumb::setText(const QString &text)
{
    clear();
    m_more->hide();
    m_plain->setText(text);
    m_plain->show();
    setToolTip(text);
    relayout();
}

QString Breadcrumb::text() const
{
    return m_names.isEmpty() ? m_plain->text() : m_names.join(QStringLiteral(" / "));
}

int Breadcrumb::depthAt(const QPoint &pos) const
{
    for (int i = 0; i < m_buttons.size(); ++i) {
        QToolButton *button = m_buttons.at(i);
        if (!button->isHidden() && button->geometry().contains(pos))
            return i;
    }
    return -1;
}

void Breadcrumb::setDropDepth(int depth)
{
    for (int i = 0; i < m_buttons.size(); ++i) {
        QToolButton *button = m_buttons.at(i);
        const bool target = i == depth;
        if (button->property("dropTarget").toBool() != target) {
            button->setProperty("dropTarget", target);
            Theme::repolish(button);
        }
    }
}

QSize Breadcrumb::sizeHint() const
{
    int width = 0;
    int height = m_more->sizeHint().height();
    if (m_names.isEmpty()) {
        width = m_plain->sizeHint().width();
    } else {
        for (QToolButton *button : m_buttons)
            width += button->sizeHint().width();
        for (int i = 1; i < m_separators.size(); ++i)
            width += m_separators.at(i)->sizeHint().width();
    }
    return {width, height};
}

QSize Breadcrumb::minimumSizeHint() const
{
    // 至少放得下「… › 」加当前位置的两三个字(按真实按钮算，含内边距)
    const QFontMetrics metrics = m_more->fontMetrics();
    const int padding = m_more->sizeHint().width() - metrics.horizontalAdvance(QStringLiteral("…"));
    const int separator = m_separators.isEmpty() ? metrics.horizontalAdvance(QStringLiteral("›")) + 2
                                                 : m_separators.first()->sizeHint().width();
    return {m_more->sizeHint().width() + separator + padding + metrics.horizontalAdvance(QStringLiteral("文件…")),
            m_more->sizeHint().height()};
}

void Breadcrumb::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    relayout();
}

void Breadcrumb::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::StyleChange || event->type() == QEvent::FontChange)
        relayout();
}

void Breadcrumb::relayout()
{
    const int h = height();
    if (m_names.isEmpty()) {
        m_more->hide();
        m_plain->setText(m_plain->fontMetrics().elidedText(toolTip(), Qt::ElideRight, width()));
        m_plain->setGeometry(0, 0, width(), h);
        return;
    }
    const int count = int(m_buttons.size());
    QList<int> widths;
    for (int i = 0; i < count; ++i) {
        m_buttons[i]->setText(m_names.at(i));
        widths.append(m_buttons.at(i)->sizeHint().width());
    }
    const int separatorWidth = m_separators.first()->sizeHint().width();
    const int moreWidth = m_more->sizeHint().width();
    // 放不下就先把中间几级收进「…」(从第一级起)，还不行再收根；最后一段(当前位置)一直显示
    QList<bool> hidden(count, false);
    QList<int> order;
    for (int i = 1; i < count - 1; ++i)
        order.append(i);
    if (count > 1)
        order.append(0);
    const auto total = [&] {
        int sum = 0;
        bool more = false;
        for (int i = 0; i < count; ++i) {
            if (hidden.at(i)) {
                if (more)
                    continue;
                more = true;
                sum += moreWidth;
            } else {
                sum += widths.at(i);
            }
            if (i > 0)
                sum += separatorWidth;
        }
        return sum;
    };
    for (int i : order) {
        if (total() <= width())
            break;
        hidden[i] = true;
    }
    // 还放不下：最后一段省略显示
    if (total() > width()) {
        QToolButton *last = m_buttons.last();
        const int padding = widths.last() - last->fontMetrics().horizontalAdvance(m_names.last());
        const int spare = qMax(padding + last->fontMetrics().horizontalAdvance(QStringLiteral("…")),
                               widths.last() - (total() - width()));
        // 地方够就省略中间(名字结尾常有区分)，很窄时只留开头几个字
        const int room = spare - padding;
        const bool narrow = room < last->fontMetrics().horizontalAdvance(QStringLiteral("文件夹名…"));
        last->setText(last->fontMetrics().elidedText(m_names.last(), narrow ? Qt::ElideRight : Qt::ElideMiddle, room));
        widths.last() = spare;
    }

    int x = 0;
    const auto place = [&](QWidget *widget, int w) {
        widget->setGeometry(x, 0, w, h);
        widget->show();
        x += w;
    };
    bool morePlaced = false;
    for (int i = 0; i < count; ++i) {
        QLabel *separator = m_separators.at(i);
        if (hidden.at(i)) {
            m_buttons.at(i)->hide();
            if (morePlaced) {
                separator->hide();
                continue;
            }
            morePlaced = true;
            if (x > 0)
                place(separator, separatorWidth);
            else
                separator->hide();
            place(m_more, moreWidth);
            continue;
        }
        if (x > 0)
            place(separator, separatorWidth);
        else
            separator->hide();
        place(m_buttons.at(i), widths.at(i));
    }
    if (!morePlaced)
        m_more->hide();
}
