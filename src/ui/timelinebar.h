#pragma once

#include <QWidget>

class QLabel;
class QPushButton;
class QScrollBar;
class ChannelStore;
class TimeWindow;

// 时间轴滑块：跟视频播放器的进度条一样。
// 整条滑轨代表缓冲区里的全部数据，滑块的长度是当前显示的那一段，滑块的位置是正在看哪一段。
// 拖滑块或点滑轨可以一下子跳到任意位置；拖动时自动暂停，不然画面会一直往前跑。
// 所有波形图共用一个时间窗口，所以整个工作台只需要一条
class TimelineBar : public QWidget
{
    Q_OBJECT

public:
    TimelineBar(ChannelStore *store, TimeWindow *window, QWidget *parent = nullptr);

private:
    void refresh();
    void jumpTo(int position);

    ChannelStore *m_store;
    TimeWindow *m_window;

    QScrollBar *m_bar;
    QLabel *m_label;
    QPushButton *m_latest;
};
