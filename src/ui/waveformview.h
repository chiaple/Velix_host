#pragma once

#include <QElapsedTimer>
#include <QSet>
#include <QWidget>

class ChannelStore;
class TimeWindow;

// 实时波形：用 QPainter 自己画。画哪一段由共用的 TimeWindow 决定，画哪些通道由这个图自己记住。
//
// 数据比屏幕像素多很多时(比如 20 万点画在 1000 像素宽里)，每个像素列只画这一列的最大值和最小值，
// 点数降到屏幕宽度那么多，尖峰也不会丢，这叫"最大最小值降采样"
class WaveformView : public QWidget
{
    Q_OBJECT

public:
    WaveformView(ChannelStore *store, TimeWindow *window, QWidget *parent = nullptr);

    // "显示全部"：以后新出现的通道也自动显示
    bool showsAllChannels() const { return m_showAll; }
    void setShowAllChannels(bool showAll);

    bool isChannelShown(int index) const { return m_showAll || m_shown.contains(index); }
    void setChannelShown(int index, bool shown);

    // 不是"显示全部"时选中的通道编号，保存布局用
    QList<int> shownChannels() const;

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    void onTick();
    void countFrameRate();
    void drawHint(QPainter &painter, const QString &text);

    ChannelStore *m_store;
    TimeWindow *m_window;

    bool m_showAll = false;
    QSet<int> m_shown;  // 不是"显示全部"时，要显示的通道编号

    qint64 m_lastPaintedTotal = -1;  // 上次画的时候一共收到了多少帧，没新数据就不重画

    QElapsedTimer m_fpsClock;
    int m_paintsThisSecond = 0;
    int m_fps = 0;
};
