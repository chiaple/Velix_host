#pragma once

#include <QElapsedTimer>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QTimer>

#include <deque>
#include <limits>
#include <optional>

#include "analysis/axissmoother.h"
#include "data/edgetrigger.h"
#include "data/scrollclock.h"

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
        // first > 0 时用前一帧补左边；不足一屏时左边留空
        double fraction = 0.0;
        // 左边空着几帧：数据还不够一屏时(刚连上、刚清空)，横轴照样按一整屏的比例，数据靠右画，左边先空着，
        // 像示波器那样从右边进来往左走。不然每来一批数据横轴比例就变一次，波形图每帧都得整张重画。
        // 只影响「画在哪」：取数据还是 first / count
        qsizetype lead = 0;
        bool smoothLive = false;  // 低速收包时横坐标保留小数像素，避免逐像素跳动
        qint64 viewFirst() const { return firstFrameNumber - lead; }  // 画面最左边算第几帧
        qsizetype span() const { return count + lead; }               // 画面一共算几帧宽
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
    bool isTransitioning() const { return m_sliding || m_fading || m_captureAnimating; }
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
    // 数值类控件(数值、仪表、柱状图……)该显示哪一刻：最新的多少帧不算。
    // 实时显示是 0；暂停、往回翻看、继续后滑回最新的途中，是示波器画面最右边之后的帧数，跟示波器停在同一刻
    qsizetype displayLag() const;
    bool isFrozen() const { return m_paused || isTransitioning(); }  // 数值类控件不看最新数据(暂停或正滑回最新)
    // 定时回放按录制时间推进，本地设备按收包间隔平滑，远程设备按采样时间推进，触发和最快回放保持原位置。
    void setPlaybackScrollEnabled(bool enabled);
    void setExternalFrameClock(bool enabled);
    void noteLiveFrames();
    void stopLiveSession();
    void notePlaybackFrames(double recordedMs, double speed);
    void beginPresentationFrame(quint64 serial);
    double presentationEnd() const; // 未启用、暂停或触发时为 NaN，绘图器据此在包间继续刷新。


    // 每帧间隔(微秒)，用户在工作台标题栏「Δt」里填。0 = 没设，横轴显示帧号；
    // 设了横轴显示时间(从连接开始算，第 n 帧就是 n × Δt)。内部照样按帧数算，这里只管换算
    // 开了时间戳通道时是按时间戳实测的平均间隔(最近约 1000 帧)，给按 Δt 换算时长的地方用
    double frameIntervalUs() const;
    double manualFrameIntervalUs() const { return m_frameIntervalUs; }  // 用户填的 Δt(存布局用)
    void setFrameIntervalUs(double microseconds);
    enum class Timing { Manual, Measured, Received };
    // 指定时间戳时，timing 是时间戳不可用时的计时方式。旧配置先沿用上次有效间隔。
    Timing timing() const { return m_timestampFallback.value_or(m_timing); }
    std::optional<Timing> timestampFallback() const { return m_timestampFallback; }
    void setTiming(Timing timing);
    // 上位机接收时刻只精确到批，保留批末帧的时间，批内按帧序插值。
    void noteReceivedBatch(double monotonicSeconds);
    bool hasReceiveTimes() const { return timing() == Timing::Received && m_receipts.size() >= 2 && !hasTimestamp(); }
    void updateMeasuredRate(double framesPerSecond);
    double lastMeasuredIntervalUs() const { return m_measuredUs; }
    bool usingMeasuredRate() const { return timing() != Timing::Manual && m_measuredUs > 0.0; }
    bool hasFrameInterval() const { return frameIntervalUs() > 0.0; }
    // 第 frame 帧是第几秒(没设 Δt 时是 0)
    // 只换算时长：frame 帧有多长。第几帧是什么时刻用 timeOfFrame(开了时间戳通道时两者不一样)
    double secondsOfFrame(double frame) const { return frame * frameIntervalUs() * 1e-6; }

    // 时间戳通道：设备每帧带一路时间(比如单片机的毫秒计数)，选它当横轴。设备丢帧、发得不匀时
    // 横轴刻度、游标、悬停读数照样是设备的真实时间。channel 按通道名找(ChannelStore::findChannel)，空 = 不用；
    // unitUs 是通道里 1 等于多少微秒(1 = µs，1000 = ms，1e6 = s)。曲线还是按帧等距画，只有时刻跟着时间戳
    void setTimestampChannel(const QString &channel, double unitUs, std::optional<Timing> fallback = std::nullopt);
    QString timestampChannel() const { return m_timestampChannel; }
    double timestampUnitUs() const { return m_timestampUnitUs; }
    bool hasTimestamp() const;  // 设了、而且通道现在有、读得到数
    // 第 frame 帧(带小数)是第几秒：时间戳通道前后两帧插值；没有时间戳就是 frame × Δt
    double timeOfFrame(double frame) const;
    // 反过来：seconds 这一刻落在第几帧(带小数)，只在 [firstFrame, lastFrame] 里找。时间戳要从小到大
    double frameOfTime(double seconds, qint64 firstFrame, qint64 lastFrame) const;
    static constexpr double kMaxFrameIntervalUs = 3600e6;  // 一帧最长 1 小时，再长不合理

    // 测量游标 A / B：两条竖线，各自停在某一帧上(记的是帧编号，往回翻、缩放时跟着数据走)。
    // 放在这里而不是放在各个波形图里：几个图共用一对游标，量的是同一时刻，跟横轴共用 TimeWindow 一个道理
    enum Cursor { CursorA = 0, CursorB = 1 };
    bool cursorsShown() const { return m_cursorsShown; }
    // 打开时把两条游标放在当前画面的 1/3、2/3 处。还在滚动的波形没法量，没暂停就先暂停
    void setCursorsShown(bool shown);
    qint64 cursorFrame(Cursor cursor) const { return m_cursorFrame[cursor]; }
    void setCursorFrame(Cursor cursor, qint64 frame);

    // 触发：跟示波器一样，把某个通道穿过触发电平的那一帧固定画在横轴的同一个位置，周期信号就定住不滚了。
    // 放在这里而不是放在各个波形图里：触发改的是「画哪一段」，几个图共用横轴，自然也共用一个触发
    struct Trigger
    {
        enum Mode {
            Auto = 0,    // 等到触发就定住；超过一屏没等到，照常滚动(没信号时也看得到波形)
            Normal = 1,  // 只在触发时更新画面，没等到就停在上一次触发的画面上
            Single = 2,  // 等到一次触发就暂停，点「继续」再等下一次
        };
        bool enabled = false;
        int channel = -1;  // 看哪个通道(ChannelStore 里的编号)
        EdgeTrigger::Edge edge = EdgeTrigger::Rising;
        double level = 0.0;
        double hysteresis = 0.0;  // 回差，见 EdgeTrigger::latest
        Mode mode = Auto;
        double position = 0.5;    // 触发点画在横轴的第几成(0 = 最左，1 = 最右)
        // 按脉宽触发(见 EdgeTrigger::WidthCondition)：宽度按帧存，设了 Δt 时界面上按时间填
        EdgeTrigger::WidthCondition widthCondition = EdgeTrigger::AnyWidth;
        double widthFrames = 0.0;
        // 按斜率触发(见 EdgeTrigger::Slope)：另一个电平和时间(按帧存)。开了斜率就不看脉宽
        EdgeTrigger::SlopeCondition slopeCondition = EdgeTrigger::AnySlope;
        double slopeLevel = 0.0;
        double slopeFrames = 0.0;
        // 单次模式等到触发时，把那一屏的数据自动存成 CSV(文件夹由主窗口决定)
        bool autoExport = false;
    };
    enum class TriggerState {
        Off,        // 没开触发
        Rolling,    // 自动模式：没等到触发，照常滚动
        Waiting,    // 正常 / 单次模式：还在等
        Triggered,  // 画面定在一次触发上
        Stopped,    // 单次模式：已经触发并暂停了
    };
    const Trigger &trigger() const { return m_trigger; }
    void setTrigger(const Trigger &trigger);
    void setTriggerEnabled(bool enabled);
    void setTriggerLevel(double level);  // 波形图上拖触发电平线用
    TriggerState triggerState() const;
    // 画面上那次触发在第几帧(带小数：真正穿过电平的时刻在两帧之间)。没有触发画面时是 NaN
    double triggerMarkerFrame() const { return m_triggerMarker; }
    // 存进布局 / 从布局读：{"enabled": true, "channel": 0, "edge": "rising", "level": 0, "hysteresis": 0,
    //                       "mode": "auto", "position": 0.5}。老布局没有这一项，读出来就是没开触发
    QJsonObject triggerToJson() const;
    void setTriggerFromJson(const QJsonObject &json);
    // 单次模式下看一眼等到触发没有，等到了就暂停。平时由内部定时器调(约 60 次 / 秒)，单元测试直接调
    void pollSingleTrigger();

signals:
    void changed();
    // 恢复滚动、单次捕获显示过渡的每一帧(约 60 次 / 秒)：只要重画，别的设置没变
    void transitionStep();
    // 单次模式等到了一次触发、画面定住：这一屏是 firstFrame ~ lastFrame(帧编号，两头都含)
    void singleTriggerCaptured(qint64 firstFrame, qint64 lastFrame);

private:
    double liveEnd() const;
    double presentationNow() const;
    quint64 m_displayFrameSerial = 0;
    mutable bool m_presentationTimeCached = false;
    mutable double m_presentationTimeMs = 0;

    bool m_playbackScroll = false;
    QElapsedTimer m_presentationClock;
    ScrollClock m_scrollPresentation;
    bool tracksLive(qint64 total) const
    {
        return m_externalFrameClock ? m_remoteScroll.tracks(total) : m_liveScroll.tracks(total);
    }
    LiveScrollClock m_liveScroll;
    RemoteScrollClock m_remoteScroll;
    bool m_externalFrameClock = false;
    QTimer m_gapTimer;
    QElapsedTimer m_sinceData;
    bool m_receivedBatch = false;
    // 已结束的采集段保留原来的采样间隔和时间原点。键为该段起始帧。
    struct Segment {
        double origin = 0;
        double step = 0;
        double stampOffset = 0;
        int stampIndex = -1;
    };
    QMap<qint64, Segment> m_segments;
    double m_lastStepUs = 0;
    double segmentTime(qint64 frame) const;
    qint64 m_lastDataFrame = 0;
    qint64 m_gapFrames = 0;
    double m_observedMs = 0;
    double m_batchMs = 0;
    void resetGapClock();
    void advanceGap();
    ChannelStore *m_store;
    qsizetype m_size = 5000;
    bool m_paused = false;
    qint64 m_pausedTotal = 0;  // 暂停那一刻一共收到了多少帧
    qint64 m_scrollBack = 0;   // 暂停后往回翻了多少帧
    double m_scrollFraction = 0.0;  // 再往回不足一帧的部分(0 ~ 1)，见 Range::fraction
    bool m_cursorsShown = false;
    qint64 m_cursorFrame[2] = {0, 0};
    double m_frameIntervalUs = 0.0;
    Timing m_timing = Timing::Manual;
    std::optional<Timing> m_timestampFallback;
    struct Receipt { qint64 frame; double seconds; };
    std::deque<Receipt> m_receipts;
    double m_receiptOrigin = 0.0;
    double receiveTime(double frame) const;
    double m_measuredUs = 0.0;
    double fixedStepUs() const
    {
        if (!m_timestampChannel.isEmpty() && !m_timestampFallback && m_lastStepUs > 0)
            return m_lastStepUs;
        return usingMeasuredRate() ? m_measuredUs : m_frameIntervalUs;
    }
    void intervalChanged();
    QString m_timestampChannel;
    double m_timestampUnitUs = 1000.0;
    int timestampIndex() const;

    // 没暂停、开了触发时：算画面该定在哪次触发上。定得住返回 true，*end 是窗口末尾(缓冲区下标，不含)，
    // *fraction 是整体往右挪的零头。const 但会更新扫描进度和状态(都是 mutable)：画的时候现算
    bool triggeredEnd(qint64 total, qsizetype buffered, qint64 *end, double *fraction) const;
    void updateTriggerTimer();
    Trigger m_trigger;
    mutable EdgeTrigger m_triggerScanner;
    mutable TriggerState m_triggerState = TriggerState::Off;
    mutable double m_triggerMarker = std::numeric_limits<double>::quiet_NaN();
    qint64 m_armFrame = 0;       // 单次模式：从第几帧起的触发才算数(点「继续」时重新定)
    bool m_singleFired = false;  // 单次模式：已经触发并暂停了
    QTimer m_triggerTimer;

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
    double captureEnd() const;
    QElapsedTimer m_captureClock;
    bool m_captureAnimating = false;
    double m_captureFromEnd = 0.0;
    double m_captureTargetEnd = 0.0;
    bool m_sliding = false;
    bool m_fading = false;
    double m_slideFrom = 0.0;  // 开始滑时离最新多少帧
};
