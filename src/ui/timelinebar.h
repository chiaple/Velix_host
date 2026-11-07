#pragma once

#include <QElapsedTimer>
#include <QWidget>

class QLabel;
class QPushButton;
class TimelineSlider;
class ChannelStore;
class TimeWindow;

// 时间轴滑块：跟视频播放器的进度条一样。
// 整条滑轨代表缓冲区里的全部数据，滑块的长度是当前显示的那一段，滑块的位置是正在看哪一段。
// 拖滑块、点滑轨、在上面滚滚轮都能翻到任意位置：拖滑块时画面很快地跟手(约 0.1 秒)，点滑轨、滚轮时平滑滑过去；翻的时候自动暂停，不然画面会一直往前跑。
// 暂停时滑条冻结在暂停那一刻，继续时滑块平滑过渡回实时的位置。「设置」里关了时间轴平滑，拖、点、滚都直接到位。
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
    void pause();
    void scrollBy(double frames);  // 点滑轨、滚轮：按设置平滑或直接挪

    ChannelStore *m_store;
    TimeWindow *m_window;

    TimelineSlider *m_bar;
    QLabel *m_label;
    QPushButton *m_pause;  // 实时时写「暂停」，暂停后写「继续」(回到最新)

    // 滑块的样子：暂停时冻结，继续时从冻结的样子平滑过渡到实时(见 refreshSlider)
    bool m_releasedDrag = false;   // 刚拖完松手、画面还在追：滑块先停在松手的位置
    bool m_wasPaused = false;
    double m_frozenMaxBack = 0.0;  // 暂停时滑条的总长度(往回最多翻多少帧)，冻结在暂停那一刻
    qint64 m_frozenTotal = 0;      // 上次看到的总帧数：变少了说明清空过数据，重新冻结
    double m_lastWidth = 1.0;      // 上次画的滑块长度(占滑轨的几成)
    double m_lastPosition = 1.0;   // 上次画的滑块位置(0 = 最左，1 = 最右)
    double m_blendWidth = 1.0;     // 按继续那一刻的样子
    double m_blendPosition = 1.0;
    QElapsedTimer m_blendClock;    // 按继续以后过了多久；不在过渡中时无效
};
