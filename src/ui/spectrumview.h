#pragma once

#include <QElapsedTimer>
#include <QList>
#include <QWidget>

#include <functional>
#include <vector>

#include "analysis/axissmoother.h"
#include "analysis/spectrum.h"

class ChannelStore;
class FrameRateMeter;
class TimeWindow;
class QTimer;
template <typename Result> class LatestComputation;

// 频谱图：把上面波形图正在显示的那一段数据做 FFT，画出每个频率上的幅值。
// 画哪几个通道跟着波形图走；用哪一段数据跟着共用的 TimeWindow 走(缩放、暂停、往回翻都跟着变)。
//
// 横轴是频率(Hz)，要知道每秒多少个点才能换算：默认用实测帧率，也可以手动填。
//
// 鼠标操作：
//   滚轮       缩放频率轴，以鼠标处的频率为中心
//   左右拖动   平移频率轴
//   双击       显示全部频率(0 ~ 采样率的一半)
//   鼠标悬停   竖线读出那里的频率
class SpectrumView : public QWidget
{
    Q_OBJECT

public:
    // std::function：能装"任何可以像函数一样调用的东西"，比如 lambda。
    // 跟 C 的函数指针一个用途，但 lambda 可以带着 this 之类的上下文一起装进去
    using ChannelFilter = std::function<bool(int index)>;

    SpectrumView(ChannelStore *store, TimeWindow *window, FrameRateMeter *meter, QWidget *parent = nullptr);

    // 第 index 个通道要不要画，由波形控件告诉它(跟上面的波形图同一套选择)
    void setChannelFilter(ChannelFilter filter);

    // 采样率：0 表示自动(用实测帧率)，否则就用这个值，单位 Hz
    double manualSampleRate() const { return m_manualRate; }
    void setManualSampleRate(double hz);

    // 纵轴用 dB(20·log₁₀ 幅值)：小的谐波也看得见
    bool isDecibel() const { return m_decibel; }
    void setDecibel(bool decibel);
    // 谐波表(右键「谐波表」)：右上角列出每个通道基波和各次谐波的幅值、占基波的百分比，最下面一行是 THD
    bool harmonicsShown() const { return m_harmonicsShown; }
    void setHarmonicsShown(bool shown)
    {
        m_harmonicsShown = shown;
        update();
    }
    // 谐波表的基波频率：0 = 自动(频谱里最高的峰)，否则在这个频率附近找基波。
    // 某次谐波比基波还大时自动会认错，要手动填
    double fundamentalHz() const { return m_fundamentalHz; }
    void setFundamentalHz(double hz)
    {
        m_fundamentalHz = hz > 0.0 ? hz : 0.0;
        update();
    }

    // 自动纵轴的范围变了时滑过去还是一下跳过去(「设置」里的「纵轴平滑」总开关)
    bool ySmoothing() const { return m_ySmoother.isEnabled(); }
    void setYSmoothing(bool on)
    {
        m_ySmoother.setEnabled(on);
        update();
    }

    // 右上角的采样率、分辨率：平时显示，鼠标移到控件上时由控件关掉
    void setInfoVisible(bool visible);

    // 现在用的采样率，0 表示还不知道
    double sampleRate() const;
    // 当前已经完成的结果（界面线程访问，有效期到下次 analysisReady）。
    const Spectrum::Result *spectrum(int channel) const;

signals:
    void analysisReady();

protected:
    void paintEvent(QPaintEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    struct Trace
    {
        int channel = 0;
        Spectrum::Result spectrum;
    };
    struct Analysis
    {
        std::vector<Trace> traces;
        qint64 firstFrame = 0;
        qsizetype rangePoints = 0;
        qsizetype usedPoints = 0;
        double rate = 0;
        QList<int> channels;
        QList<quint64> revisions;
    };

    void onTick();
    void recompute();
    QList<quint64> inputRevisions(const QList<int> &channels) const;
    QRectF plotRect() const;
    double maxFrequency() const;  // 能显示的最高频率 = 采样率的一半
    void viewRange(double &low, double &high) const;
    void setViewRange(double low, double high);
    double toDisplay(float amplitude) const;  // 线性就是原值，dB 模式换算成 dB
    void drawHint(QPainter &painter, const QString &text);
    // 画谐波表，返回它占的地方(没画出来返回空的)，别的提示绕开它
    QRectF drawHarmonics(QPainter &painter, const QRectF &plot);

    QTimer *m_timer = nullptr;
    ChannelStore *m_store;
    TimeWindow *m_window;
    FrameRateMeter *m_meter;
    ChannelFilter m_filter;

    double m_manualRate = 0.0;
    bool m_decibel = false;
    // 纵轴不一下跳到新范围，而是滑过去(跟波形图一样，见 AxisSmoother)
    AxisSmoother m_ySmoother;
    QElapsedTimer m_ySmoothClock;
    bool m_yAnimating = false;  // 还在滑：没有新数据也要接着重画
    bool m_infoVisible = true;
    bool m_harmonicsShown = false;
    double m_fundamentalHz = 0.0;

    // 算好的频谱。数据、通道、采样率都没变就不重算(暂停时不用一遍遍算同样的东西)
    std::vector<Trace> m_traces;
    qint64 m_lastFirstFrame = -1;
    qsizetype m_lastCount = -1;
    QList<int> m_lastChannels;
    QList<quint64> m_lastRevisions;
    double m_lastRate = 0.0;
    bool m_dirty = true;
    LatestComputation<Analysis> *m_analysis = nullptr;
    qsizetype m_usedPoints = 0;   // 这次 FFT 用了多少个点
    qsizetype m_rangePoints = 0;  // 波形图显示了多少个点(太多时只算最近的一部分)

    // 频率显示范围。m_fullRange 时跟着采样率走，总是 0 ~ 一半采样率
    bool m_fullRange = true;
    double m_low = 0.0;
    double m_high = 1.0;

    bool m_dragging = false;
    double m_dragStartX = 0.0;
    double m_dragStartLow = 0.0;
    double m_dragStartHigh = 0.0;

    double m_hoverX = -1.0;  // 鼠标在绘图区里的横坐标，-1 表示不在
};
