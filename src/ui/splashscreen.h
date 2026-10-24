#pragma once

#include <QImage>
#include <QPixmap>
#include <QPointer>
#include <QRect>
#include <QWidget>

class QAbstractAnimation;
class QSequentialAnimationGroup;

// 启动动画，分四段：
//   1. 圆形大 logo 在主窗口将来的位置正中淡入
//   2. 停一会儿
//   3. logo 一边缩小一边飞到工具栏左上角的小 logo 那里，主界面以 logo 为圆心一圈圈展开出来
//   4. 真窗口显示出来，只有标题栏(系统画的那一条)慢慢淡入，然后撤掉动画
//
// 怎么做到的：主窗口先不显示，给它拍一张截图。动画层是一个盖在屏幕上的透明窗口(SplashScreen 自己)，
// 第 3 段画的"界面"其实是这张截图，只露出一个越来越大的圆。
// 第 4 段真窗口从全透明淡入，动画层还盖在上面、内容区画着一模一样的截图，
// 所以看得到变化的只有截图外面的标题栏；淡完撤掉动画层，换成真窗口，看不出来。
//
// 点一下直接跳到第 4 段。截不到图(比如没有屏幕的测试环境)就不放动画，直接显示主窗口
class SplashScreen : public QWidget
{
    Q_OBJECT

public:
    explicit SplashScreen(QWidget *parent = nullptr);

    // 开始播放。放完后主窗口显示在原来该在的位置，自己删掉自己
    void play(QWidget *mainWindow);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;

private:
    void prepare();        // 摆好主窗口、拍截图、算出 logo 起点和终点
    void showTitleBar();   // 第 4 段：真窗口淡入，只看得出标题栏在变
    void finish();         // 撤掉动画层
    QRectF logoRect() const;  // 现在 logo 该画在哪(动画层自己的坐标)

    QPointer<QWidget> m_mainWindow;
    QImage m_snapshot;       // 主窗口内容区的截图
    QImage m_roundLogo;      // 裁成圆形的 logo
    QRect m_client;          // 主窗口内容区在动画层里的位置
    QRectF m_logoStart;      // 大 logo：内容区正中
    QRectF m_logoEnd;        // 小 logo：工具栏左上角
    qreal m_logoOpacity = 0;  // 第 1 段：0 → 1
    qreal m_progress = 0;     // 第 3 段：0 → 1(缩小、移动、展开)
    bool m_revealed = false;  // 第 3 段放完：截图整个露出来
    QSequentialAnimationGroup *m_animation = nullptr;
    bool m_titleStarted = false;
};
