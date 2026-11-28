#pragma once

#include <QApplication>
#include <QElapsedTimer>

#include <vector>

// 找出主线程被谁卡住：主线程处理某一个事件(定时器、排队调用的槽、重画、鼠标……)超过 kStallMs，
// 就在运行日志里记一行「主线程卡住 N ms：什么事件 → 交给了哪个对象」。
// 「界面刷新停顿」只说得出停了多久，说不出是谁占着主线程；有了这一行就知道该去查哪个控件、哪段代码。
//
// 事件里面又跑了一层事件循环的(弹出菜单、对话框 exec、拖放)不算：用户开着菜单本来就会等很久，
// 期间别的事件照常在里层处理，界面并没有卡。同一个慢事件里套着的慢事件(sendEvent 一层层往下)只记最里面那个
class StallWatchApplication : public QApplication
{
public:
    static constexpr int kStallMs = 100;

    StallWatchApplication(int &argc, char **argv);

    bool notify(QObject *receiver, QEvent *event) override;

private:
    struct Frame
    {
        QElapsedTimer clock;
        qint64 cpuStartNs = 0;  // 开始时主线程用掉的 CPU 时间
        int loopLevel = 0;
        bool nestedLoop = false;  // 处理这个事件时又跑了一层事件循环(菜单、对话框)
        bool reported = false;    // 里面套着的事件已经记过了，外面这层不再重复记
    };
    // 主线程到现在一共用了多少 CPU 时间(纳秒)。拿不到时返回 -1
    static qint64 threadCpuNs();

    std::vector<Frame> m_frames;
    QElapsedTimer m_lastReport;
};
