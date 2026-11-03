#pragma once

#include <QHash>
#include <QObject>
#include <QString>

class CommandStore;
class QTimer;

// 指令的循环发送：每条指令一个定时器，按指令里的 intervalMs 隔一段时间发一次。
// 跟单片机里开一个周期定时器、在中断里置标志一样，只是这里定时器到点了发 triggered 信号，
// 由侧边栏的指令列表去真正发送。
//
// 开没开循环只放在内存里，不存进文件：重启程序后都是停的，免得一连上设备就自己开始狂发命令。
// 指令删掉了自动停；改了间隔，正在循环的马上换成新间隔
class CommandLoop : public QObject
{
    Q_OBJECT

public:
    explicit CommandLoop(CommandStore *store, QObject *parent = nullptr);

    bool isRunning(const QString &id) const { return m_timers.contains(id); }
    int runningCount() const { return int(m_timers.size()); }

    // 开始循环：马上发一次，然后每隔 intervalMs 发一次。已经在循环就什么也不做
    void start(const QString &id);
    void stop(const QString &id);
    void stopAll();
    void toggle(const QString &id) { isRunning(id) ? stop(id) : start(id); }

signals:
    void triggered(const QString &id);  // 到点了，该发这条指令了
    void runningChanged();              // 有指令开始或停止循环(界面刷新「循环」按钮)

private:
    void storeChanged();

    CommandStore *m_store;
    QHash<QString, QTimer *> m_timers;  // 指令编号 → 它的定时器
};
