#pragma once
#include <QUndoCommand>
#include <QPointer>
#include <QString>
#include <functional>
class QTabBar;
class QStackedWidget;
class QWidget;
// 保留同一个页面实例，配置、滚动位置和控件状态不会因撤销而重建。
class PageCloseCommand : public QUndoCommand
{
public:
    PageCloseCommand(QTabBar *tabs, QStackedWidget *pages, int index, std::function<void()> changed = {});
    ~PageCloseCommand() override;
    void undo() override;
    void redo() override;
private:
    QPointer<QTabBar> m_tabs;
    QPointer<QStackedWidget> m_pages;
    QPointer<QWidget> m_page;
    QString m_name;
    int m_index;
    std::function<void()> m_changed;
};
