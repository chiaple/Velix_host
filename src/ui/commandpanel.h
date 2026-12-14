#pragma once

#include <QHash>
#include <QList>
#include <QPoint>
#include <QPointer>
#include <QSet>
#include <QWidget>

#include <functional>

#include "comm/modbus.h"

class ElidedLabel;
class QFrame;
class QLabel;
class QPushButton;
class QScrollArea;
class QVBoxLayout;
class CommandLoop;
class CommandStore;

// 自定义指令列表(侧边栏的「指令」标签)，跟 VOFA 的"命令"一样：常用的命令存下来，点「发送」就发。
//   - 「＋ 新建指令」：起名字、填内容，选文本还是十六进制，可以填分组和循环间隔
//   - 每条：左边 ⠿ 按住拖动排序(可以拖进别的组)；右边 循环、发送、⚙ 修改、✕ 删除
//   - 有分组时按组分段，组标题点一下折叠 / 展开，右键改名或解散
// 只负责显示和编辑，指令存在 CommandStore 里；真正发送由主窗口接 sendRequested / loopSendRequested 去做
class CommandPanel : public QWidget
{
    Q_OBJECT

public:
    explicit CommandPanel(CommandStore *store, QWidget *parent = nullptr);

    // 发送一条指令(列表里的「发送」、命令行的「指令」菜单都走这里)。内容是空的或写错了就打开修改
    void send(const QString &id);

    // 停掉所有循环发送(断开连接时主窗口调用)
    void stopAllLoops();
    void rebaseModbusCommands(int from, int to);
    CommandLoop *loop() const { return m_loop; }
    // Modbus 指令的表单里列哪些测点(主窗口接到 Modbus 连接的读取列表)
    void setModbusPoints(std::function<QList<Modbus::Point>()> points, std::function<int()> base = {})
    {
        m_modbusPoints = std::move(points);
        m_modbusBase = std::move(base);
    }

signals:
    // shown 是命令行里显示的样子：文本指令显示文字，十六进制指令显示 "AA 55 01"
    void sendRequested(const QByteArray &data, const QString &shown);
    // 循环发送到点了。跟 sendRequested 分开：流程运行时手动发送要弹窗确认，循环发送不能每次都弹
    void loopSendRequested(const QByteArray &data, const QString &shown);

protected:
    // 事件过滤器：拖动把手 ⠿ 和组标题的鼠标事件在这里处理(见 commandpanel.cpp)
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    std::function<QList<Modbus::Point>()> m_modbusPoints;
    std::function<int()> m_modbusBase;
    // 列表里的一项：组标题或者一条指令。拖动时按它们的位置算放到哪
    struct Entry
    {
        QWidget *widget = nullptr;
        QString group;
        QString id;  // 空 = 组标题
    };
    // 拖动松手时放到哪：group 组里 beforeId 前面(空 = 组的最后)
    struct DropTarget
    {
        QString group;
        QString beforeId;
        QWidget *highlight = nullptr;  // 放进折叠的组时，高亮那个组标题
        int lineY = -1;                // 插入线画在哪(列表坐标)，-1 不画
    };

    void rebuild();  // 指令有变化就把列表整个重做一遍，几十条以内很快，比逐条增删简单
    // 拖动换了顺序：已有的行不删不重建，只在列表里挪位置(重建几十行要给每个控件套一遍样式表，
    // macOS 上开着毛玻璃时松手会卡一下)。分组的标题对不上(拖空了一个组)时返回 false，照样整个重做
    bool reorderRows();
    QWidget *createRow(int index);
    QWidget *createGroupHeader(const QString &group, int count);
    void edit(const QString &id);  // id 为空表示新建
    void remove(const QString &id);
    void loopTriggered(const QString &id);
    void refreshLoopButtons();
    void groupMenu(const QString &group, const QPoint &globalPos);

    DropTarget dropTargetAt(int y) const;  // y：列表里的坐标
    void showDropTarget(const DropTarget &target);
    void finishDrag(bool drop, const QPoint &globalPos = {});  // globalPos：松手的位置(屏幕坐标)

    CommandStore *m_store;
    CommandLoop *m_loop;
    QWidget *m_list;       // 滚动区里装所有行的那个控件
    QVBoxLayout *m_rows;   // 组标题和指令一行一行排，最后是个弹簧
    QScrollArea *m_scroll;
    QLabel *m_hint;        // 没有指令时的说明
    QFrame *m_dropLine;    // 拖动时表示"放在这里"的一条蓝线

    QList<Entry> m_entries;
    QHash<QString, ElidedLabel *> m_modbusLabels;
    bool m_rebaseOnly = false;
    QHash<QString, QPushButton *> m_loopButtons;  // 指令编号 → 它那一行的「循环」按钮
    QSet<QString> m_collapsed;                    // 折叠起来的组(只在这次运行里记着)

    // 拖动中的状态。QPointer：指向的控件被删掉后自动变成空指针，不会变成野指针
    QString m_dragId;
    QPoint m_dragStart;
    bool m_dragging = false;
    QPointer<QWidget> m_dragRow;
    bool m_reorderOnly = false;  // 这次 changed 是拖动换顺序引起的：rebuild 先试 reorderRows
    QPointer<QWidget> m_highlighted;
};
