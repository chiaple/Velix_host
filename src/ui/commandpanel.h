#pragma once

#include <QWidget>

class QLabel;
class QScrollArea;
class QVBoxLayout;
class CommandStore;

// 自定义指令列表(侧边栏的「指令」标签)，跟 VOFA 的"命令"一样：常用的命令存下来，点「发送」就发。
//   - 「＋ 新建指令」：起名字、填内容，选文本还是十六进制
//   - 每条右边：发送、⚙ 修改、✕ 删除
// 只负责显示和编辑，指令存在 CommandStore 里；真正发送由主窗口接 sendRequested 去做
class CommandPanel : public QWidget
{
    Q_OBJECT

public:
    explicit CommandPanel(CommandStore *store, QWidget *parent = nullptr);

    // 发送一条指令(列表里的「发送」、命令行的「指令」菜单都走这里)。内容是空的或写错了就打开修改
    void send(const QString &id);

signals:
    // shown 是命令行里显示的样子：文本指令显示文字，十六进制指令显示 "AA 55 01"
    void sendRequested(const QByteArray &data, const QString &shown);

private:
    void rebuild();  // 指令有变化就把列表整个重做一遍，几十条以内很快，比逐条增删简单
    QWidget *createRow(int index);
    void edit(const QString &id);  // id 为空表示新建
    void remove(const QString &id);

    CommandStore *m_store;
    QVBoxLayout *m_rows;   // 一条指令一行，最后是个弹簧
    QScrollArea *m_scroll;
    QLabel *m_hint;        // 没有指令时的说明
};
