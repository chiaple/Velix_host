#pragma once

#include <QElapsedTimer>
#include <QFont>
#include <QPolygonF>
#include <QImage>
#include <QLineF>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QWidget>

#include <array>
#include <deque>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "analysis/axissmoother.h"
#include "analysis/measure.h"
#include "analysis/binning.h"
#include "data/timewindow.h"
#include "ui/columnraster.h"
#include "ui/waveformgpulayer.h"

class QTimer;
class WaveformGpuLayer;
class DisplayFrameClock;
class ChannelStore;
template <typename Result> class LatestComputation;

// 实时波形：用 QPainter 自己画。画哪一段由共用的 TimeWindow 决定，画哪些通道由这个图自己记住。
//
// 数据比屏幕像素多时按物理像素分组，保留每组首尾与最大、最小值，按原采样顺序连线。
// 绘制点数限制在屏幕像素数的几倍，尖峰保留，原始数据不变。
//
// 鼠标操作：
//   滚轮                        缩放横轴(改共用的 TimeWindow，所有波形图一起变)
//   左侧刻度上滚轮 / ⌥ 或 ⌘ 滚轮  缩放纵轴，以鼠标处的值为中心，纵轴变成手动
//   上下拖动                    平移纵轴
//   暂停时左右拖动              往回翻看历史
//   双击                        纵轴恢复自适应
//
// 测量：
//   鼠标悬停    十字虚线，旁边列出这一帧每个通道的准确值(原始数据，不是降采样后的)
//   测量游标    右键打开 A / B 两条竖线(所有波形图共用一对，记在 TimeWindow 里)，拖动竖线移动，
//               ← / → 一次挪一帧(按住 Shift 一次 10 帧)；右上角列出两处的值和差
//   自动测量    右键打开，右下角一张表：每个通道的峰峰值、最大、最小、平均、有效值、频率、占空比。
//               只统计当前可见采样；开测量游标时再限制到 A、B 区间
//
// 触发(设置记在共用的 TimeWindow 里)：触发通道在这个图上时画一条触发电平虚线，右边的「T」上下拖动改电平；
// 顶上的小三角是触发点
class WaveformView : public QWidget
{
    Q_OBJECT

public:
    WaveformView(ChannelStore *store, TimeWindow *window, QWidget *parent = nullptr);
    ~WaveformView() override;

    // "显示全部"：以后新出现的通道也自动显示
    bool showsAllChannels() const { return m_showAll; }
    QString perfName() const;  // 卡顿提示里的称呼：前几个通道的名字
    void setShowAllChannels(bool showAll);

    bool isChannelShown(int index) const { return m_showAll || m_shown.contains(index); }
    void setChannelShown(int index, bool shown);
    // 数据中心删了 / 插了一个通道：选中的编号跟着挪，被删的那个从选择里去掉
    void channelRemoved(int index);
    void channelInserted(int index);
    void removeMissingChannels();  // CSV 等新数据源替换通道后清理旧布局里不存在的绑定

    // 不是"显示全部"时选中的通道编号，保存布局用
    QList<int> shownChannels() const;
    // 现在画的通道编号(显示全部时是现有的所有通道)，按编号排好
    QList<int> visibleChannels() const;

    // 纵轴：默认自适应；滚轮缩放、上下拖动之后变成手动范围
    bool isAutoY() const { return m_autoY; }
    // 滚轮缩放还在过渡中时返回目标范围(存布局时存的是要停下来的样子)
    double yMin() const { return m_yZoom.isActive() ? m_yZoom.targetLow() : m_yMin; }
    double yMax() const { return m_yZoom.isActive() ? m_yZoom.targetHigh() : m_yMax; }
    void setAutoY();

signals:
    void shownChannelsChanged();  // 选了 / 取消了通道，或者切换了"显示全部"
    void measurementsReady();

public:
    // 自动纵轴的范围变了时滑过去还是一下跳过去(「设置」里的「纵轴平滑」总开关)
    bool ySmoothing() const { return m_ySmoother.isEnabled(); }
    void setYSmoothing(bool on)
    {
        m_ySmoother.setEnabled(on);
        requestVisualFrame();
    }
    void setManualYRange(double min, double max);
    // 只画点、不画两点之间的连线(右键「只画点」)：看采样点到底落在哪、数据是不是断续的
    bool pointsOnly() const { return m_pointsOnly; }
    void setPointsOnly(bool on)
    {
        m_pointsOnly = on;
        requestVisualFrame();
    }

    // 参考波形(右键「参考波形」)：以前存的 CSV 当虚线叠在现在的波形上，跟示波器的 REF 一样，对比这次和上次。
    // 参考的第 k 帧画在第 anchor + k 帧的位置；两边都有 Δt 而且不一样时按时间换算。
    // 只画跟这个图上的通道同名的；一个都对不上就全画(灰色)
    struct Reference
    {
        QString fileName;
        QList<QString> names;
        QList<QString> units;
        std::vector<std::vector<float>> data;  // data[通道][帧]
        double intervalUs = 0.0;
        qint64 anchor = 0;
        bool isEmpty() const { return data.empty(); }
        qsizetype frames() const { return data.empty() ? 0 : qsizetype(data.front().size()); }
    };
    const Reference &reference() const { return m_reference; }
    TimeWindow *timeWindow() const { return m_window; }
    void setReference(Reference reference);  // anchor 用传进来的
    void clearReference();
    void alignReferenceToView();  // 参考的第 0 帧挪到画面最左边

    // 自动测量表(右键「自动测量」)
    static QStringList measurementFieldKeys();
    static QStringList defaultMeasurementFields();
    static QString measurementFieldLabel(const QString &key);
    QStringList measurementFields() const { return m_measureFields; }
    void setMeasurementFields(const QStringList &fields);
    bool measureShown() const { return m_measureShown; }
    void setMeasureShown(bool shown);
    const Measure::Result *measurement(int channel) const;
    QJsonObject measurementReport() const;
    void setDisplayFrameClock(DisplayFrameClock *clock);
    double presentedFrameEnd() const { return m_lastPresentedEnd; }
    quint64 tracePreparationCount() const { return m_tracePreparationCount; }
    quint64 columnPointCount() const { return m_columnPointCount; }  // 按列填像素画过多少个点(测试用)
    quint64 scrolledFrames() const { return m_scrolledFrames; }      // 有多少帧是左移上一帧、只重画右边(测试用)

    bool yCursorsShown() const { return m_yCursorsShown; }
    void setYCursorsShown(bool shown);
    QJsonObject measurementPanelSettings() const;
    void setMeasurementPanelSettings(const QJsonObject &settings);
    QRectF cursorPanelRect() const { return m_cursorPanel.rect; }
    QRectF measurementPanelRect() const { return m_measurePanel.rect; }

    // 右上角的"帧率 · 点数 · 通道数"：平时隐藏，鼠标移到右上角热区时由控件打开
    void setInfoVisible(bool visible);
    QRectF infoRect() const;
    QRectF infoHotZone() const;
    void setCloseControl(QWidget *control) { m_closeControl = control; requestVisualFrame(); }
    // 控件名字标签浮在绘图区左上角，占了多宽：左上角的「已暂停」「纵轴手动」从它右边接着画
    void setTitleReserve(int width);

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    bool event(QEvent *event) override;  // 只为了管住提示框(见 cpp)

private:
    friend class TestReference;
    void onTick();
    void requestVisualFrame();
    // 预约重画：有显卡绘制层时叫它画(见 WaveformGpuLayer)，没有就是普通的 update()
    void scheduleRepaint();
    // 画一帧的全部内容。gpu：画到 m_gpuUnder / m_gpuOver 两张图上，曲线不画、只记下贴在哪里(m_gpuTraces)
    static const QFont &fixedFont();
    void paintScene(QPainter &painter, bool gpu);
    void enableGpu();
    void disableGpu();
    WaveformGpuLayer *m_gpu = nullptr;
    QImage m_gpuUnder;  // 曲线下面的：网格、横轴刻度、参考波形
    QImage m_gpuOver;   // 曲线上面的：纵轴数字、提示、游标、测量表、鼠标十字线
    struct GpuTraces
    {
        bool valid = false;
        bool useCurveShader = false;
        QRectF rect;  // 曲线画布看得见的那段贴到哪里(纵轴滑动时已拉伸)
        QRectF clip;  // 绘图区
        double opacity = 1.0;
        double yLow = 0.0;
        double yHigh = 1.0;
        double lineWidth = 1.0;
    } m_gpuTraces;
    bool needsFrame() const;
    bool displayFrame(quint64 serial);
    TimeWindow::Range displayedRange() const;
    void updateRefreshRate();
    int m_frameDivisor = 1;  // 每几次屏幕刷新画一次(「设置」里的波形最高刷新率)
    void countFrameRate();
    void recordScrollFrame(double paintMs);  // 实时滚动的帧间隔、绘制耗时，掉帧时每 10 秒记一行日志
    void drawHint(QPainter &painter, const QString &text);
    QRectF plotRect() const;            // 画曲线的区域(四周留给坐标轴文字)
    // 滚轮缩放横轴：交给 TimeWindow::zoomBy(平滑过渡；暂停时以鼠标 x 处为中心，实时滚动时以最右边为中心)
    void zoomX(double factor, double x);
    void zoomY(double factor, double y);  // 以像素高度 y 处的值为中心缩放纵轴

    // 帧编号 ↔ 横坐标像素，值 ↔ 纵坐标像素。跟画曲线用的换算一样，鼠标操作和画游标都用它
    double xOfFrame(const TimeWindow::Range &range, double frame) const;
    qint64 frameAtX(const TimeWindow::Range &range, double x) const;
    double yOfValue(double value) const;
    double valueAtY(double y) const;
    // 横坐标 x 附近(几个像素以内)有没有测量游标：有就返回是哪条，没有返回 -1
    int cursorNear(double x) const;
    int yCursorNear(const QPointF &pos) const;
    void drawYCursors(QPainter &painter);

    void drawCursors(QPainter &painter, const TimeWindow::Range &range, const QList<int> &channels);
    void drawHover(QPainter &painter, const TimeWindow::Range &range, const QList<int> &channels);
    void drawTrigger(QPainter &painter, const TimeWindow::Range &range, const QList<int> &channels);
    // 参考波形这次要画的线(按像素列算好)，自动纵轴也要把它算进去
    struct ReferenceTrace
    {
        QColor color;
        QPolygonF points;          // 原始时序坐标；稠密时保留每组首尾与极值
    };
    struct RefCacheKey
    {
        quint64 revision = 0;
        qint64 viewFirst = 0;
        qsizetype span = 0;
        double fraction = 0.0;
        double plotLeft = 0.0;
        double plotWidth = 0.0;
        double dpr = 0.0;
        double windowDt = 0.0;
        QList<QPair<int, QRgb>> picks;
        bool operator==(const RefCacheKey &other) const
        {
            return revision == other.revision && viewFirst == other.viewFirst && span == other.span
                && fraction == other.fraction && plotLeft == other.plotLeft && plotWidth == other.plotWidth
                && dpr == other.dpr && windowDt == other.windowDt && picks == other.picks;
        }
    };
    const std::vector<ReferenceTrace> &referenceTraces(const TimeWindow::Range &range, const QList<int> &channels) const;
    mutable RefCacheKey m_refCacheKey;
    mutable bool m_refCacheValid = false;
    mutable std::vector<ReferenceTrace> m_refCache;
    // 参考的哪几路要画 / 量：跟图上通道同名的(用那个通道的颜色)；一个都对不上就全部(灰色)
    QList<QPair<int, QColor>> referencePicks(const QList<int> &channels) const;
    // 参考第 r 路在现在第 frame 帧位置上的值(按 Δt 换算、前后插值)；参考在这里没有数据时 NaN
    double referenceValueAt(int r, double frame) const;
    void drawMeasurements(QPainter &painter, const TimeWindow::Range &range, const QList<int> &channels);

    struct FloatingPanel
    {
        explicit FloatingPanel(const QPointF &position) : anchor(position) {}
        QPointF anchor; // 0..1，相对绘图区可移动区域；0/1 代表吸附对应边缘
        bool collapsed = false;
        QRectF rect;
        QRectF foldRect;
    };
    FloatingPanel m_cursorPanel{QPointF(1.0, 0.0)};
    FloatingPanel m_measurePanel{QPointF(1.0, 1.0)};
    FloatingPanel *m_dragPanel = nullptr;
    QPointF m_panelDragOffset;
    QRectF panelBounds() const;
    FloatingPanel *panelAt(const QPointF &pos);
    QRectF drawPanel(QPainter &painter, FloatingPanel &panel, const QString &title, const QSizeF &bodySize);
    void movePanel(FloatingPanel &panel, const QPointF &topLeft);

    ColumnRaster m_columnRaster;  // 点多时画曲线用的画布(按列填像素)
    CurveSpanBuffer m_curveSpans;  // GPU 4x 子采样着色器用的跨度环形缓冲
    // 上一帧按列填像素时的条件：这一帧都一样的话，上一帧的图左移、只重画右边几列(实时滚动)
    struct ScrollState
    {
        bool valid = false;
        bool gpuCurveShader = false;
        QSize canvas;
        qreal dpr = 0;
        double yMin = 0, yMax = 0;
        double framesPerColumn = 0;
        bool decimate = false;
        qint64 origin = 0;  // 时间原点在物理像素上的位置
        double subpixel = 0;
        qint64 total = 0;   // 当时一共收到了多少帧
        std::vector<std::pair<int, QRgb>> channels;  // 画了哪些通道、什么颜色(按画的顺序)
        std::vector<quint64> revisions;              // 各通道当时那一段数据的版本号，后来被改写过就要整个重画
    };
    ScrollState m_scrollState;
    quint64 m_scrolledFrames = 0;  // 有多少帧是左移上一帧画的(测试用)
    quint64 m_columnPointCount = 0;
    double m_lastFillMs = 0;      // 这一帧画曲线用了多久，慢帧日志里写
    ChannelStore *m_store;
    TimeWindow *m_window;
    QTimer *m_timer;  // 无屏幕同步时负责绘制；有屏幕同步时仅唤醒空闲的显示时钟。
    QPointer<DisplayFrameClock> m_displayClock;
    std::optional<TimeWindow::Range> m_displayRange;
    bool m_frameDirty = false;
    bool m_countFramePending = false;
    bool m_pointsOnly = false;
    struct Trace
    {
        int channel = 0;
        QColor color;
        std::vector<float> lo;  // 非降采样(!decimate)时存原始点；降采样直接读 bins
        const std::deque<Binning::EnvelopeCache::Bin> *bins = nullptr;
        float low = 0, high = 0;
    };
    struct TraceCache
    {
        Binning::EnvelopeCache envelopeCache;
        Trace trace;
        qint64 firstFrame = -1;
        qsizetype count = 0;
        double framesPerColumn = 0;
        quint64 revision = 0;
        bool pointsOnly = false;
        bool decimate = false;
        bool valid = false;
    };
    QElapsedTimer m_slowReportClock;
    // 实时滚动统计(见 recordScrollFrame)：时间都是 m_scrollClock 开始后的毫秒数
    QElapsedTimer m_scrollClock;
    double m_lastScrollFrame = 0;
    double m_scrollWindowStart = 0;
    std::vector<double> m_scrollIntervals;
    std::vector<double> m_scrollPaints;
    // 同一段时间里不是新波形帧的重画(背景、遮挡恢复、鼠标……)：次数和总耗时。
    // 这部分也占主线程，多了就是别处在频繁让波形图重画
    int m_extraPaints = 0;
    double m_extraPaintMs = 0.0;
    std::vector<double> m_scrollFills;
    std::vector<TraceCache> m_traceCache;
    quint64 m_tracePreparationCount = 0;

    bool m_showAll = false;
    QSet<int> m_shown;  // 不是"显示全部"时，要显示的通道编号

    double m_lastPresentedEnd = -1.0;
    qint64 m_lastRefreshTotal = -1;  // 只由刷新定时器推进；背景重绘不能吞掉正常刷新
    quint64 m_lastRewriteRevision = 0;  // 上次画的时候数据中心的改写次数(见 ChannelStore::rewriteRevision)

    // 纵轴范围。自适应时每次画完记下当时的范围，切到手动时就从看到的样子接着调
    bool m_autoY = true;
    double m_yMin = -1.0;
    double m_yMax = 1.0;
    // 自适应时纵轴不一下跳到新范围，而是滑过去(见 AxisSmoother)。还在滑的时候没有新数据也要接着重画
    AxisSmoother m_ySmoother;
    AutoRangeTarget m_yTarget;  // 自动纵轴的目标(带迟滞，纵轴少动、少整张重画)
    QElapsedTimer m_ySmoothClock;  // 两次重画隔了多久，平滑按时间走，跟刷新率无关
    bool m_yAnimating = false;
    // 手动纵轴的滚轮缩放也平滑：滚一格只改目标范围，画的时候往目标靠(时间常数跟横轴缩放一样 60 ms)。
    // 连着滚在没到位的目标上接着缩放；拖动平移、双击恢复自动时停掉
    ZoomSmoother m_yZoom;
    QElapsedTimer m_yZoomClock;

    // 鼠标拖动：先看往哪个方向拖，再锁定只动那一个轴，免得手抖两个轴一起动
    enum class DragAxis { None, Undecided, Horizontal, Vertical };
    DragAxis m_dragAxis = DragAxis::None;
    QPointF m_dragStart;
    double m_dragStartYMin = 0.0;
    double m_dragStartYMax = 0.0;
    double m_dragLastX = 0.0;  // 左右拖时上一次鼠标的位置

    // 鼠标悬停读数：鼠标在不在图上、在哪
    bool m_hovering = false;
    QPointF m_hoverPos;
    // 正在拖哪条测量游标(-1 = 没在拖)；← / → 挪的是最后点过的那条
    // 各示波器的纵轴量程独立。游标固定在数据值上，缩放时随刻度移动。
    bool m_yCursorsShown = false;
    bool m_placeYCursors = false;
    std::array<double, 2> m_yCursors{};
    QRectF m_yCursorTags[2];
    int m_activeYCursor = 1;
    int m_dragYCursor = -1;
    int m_dragCursor = -1;
    TimeWindow::Cursor m_activeCursor = TimeWindow::CursorB;

    Reference m_reference;
    quint64 m_referenceRevision = 0;

    // 触发电平的「T」这次画在哪(没画就是空的)，鼠标按在它上面就是拖电平
    double triggerHandleRight() const;
    double infoRightEdge(const QRectF &plot, bool hasTrigger) const;
    QPointer<QWidget> m_closeControl; // 实际关闭按钮的几何范围；预留位置，避免悬停后重叠
    QRectF m_triggerHandle;
    bool m_dragTrigger = false;

    // 自动测量：算一次要把整段数据过一遍，实时滚动时每 200 ms 算一次(数字也不会跳得看不清)，中间用上次的结果
    struct MeasureRow
    {
        int channel = 0;  // 负数：参考波形第 (−1 − channel) 路
        Measure::Result result;
        QString label;    // 参考的行：「REF · 名字」
        QColor color;
        QString unit;
    };
    struct MeasureKey
    {
        qint64 from = 0, to = -1;
        double low = 0, high = 0;
        QList<int> channels;
        QList<quint64> revisions;
        QStringList fields;
        quint64 reference = 0;  // 参考波形换了 / 挪了要重算
        bool operator==(const MeasureKey &other) const
        {
            return from == other.from && to == other.to && low == other.low && high == other.high
                   && channels == other.channels && revisions == other.revisions && fields == other.fields
                   && reference == other.reference;
        }
    };
    struct Measurement
    {
        MeasureKey key;
        std::vector<MeasureRow> rows;
    };
    MeasureKey measureKey(const TimeWindow::Range &range, const QList<int> &channels) const;
    void applyMeasurements(Measurement result);
    void invalidateMeasurements();
    LatestComputation<Measurement> *m_measureAnalysis = nullptr;
    std::optional<MeasureKey> m_measureRequested;
    std::optional<MeasureKey> m_measureApplied;
    QStringList m_measureFields = defaultMeasurementFields();
    bool m_measureShown = false;
    std::vector<MeasureRow> m_measureRows;
    QElapsedTimer m_measureClock;
    bool m_measurePending = false;
    quint64 m_measureRevision = 0;

    QImage m_infoTag;
    QRectF m_infoRect;
    QFont m_infoFont;
    QString m_infoText;
    QColor m_infoBg, m_infoFg;
    std::optional<QPointF> m_gpuInfoPos;
    bool m_infoVisible = true;
    int m_titleReserve = 0;
    double m_yAxisRight = 48;  // 纵轴刻度数字那一条的右边：鼠标在它左边滚轮缩放纵轴(每次重画时更新)

    QElapsedTimer m_fpsClock;
    int m_paintsThisSecond = 0;
    int m_fps = 0;

    // 复用每帧缓冲，避免高频绘制中反复堆分配
    std::vector<QPointF> m_rasterPoints;
    std::vector<std::pair<double, QString>> m_yLabels;
    std::vector<std::pair<double, QString>> m_xLabels;
    std::vector<std::pair<int, QRgb>> m_drawnChannels;
    std::vector<QColor> m_curveColors;
    QList<int> m_channelList;
    QVector<QPointF> m_dotPoints;
    QVector<QLineF> m_dotColumns;
    QVector<QLineF> m_lineSegments;
    std::vector<WaveformGpuLayer::GridRect> m_gpuGridRects;

    // GPU 上 / 下层缓存状态
    struct GpuUnderKey
    {
        QSize pixels;
        qreal dpr = 0.0;
        double plotBottom = 0.0;
        QRgb axisColor = 0;
        std::vector<std::pair<double, QString>> xLabels;
        bool operator==(const GpuUnderKey &other) const
        {
            return pixels == other.pixels && dpr == other.dpr && plotBottom == other.plotBottom
                && axisColor == other.axisColor && xLabels == other.xLabels;
        }
    };
    struct GpuOverKey
    {
        QSize pixels;
        qreal dpr = 0.0;
        QRectF plot;
        double yLow = 0.0;
        double yHigh = 0.0;
        int titleReserve = 0;
        bool paused = false;
        qint64 scrolledBack = 0;
        int triggerState = 0;
        bool autoY = true;
        QString refFileName;
        qsizetype count = 0;
        bool triggerEnabled = false;
        int triggerChannel = -1;
        double triggerLevel = 0.0;
        double triggerMarker = 0.0;
        QRect closeRect;
        bool cursorsShown = false;
        std::array<double, 2> yCursors{};
        int activeYCursor = -1; // -1 表示未开启纵轴游标
        qint64 cursorA = 0;
        qint64 cursorB = 0;
        int activeCursor = 0;
        QPointF cursorAnchor;
        bool cursorCollapsed = false;
        bool measureShown = false;
        quint64 measureRevision = 0;
        QPointF measureAnchor;
        bool measureCollapsed = false;
        bool hovering = false;
        QPointF hoverPos;
        QRgb bgColor = 0;
        QRgb axisColor = 0;
        QRgb overlayColor = 0;
        QRgb legendColor = 0;
        QRgb pausedColor = 0;
        QRgb manualColor = 0;
        QRgb successColor = 0;
        QRgb cursorColor = 0;
        QRgb crosshairColor = 0;
        qint64 viewFirst = 0;
        qsizetype span = 0;
        double fraction = 0.0;
        double windowDt = 0.0;
        std::vector<std::pair<int, QRgb>> channels;
        std::vector<quint64> revisions;
        quint64 refRevision = 0;
        std::vector<std::pair<double, QString>> xLabels;
        bool operator==(const GpuOverKey &other) const
        {
            return pixels == other.pixels && dpr == other.dpr && plot == other.plot && yLow == other.yLow
                && yHigh == other.yHigh && titleReserve == other.titleReserve && paused == other.paused
                && scrolledBack == other.scrolledBack && triggerState == other.triggerState && autoY == other.autoY
                && refFileName == other.refFileName
                && count == other.count && triggerEnabled == other.triggerEnabled
                && triggerChannel == other.triggerChannel && triggerLevel == other.triggerLevel
                && triggerMarker == other.triggerMarker && closeRect == other.closeRect
                && activeYCursor == other.activeYCursor && yCursors == other.yCursors
                && cursorsShown == other.cursorsShown && cursorA == other.cursorA && cursorB == other.cursorB
                && activeCursor == other.activeCursor && cursorAnchor == other.cursorAnchor
                && cursorCollapsed == other.cursorCollapsed && measureShown == other.measureShown
                && measureRevision == other.measureRevision && measureAnchor == other.measureAnchor
                && measureCollapsed == other.measureCollapsed && hovering == other.hovering
                && hoverPos == other.hoverPos && bgColor == other.bgColor && axisColor == other.axisColor
                && overlayColor == other.overlayColor && legendColor == other.legendColor
                && pausedColor == other.pausedColor && manualColor == other.manualColor
                && successColor == other.successColor && cursorColor == other.cursorColor
                && crosshairColor == other.crosshairColor && viewFirst == other.viewFirst && span == other.span
                && fraction == other.fraction && windowDt == other.windowDt && channels == other.channels
                && revisions == other.revisions && refRevision == other.refRevision && xLabels == other.xLabels;
        }
    };
    QSize m_gpuPixels;
    QRectF m_gpuUnderRect;
    bool m_gpuUnderChanged = false;
    bool m_gpuUnderHasContent = false;
    bool m_gpuUnderStripMode = false;
    bool m_gpuUnderKeyValid = false;
    GpuUnderKey m_gpuUnderKey;
    QRect m_gpuOverDirty;
    bool m_gpuOverChanged = false;
    bool m_gpuOverHasContent = false;
    bool m_gpuOverPrevFull = false;
    QRect m_gpuOverPrevBounds;
    bool m_gpuOverKeyValid = false;
    GpuOverKey m_gpuOverKey;

    // CPU 自适应静态底图缓存：仅在连续 2+ 帧底图完全相同时激活（悬停、游标拖动、静态曝光重绘零开销）
    struct CpuBaseKey
    {
        QSize pixels;
        qreal dpr = 0.0;
        QRectF plot;
        QRgb bgColor = 0;
        QRgb gridColor = 0;
        QRgb axisColor = 0;
        QRgb overlayColor = 0;
        qint64 viewFirst = 0;
        qsizetype count = 0;
        qsizetype lead = 0;
        double fraction = 0.0;
        double yLow = 0.0;
        double yHigh = 0.0;
        double opacity = 1.0;
        bool pointsOnly = false;
        bool hasFrameInterval = false;
        double frameIntervalUs = 0.0;
        std::vector<std::pair<double, QString>> xLabels;
        quint64 refRevision = 0;
        std::vector<std::pair<int, QRgb>> channels;
        std::vector<quint64> revisions;
        bool operator==(const CpuBaseKey &other) const
        {
            return pixels == other.pixels && dpr == other.dpr && plot == other.plot && bgColor == other.bgColor
                && gridColor == other.gridColor && axisColor == other.axisColor
                && overlayColor == other.overlayColor && viewFirst == other.viewFirst && count == other.count
                && lead == other.lead && fraction == other.fraction && yLow == other.yLow && yHigh == other.yHigh
                && opacity == other.opacity && pointsOnly == other.pointsOnly
                && hasFrameInterval == other.hasFrameInterval && frameIntervalUs == other.frameIntervalUs
                && xLabels == other.xLabels && refRevision == other.refRevision && channels == other.channels
                && revisions == other.revisions;
        }
    };
    CpuBaseKey m_cpuBaseKey;
    bool m_cpuBaseKeyValid = false;
    int m_cpuBaseStaticStreak = 0;
    QImage m_cpuBaseCache;
    bool m_cpuBaseCacheValid = false;
    double m_cpuBaseYAxisRight = 48.0;
};
