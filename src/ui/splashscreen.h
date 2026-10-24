#pragma once

#include <QWidget>

class QSequentialAnimationGroup;

// 启动动画：屏幕正中显示大 logo，淡入 → 停一会儿 → 淡出，然后主窗口淡入。
// 窗口没有边框、背景透明，只看得到 logo 本身(保持原图的透明效果，不加底色)。
// 点一下 logo 直接跳过，进主窗口。
//
// 用法(main.cpp)：先建好主窗口但不 show，交给 play，动画放完它负责把主窗口显示出来
class SplashScreen : public QWidget
{
    Q_OBJECT

public:
    explicit SplashScreen(QWidget *parent = nullptr);

    // 开始播放。放完(或者被点了跳过)后淡入显示 mainWindow，自己删掉自己
    void play(QWidget *mainWindow);

protected:
    void mousePressEvent(QMouseEvent *event) override;

private:
    void finish();  // logo 已经淡出：显示主窗口

    QWidget *m_mainWindow = nullptr;
    QSequentialAnimationGroup *m_animation = nullptr;
    bool m_finished = false;
};
