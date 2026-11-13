#include "ui/pageclosecommand.h"
#include <QStackedWidget>
#include <QTabBar>

PageCloseCommand::PageCloseCommand(QTabBar *tabs, QStackedWidget *pages, int index, std::function<void()> changed)
    : m_tabs(tabs), m_pages(pages), m_page(pages->widget(index)), m_index(index), m_changed(std::move(changed))
{
    setText(QObject::tr("关闭页面"));
}
PageCloseCommand::~PageCloseCommand()
{
    // 历史淘汰时，只回收仍然关闭的页面；已撤销恢复的页面继续由工作台持有。
    if (m_page && (!m_pages || m_pages->indexOf(m_page) < 0)) delete m_page;
}
void PageCloseCommand::redo()
{
    if (!m_tabs || !m_pages || !m_page || m_pages->count() <= 1) return;
    const int index = m_pages->indexOf(m_page);
    if (index < 0) return;
    m_index = index; m_name = m_tabs->tabText(index);
    m_page->hide(); // 先结束正在按住的控件，再从工作台移除。
    m_pages->removeWidget(m_page);
    m_tabs->removeTab(index);
    if (m_changed) m_changed();
    QWidget *focus = m_tabs && m_tabs->isVisible() ? static_cast<QWidget *>(m_tabs.data()) : m_pages.data();
    if (focus) focus->setFocus(Qt::OtherFocusReason);
}
void PageCloseCommand::undo()
{
    if (!m_tabs || !m_pages || !m_page || m_pages->indexOf(m_page) >= 0) return;
    const int index = qBound(0, m_index, m_pages->count());
    m_pages->insertWidget(index, m_page);
    m_tabs->insertTab(index, m_name);
    m_tabs->setCurrentIndex(index);
    m_pages->setCurrentIndex(index);
    m_page->show();
    if (m_changed) m_changed();
    QWidget *focus = m_tabs && m_tabs->isVisible() ? static_cast<QWidget *>(m_tabs.data()) : m_pages.data();
    if (focus) focus->setFocus(Qt::OtherFocusReason);
}
