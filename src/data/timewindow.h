#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QTimer>

#include "analysis/axissmoother.h"

class ChannelStore;

// 所有波形图共用的时间窗口：显示最近多少帧、是否暂停、暂停时往回翻了多少。
// 几个图读的是同一个对象，算出来的是同一段数据，横轴自然同步，不用互相通知
class TimeWindow : public QObject
{
    Q_OBJECT

public:
    // 这次该画缓冲区里的哪一段：第 first 帧起的 count 帧
    struct Range
    {
        qsizetype first = 0;
        qsizetype count = 0;
        qint64 firstFrameNumber = 0;  // 这一段第一帧的编号(从连接开始数)，横轴刻度用
        qint64 scrolledBack = 0;      // 实际往回翻了多少帧(翻到最老的数据就停住)
        // 往回翻时不足一帧的那部分(0 ~ 1)：画面整体再往右挪这么多帧，拖动时不用一帧一帧地跳。
        // 要画的话还得用到 first 前面的那一帧(first 一定 > 0，不然翻不了这么多)
        double fraction = 0.0;
    };

    static constexpr qsizetype kMinSize = 10;  // 横轴最少显示多少帧，再放大就没意义了

    explicit TimeWindow(ChannelStore *store, QObject *parent = nullptr);

    // 显示多少帧，限制在 kMinSize ~ 缓冲区容量之间
    qsizetype size() const { return m_size; }
    void setSize(qsizetype frames);
    // 滚轮缩放时间轴(波形、3D 轨迹的时间轴视角共用，手感一样)：点数乘 factor，约 0.2 秒平滑过渡过去；
    // 连着滚时在还没到位的目标上接着乘。anchorRatio：鼠标在横轴的第几成(0 = 最左，1 = 最右)，
    // 暂停时那一帧停在原处(以鼠标为中心)；实时滚动时右边是「现在」，以最右边为中心
    void zoomBy(double factor, double anchorRatio);
    // 缩放到 frames 帧，马上到位(zoomBy 每一步用它)
    void zoomTo(qsizetype frames, double anchorRatio);

    // 暂停：画面停在暂停那一刻，数据照样接收；继续时回到最新。
    // 继续时不一下跳过去：离最新 3 屏以内，跟纵轴平滑一样一开始最快、然后减速滑过去
    // (时间常数 AxisSmoother::kShrinkMs，约 0.9 秒走完 95%；新数据照常进来，终点一直是最新)；
    // 离得更远时先放到离最新 2 屏的地方再滑过去，同时曲线淡入(transitionOpacity)，盖住开头那一下挪位
    bool isPaused() const { return m_paused; }
    void setPaused(bool paused);
    bool isTransitioning() const { return m_sliding || m_fading; }
    double transitionOpacity() const;  // 曲线现在的不透明度(淡入时 < 1)
    double slideLag() const;  // 继续后滑回最新的途中：还差最新多少帧(时间轴滑条跟着画面一起滑)
    static constexpr int kFadeMs = 250;
    static constexpr int kMaxSlideScreens = 3;
    static constexpr int kFarStartScreens = 2;

    // 暂停时翻看历史：正数往更早的数据翻，负数往更新的数据翻。没暂停时不起作用
    void scrollBy(qint64 frames);
    // 跟 scrollBy 一样，但可以挪不到一帧(左右拖动波形用)：画面跟着鼠标走，放大到一屏只有几十个点时也不一跳一跳
    void scrollByFrames(double frames);

    // 时间轴滑块用：最多能往回翻多少帧(窗口左边碰到最老的数据)，以及直接跳到往回第几帧
    qint64 maxScrollBack() const;
    void setScrollBack(qint64 frames);

    // 平滑滚动(时间轴滑条的拖动、点击、滚轮用；拖动用很短的时间常数，跟手)：定一个目标，画面跟纵轴平滑一样滑过去：
    // 一开始最快、然后减速，快慢跟纵轴收紧时一样(约 0.9 秒走完 95%)。带小数帧，不一帧一帧地跳；
    // 停下以后就是正常显示，没有滞后。暂停后才进来的新数据也能翻过去(目标往回翻的帧数为负)。
    // 没暂停时不起作用。别的滚动(scrollBy、拖波形、继续)会打断它
    // timeConstantMs：多快跟过去(3 倍走完 95%)，默认跟纵轴平滑一样；拖滑块用 kDragFollowMs，跟手又不生硬
    void scrollBackSmoothly(double frames, double timeConstantMs = AxisSmoother::kShrinkMs);
    static constexpr double kDragFollowMs = 40.0;  // 约 0.1 秒跟上(用户试过定的)
    // 直接放到往回第 frames 帧(带小数，马上到位，不平滑)：需要马上到位时用。
    // 负数同样能翻到暂停后才进来的数据。会打断平滑滚动
    void setScrollPosition(double frames);
    void scrollBySmoothly(double frames);     // 在目标上再挪多少帧(正数往更早)
    bool isScrolling() const { return m_scrollTimer.isActive(); }
    bool isZooming() const { return m_zoomTimer.isActive(); }  // 滚轮缩放的过渡还没走完
    double scrollTarget() const { return m_scrollTarget; }  // 平滑滚动的目标(往回第几帧)

    Range currentRange() const;

    // 每帧间隔(微秒)，用户在工作台标题栏「Δt」里填。0 = 没设，横轴显示帧号；
    // 设了横轴显示时间(从连接开始算，第 n 帧就是 n × Δt)。内部照样按帧数算，这里只管换算
    double frameIntervalUs() const { return m_frameIntervalUs; }
    void setFrameIntervalUs(double microseconds);
    bool hasFrameInterval() const { return m_frameIntervalUs > 0.0; }
    // 第 frame 帧是第几秒(没设 Δt 时是 0)
    double secondsOfFrame(double frame) const { return frame * m_frameIntervalUs * 1e-6; }
    static constexpr double kMaxFrameIntervalUs = 3600e6;  // 一帧最长 1 小时，再长不合理

    // 测量游标 A / B：两条竖线，各自停在某一帧上(记的是帧编号，往回翻、缩放时跟着数据走)。
    // 放在这里而不是放在各个波形图里：几个图共用一对游标，量的是同一时刻，跟横轴共用 TimeWindow 一个道理
    enum Cursor { CursorA = 0, CursorB = 1 };
    bool cursorsShown() const { return m_cursorsShown; }
    // 打开时把两条游标放在当前画面的 1/3、2/3 处。还在滚动的波形没法量，没暂停就先暂停
    void setCursorsShown(bool shown);
    qint64 cursorFrame(Cursor cursor) const { return m_cursorFrame[cursor]; }
    void setCursorFrame(Cursor cursor, qint64 frame);

signals:
    void changed();
    // 继续时滑过去 / 淡入的每一帧(约 60 次 / 秒)：只要重画，别的设置没变
    void transitionStep();

private:
    ChannelStore *m_store;
    qsizetype m_size = 5000;
    bool m_paused = false;
    qint64 m_pausedTotal = 0;  // 暂停那一刻一共收到了多少帧
    qint64 m_scrollBack = 0;   // 暂停后往回翻了多少帧
    double m_scrollFraction = 0.0;  // 再往回不足一帧的部分(0 ~ 1)，见 Range::fraction
    bool m_cursorsShown = false;
    qint64 m_cursorFrame[2] = {0, 0};
    double m_frameIntervalUs = 0.0;

    double scrollPosition() const;           // 现在往回翻了多少帧(带小数)
    bool applyScrollPosition(double back);   // 直接放到往回第 back 帧(带小数)，变了返回 true
    double animatedScroll() const;           // 平滑滚动中此刻该在哪(按时间算)
    // 暂停后又进来了数据：把「暂停那一刻」往后挪 frames 帧(画面不动)，好往新数据那边翻。返回实际挪了多少
    qint64 movePauseLater(qint64 frames);
    void onScrollTick();
    QTimer m_scrollTimer;
    QElapsedTimer m_scrollClock;             // 从这次出发(m_scrollFrom)过了多久
    double m_scrollFrom = 0.0;
    double m_scrollTarget = 0.0;
    double m_scrollTau = AxisSmoother::kShrinkMs;  // 这次平滑滚动的时间常数

    void onTransitionTick();
    void onZoomTick();
    QTimer m_zoomTimer;
    QElapsedTimer m_zoomClock;
    double m_zoomCurrent = 0.0;  // 过渡中现在的点数(带小数)
    double m_zoomTarget = 0.0;   // 滚到的目标点数
    double m_zoomAnchor = 1.0;   // 以横轴的第几成为中心
    QTimer m_transitionTimer;
    QElapsedTimer m_transitionClock;
    bool m_sliding = false;
    bool m_fading = false;
    double m_slideFrom = 0.0;  // 开始滑时离最新多少帧
};
