#pragma once

#include <QWidget>

class QLabel;
class QPushButton;
class TimelineSlider;
class ChannelStore;
class TimeWindow;

// 时间轴滑块：跟视频播放器的进度条一样。
// 整条滑轨代表缓冲区里的全部数据，滑块的长度是当前显示的那一段，滑块的位置是正在看哪一段。
// 拖滑块、点滑轨、在上面滚滚轮都能翻到任意位置：拖滑块时画面直接跟手，点滑轨、滚轮时平滑滑过去；翻的时候自动暂停，不然画面会一直往前跑。
// 所有波形图共用一个时间窗口，所以整个工作台只需要一条
class TimelineBar : public QWidget
{
    Q_OBJECT

public:
    TimelineBar(ChannelStore *store, TimeWindow *window, QWidget *parent = nullptr);

    // 在时间段文字和「暂停」按钮之间加一个控件(工作台把「Δt」放这里)
    void addWidget(QWidget *widget);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;  // 滑条上的滚轮

private:
    void refresh();
    void refreshSlider();
    double behindLatest() const;
    void pause();

    ChannelStore *m_store;
    TimeWindow *m_window;

    TimelineSlider *m_bar;
    QLabel *m_label;
    QPushButton *m_pause;
    bool m_releasedDrag = false;  // 刚拖完松手、画面还在追：滑块先停在松手的位置  // 实时时写「暂停」，暂停后写「继续」(回到最新)
};
