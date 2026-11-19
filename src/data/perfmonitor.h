#pragma once

#include <QList>
#include <QString>

// 主线程上谁在花时间：function 脚本、波形图画图、触发规则、流程。
// 各处把自己每次花的时间加进来，主窗口每秒取一次：某一个占得太多(界面会一顿一顿)就在状态栏提示是谁、怎么办。
// 只在主线程用(这些计算本来就都在主线程上)
namespace PerfMonitor {

enum class Kind { Function, Waveform, Rules, Flow };

struct Usage
{
    Kind kind;
    QString name;  // function 名、波形图标题、流程名；规则是空的
    double ms = 0.0;  // 这段时间里一共花了多少毫秒
};

void add(Kind kind, const QString &name, qint64 nsecs);
// 取出上次取到现在每个来源花的时间(从多到少)，并清零
QList<Usage> take();

// 主线程被一个事件卡住很久(见 StallWatchApplication)：记下来，主窗口一起提示
void reportStall(int ms, const QString &what);
struct Stall
{
    int ms = 0;
    QString what;
};
QList<Stall> takeStalls();

}  // namespace PerfMonitor
