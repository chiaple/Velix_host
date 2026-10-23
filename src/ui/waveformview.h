#pragma once

#include <QElapsedTimer>
#include <QWidget>

class ChannelStore;

// 实时波形：用 QPainter 自己画，显示最近 windowSize 帧。
//
// 数据比屏幕像素多很多时(比如 20 万点画在 1000 像素宽里)，每个像素列只画这一列的最大值和最小值，
// 点数降到屏幕宽度那么多，尖峰也不会丢，这叫"最大最小值降采样"
class WaveformView : public QWidget
{
    Q_OBJECT

public:
    explicit WaveformView(ChannelStore *store, QWidget *parent = nullptr);

    void setWindowSize(qsizetype frames);
    qsizetype windowSize() const { return m_windowSize; }

    // 暂停：画面停在暂停那一刻，数据照样接收
    void setPaused(bool paused);
    bool isPaused() const { return m_paused; }

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    void onTick();
    void countFrameRate();

    ChannelStore *m_store;
    qsizetype m_windowSize = 5000;
    bool m_paused = false;
    qint64 m_pausedTotal = 0;        // 暂停那一刻一共收到了多少帧
    qint64 m_lastPaintedTotal = -1;  // 上次画的时候一共收到了多少帧，没新数据就不重画

    QElapsedTimer m_fpsClock;
    int m_paintsThisSecond = 0;
    int m_fps = 0;
};
