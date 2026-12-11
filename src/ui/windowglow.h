#pragma once

#include <QWidget>

class QVariantAnimation;

// 主窗口淡入时，沿着窗口边缘从左往右扫过一道轮廓光。
// 自己盖在窗口内容上面(透明、不吃鼠标)，扫完自己删掉——只在启动那一下用
class WindowGlowOverlay : public QWidget
{
    Q_OBJECT

public:
    explicit WindowGlowOverlay(QWidget *window);

    // 在 window 上扫一道；扫完自己删
    static void sweep(QWidget *window);

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    void start();
    qreal m_progress = 0.0;  // 0 = 刚开始(亮带在最左边)，1 = 扫完(在最右边)
};
