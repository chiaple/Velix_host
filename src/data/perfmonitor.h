#pragma once

#include <QHash>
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
    quintptr source = 0;  // 哪一个(比如哪一个波形图)；0 = 按名字分
};

// source：同名的分开记(两个波形图画的是同一组通道，名字一样，各算各的)。
// 给了 source 时按它分，名字用最后一次的(通道改了名也还是同一个图)
void add(Kind kind, const QString &name, qint64 nsecs, const void *source = nullptr);
// 取出上次取到现在每个来源花的时间(从多到少)，并清零
QList<Usage> take();

// 每秒判断一次该不该提示卡顿：某一样一秒里占了 kBusyMsPerSecond 以上。
// 波形图要连着 kWaveformSeconds 秒都超过才算：缩放时间轴、纵轴跟着信号变、刚连上、切模式时
// 会整张重画零点几秒到一秒，帧率并没怎么掉，提示「一顿一顿」反而误导
class BusyJudge
{
public:
    static constexpr double kBusyMsPerSecond = 300.0;
    static constexpr int kWaveformSeconds = 3;
    // usage：这一秒取出来的(从多到少)，seconds：这一段多长。返回该提示的是第几项，不用提示返回 -1
    int pick(const QList<Usage> &usage, double seconds);

private:
    QHash<quintptr, int> m_streak;  // 每个波形图连着几秒超过了
};

// 主线程被一个事件卡住很久(见 StallWatchApplication)：记下来，主窗口一起提示
void reportStall(int ms, const QString &what);
struct Stall
{
    int ms = 0;
    QString what;
};
QList<Stall> takeStalls();

}  // namespace PerfMonitor
