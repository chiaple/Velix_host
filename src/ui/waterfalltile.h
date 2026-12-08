#pragma once

#include <QElapsedTimer>
#include <QWidget>

#include <deque>
#include <vector>

#include "ui/tile.h"

class ChannelStore;
class FrameRateMeter;
class QTimer;
class TimeWindow;
#include <QImage>

#include <array>
#include <limits>

template <typename Result> class LatestComputation;

// 瀑布图的绘图区：一行是一次频谱(横轴频率)，最新的在最上面、往下流，颜色表示强度(dB)。
// 看频率随时间怎么变：变频器扫频、电机加速时的谐波、偶尔冒出来的啸叫
class WaterfallView : public QWidget
{
    Q_OBJECT

public:
    struct Row
    {
        std::vector<float> decibels;  // 每个频点多少 dB
        double binHz = 0.0;
        qint64 msecs = 0;             // 什么时候算的(从开始数的毫秒)
        float maxDb = std::numeric_limits<float>::quiet_NaN();
    };

    explicit WaterfallView(QWidget *parent = nullptr);

    void addRow(Row row);
    void clear();
    const std::deque<Row> &rows() const { return m_rows; }
    void setRange(double decibels)
    {
        if (m_rangeDb == decibels)
            return;
        m_rangeDb = decibels;
        m_pendingShifts = -1;
        update();
    }
    void setInfo(const QString &info) { m_info = info; update(); }
    void setHint(const QString &hint) { m_hint = hint; update(); }
    static constexpr int kMaxRows = 1200;  // 每秒 20 行，留一分钟
    static constexpr int kRowPixels = 2;   // 每行画几像素高

protected:
    void paintEvent(QPaintEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    QRectF plotRect() const;
    QColor colorOf(double ratio) const;  // 0 = 最弱，1 = 最强，按 waterfall0 ~ 4 五个颜色插值

    std::deque<Row> m_rows;  // 最新的在前面
    double m_rangeDb = 60.0;
    QString m_info;
    QString m_hint;
    QPointF m_hover{-1, -1};
    QImage m_image;
    int m_pendingShifts = -1;
    float m_cachedTop = 0.0f;
    double m_cachedRangeDb = 0.0;
    bool m_lutValid = false;
    std::array<QRgb, 5> m_lutStops{};
    std::array<QRgb, 256> m_lut{};
};

// 瀑布图控件：选一个通道，每 50 ms 拿最近 N 个点做一次 FFT，画成一行
class WaterfallTile : public Tile
{
    Q_OBJECT

public:
    WaterfallTile(const QString &title, ChannelStore *store, TimeWindow *window, FrameRateMeter *meter,
                  QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("waterfall"); }
    QSize defaultGridSize() const override { return {120, 60}; }
    QSize minimumGridSize() const override { return {60, 36}; }

    // 现在用的采样率：手动填的 → 1 / Δt → 实测帧率。0 表示还不知道
    double sampleRate() const;
    // 有新数据就提交一行计算(定时器每 50 ms 调一次)。成功提交返回 true，结果异步加入。
    bool captureRow();
    WaterfallView *view() const { return m_view; }

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void channelRemoved(int index) override;
    void channelInserted(int index) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;
    void fillContextMenu(QMenu *menu) override;

private:
    void refreshInfo();

    ChannelStore *m_store;
    TimeWindow *m_window;
    FrameRateMeter *m_meter;
    WaterfallView *m_view;
    QTimer *m_timer = nullptr;
    struct Analysis
    {
        WaterfallView::Row row;
        qint64 total = -1;
    };
    LatestComputation<Analysis> *m_analysis = nullptr;
    qint64 m_completedTotal = -1;
    QElapsedTimer m_clock;

    int m_channel = 0;
    int m_points = 1024;        // 一次 FFT 用多少个点
    double m_rangeDb = 60.0;    // 颜色从最强往下多少 dB
    double m_manualRate = 0.0;  // 手动填的采样率，0 = 自动
    qint64 m_lastTotal = -1;    // 上一行算的时候一共收到了多少帧：没新数据就不算
};
