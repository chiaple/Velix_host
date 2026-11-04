#pragma once

#include <QElapsedTimer>
#include <QSet>
#include <QWidget>

#include "analysis/axissmoother.h"
#include "data/timewindow.h"

class QTimer;
class ChannelStore;

// 实时波形：用 QPainter 自己画。画哪一段由共用的 TimeWindow 决定，画哪些通道由这个图自己记住。
//
// 数据比屏幕像素多很多时(比如 20 万点画在 1000 像素宽里)，每个像素列只画这一列的最大值和最小值，
// 点数降到屏幕宽度那么多，尖峰也不会丢，这叫"最大最小值降采样"。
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
    double yMin() const { return m_yMin; }
    double yMax() const { return m_yMax; }
    void setAutoY();

signals:
    void shownChannelsChanged();  // 选了 / 取消了通道，或者切换了"显示全部"

public:
    // 自动纵轴的范围变了时滑过去还是一下跳过去(右键「纵轴平滑」)
    bool ySmoothing() const { return m_ySmoother.isEnabled(); }
    void setYSmoothing(bool on)
    {
        m_ySmoother.setEnabled(on);
        update();
    }
    void setManualYRange(double min, double max);
    // 只画点、不画两点之间的连线(右键「只画点」)：看采样点到底落在哪、数据是不是断续的
    bool pointsOnly() const { return m_pointsOnly; }
    void setPointsOnly(bool on)
    {
        m_pointsOnly = on;
        update();
    }

    // 右上角的"帧率 · 点数 · 通道数"：平时显示，鼠标移到控件上时由控件关掉，让出地方看波形
    void setInfoVisible(bool visible);
    // 控件名字标签浮在绘图区左上角，占了多宽：左上角的「已暂停」「纵轴手动」从它右边接着画
    void setTitleReserve(int width);

protected:
    void showEvent(QShowEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    bool event(QEvent *event) override;  // 只为了管住提示框(见 cpp)

private:
    void onTick();
    void updateRefreshRate();
    void countFrameRate();
    void drawHint(QPainter &painter, const QString &text);
    QRectF plotRect() const;            // 画曲线的区域(四周留给坐标轴文字)
    // 滚轮缩放横轴：只改目标点数，定时器每帧往目标靠近一点(先快后慢，约 0.2 秒到位)，不一下跳过去
    void zoomX(double factor, double x);
    void stepZoom();
    // 缩放到 newSize 帧：暂停时以鼠标 x 处为中心，实时滚动时以最右边为中心
    void zoomXTo(qsizetype newSize, double x);
    void zoomY(double factor, double y);  // 以像素高度 y 处的值为中心缩放纵轴

    // 帧编号 ↔ 横坐标像素，值 ↔ 纵坐标像素。跟画曲线用的换算一样，鼠标操作和画游标都用它
    double xOfFrame(const TimeWindow::Range &range, qint64 frame) const;
    qint64 frameAtX(const TimeWindow::Range &range, double x) const;
    double yOfValue(double value) const;
    double valueAtY(double y) const;
    // 横坐标 x 附近(几个像素以内)有没有测量游标：有就返回是哪条，没有返回 -1
    int cursorNear(double x) const;

    void drawCursors(QPainter &painter, const TimeWindow::Range &range, const QList<int> &channels, double top);
    void drawHover(QPainter &painter, const TimeWindow::Range &range, const QList<int> &channels);

    ChannelStore *m_store;
    TimeWindow *m_window;
    QTimer *m_timer;  // 定时重画
    bool m_pointsOnly = false;
    QTimer *m_zoomTimer = nullptr;  // 滚轮缩放的过渡
    QElapsedTimer m_zoomClock;
    double m_zoomCurrent = 0.0;  // 过渡中现在的点数(带小数，按整数去设 TimeWindow)
    double m_zoomTarget = 0.0;   // 滚轮滚到的目标点数
    double m_zoomX = 0.0;        // 以哪个横坐标为中心(最后一次滚轮时鼠标的位置)

    bool m_showAll = false;
    QSet<int> m_shown;  // 不是"显示全部"时，要显示的通道编号

    qint64 m_lastPaintedTotal = -1;  // 上次画的时候一共收到了多少帧，没新数据就不重画

    // 纵轴范围。自适应时每次画完记下当时的范围，切到手动时就从看到的样子接着调
    bool m_autoY = true;
    double m_yMin = -1.0;
    double m_yMax = 1.0;
    // 自适应时纵轴不一下跳到新范围，而是滑过去(见 AxisSmoother)。还在滑的时候没有新数据也要接着重画
    AxisSmoother m_ySmoother;
    QElapsedTimer m_ySmoothClock;  // 两次重画隔了多久，平滑按时间走，跟刷新率无关
    bool m_yAnimating = false;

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
    int m_dragCursor = -1;
    TimeWindow::Cursor m_activeCursor = TimeWindow::CursorB;

    bool m_infoVisible = true;
    int m_titleReserve = 0;
    double m_yAxisRight = 48;  // 纵轴刻度数字那一条的右边：鼠标在它左边滚轮缩放纵轴(每次重画时更新)

    QElapsedTimer m_fpsClock;
    int m_paintsThisSecond = 0;
    int m_fps = 0;
};
