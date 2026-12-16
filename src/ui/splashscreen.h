#pragma once

#include <QElapsedTimer>
#include <QPixmap>
#include <QPointF>
#include <QWidget>

class QTimer;

// 主窗口内一体化启动动画（所有软件特性融合于同一视觉中心，越核心越凸显）：
//   底层氛围：高斯抖动漂移双光球 + 中心径向渐隐坐标点阵（支持鼠标视差）
//   一体化主视觉：
//     - 最核心：高亮多通道实时示波器波形（扫描展开、荧光追踪前沿、触发基线与测量游标）
//     - 融合信号分析：波形基线背后柔和律动的 FFT 频谱柱影
//     - 融合多源通信：沿零位总线双向穿梭的微光数据帧脉冲
//     - 融合自动化与 AI：锚定在波形关键采样点上的联动节点与微光脉冲弧线
//   品牌承托：紧凑脉冲光束线 + VELIX 品牌字样与版本号
// 120fps 连续时间驱动，单击任意位置可跳过（循环预览模式下单击可立即重播）。
class SplashScreen : public QWidget
{
    Q_OBJECT

public:
    explicit SplashScreen(QWidget *parent = nullptr);

    void setLoop(bool loop);
    void play(QWidget *mainWindow);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;

private:
    void rebuildPaletteResources();
    void resetCycleState();
    void tick();
    void finish();

    QWidget *m_mainWindow = nullptr;
    QTimer *m_timer = nullptr;
    QElapsedTimer m_clock;
    QPixmap m_glowSprite;
    QPixmap m_glowSprite2;
    QColor m_accent2;
    QPointF m_pointerTarget;
    QPointF m_pointerSmooth;
    qreal m_targetWindowOpacity = 1.0;

    qreal m_overlayOpacity = 1.0;
    qreal m_waveOpacity = 0.0;
    qreal m_waveReveal = 0.0;
    qreal m_wavePhase = 0.0;
    qreal m_waveOffsetY = 12.0;
    qreal m_spectrumOpacity = 0.0;
    qreal m_busOpacity = 0.0;
    qreal m_nodesOpacity = 0.0;
    qreal m_beamProgress = 0.0;
    qreal m_textOpacity = 0.0;
    qreal m_textOffsetY = 8.0;
    qreal m_glowProgress = 0.0;

    bool m_skipping = false;
    qint64 m_skipStartMs = 0;
    qreal m_skipStartOverlay = 1.0;
    qreal m_skipStartWave = 0.0;
    qreal m_skipStartText = 0.0;
    bool m_clockStarted = false;
    bool m_loopPreview = false;
    int m_loopCycle = 0;
    bool m_finished = false;
};
