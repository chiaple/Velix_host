#pragma once

#include <QWidget>

class QGraphicsOpacityEffect;
class QVariantAnimation;

// 启动覆盖窗口：主窗口先不显示，用一块同尺寸无边框窗口盖住屏幕上的位置，
// 扫光在覆盖窗口上播放，结束后关闭覆盖窗口并显示真正的主窗口。
// 这样 macOS 左上角原生按钮和任何子控件都不会提前露出来。
class StartupCover : public QWidget
{
    Q_OBJECT

public:
    static void play(QWidget *mainWindow);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;

private:
    StartupCover(QWidget *mainWindow, const QRect &geometry, qreal cornerRadius);
    void start();
    void beginReveal();
    void finish();

    QWidget *m_mainWindow = nullptr;
    QVariantAnimation *m_animation = nullptr;
    qreal m_progress = 0.0;
    bool m_finished = false;
    bool m_revealing = false;
    qreal m_cornerRadius = 10.0;
};
