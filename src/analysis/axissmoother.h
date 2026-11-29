#pragma once

// 纵轴范围平滑：自动纵轴算出来的范围是"目标"，显示的范围每一帧往目标靠近一点，
// 来了一个很大的数，纵轴在零点几秒里滑过去，而不是一下跳过去。
//
// 跟单片机里的一阶低通滤波 y += (x - y) × k 是一回事，只是 k 按两帧之间隔了多久算
// (k = 1 - e^(-间隔 / 时间常数))，屏幕刷新快慢不一样，滑过去用的时间都一样。
// 范围变大和变小用不同的时间常数：
//   - 变大快(kGrowMs)：新来的数据超出了现在的范围，越快露出来越好，不然要被切掉一会儿
//   - 变小慢(kShrinkMs)：数据收回去了，纵轴慢慢收紧，看着稳，不会一抖一抖
// 纯计算，不碰界面，方便写单元测试
class AxisSmoother
{
public:
    static constexpr double kGrowMs = 80.0;     // 变大：大约 0.25 秒到位(3 倍时间常数走完 95%)
    static constexpr double kShrinkMs = 300.0;  // 变小：大约 1 秒到位

    // 还没有显示过任何范围：下一次 step 直接跳到目标(刚打开、刚清空数据时不用从 0 滑过去)
    bool isValid() const { return m_valid; }
    void reset() { m_valid = false; }

    // 关掉平滑(「设置」→「常规」里的「纵轴平滑」)：每一步都直接到目标，跟以前一样一下跳过去
    void setEnabled(bool enabled) { m_enabled = enabled; }
    bool isEnabled() const { return m_enabled; }

    // 从这个范围开始滑(比如手动纵轴双击恢复自动：从现在看到的范围滑到自动算出的范围)
    void setCurrent(double low, double high);

    // 往目标走一步。elapsedMs：离上一步过了多久。返回 true = 还没到，下一帧要接着画
    bool step(double targetLow, double targetHigh, double elapsedMs);

    double low() const { return m_low; }
    double high() const { return m_high; }

private:
    bool m_valid = false;
    bool m_enabled = true;
    double m_low = 0.0;
    double m_high = 0.0;
};

// 自动纵轴的目标范围，带一点"迟滞"：数据还在现在的目标里、又占了它的大半时，目标不动。
// 不这样的话，窗口里的最大、最小值一变(一个尖峰滚进来、滚出去)目标就跟着变，纵轴几乎一直在滑，
// 每一帧都要整张重画；纵轴不动时只画右边新进来的几列(见 WaveformView 的滚动缓存)，快好几倍。
//   - 数据超出目标：目标放大到数据范围再上下各留 kGrowPadding，小幅的新高不会马上又超出
//   - 数据收到目标的 kShrinkRatio 以下：目标收紧到数据范围上下各留 kPadding
// 纯计算，不碰界面
class AutoRangeTarget
{
public:
    static constexpr double kPadding = 0.05;
    static constexpr double kGrowPadding = 0.10;
    static constexpr double kShrinkRatio = 0.6;

    void reset() { m_valid = false; }
    bool isValid() const { return m_valid; }
    // 关掉时每次都按数据上下各留 kPadding(以前的做法)
    void setHysteresis(bool on) { m_hysteresis = on; }
    // 这一帧数据的最小、最大值(已经处理过全是 NaN、一条直线的情况)，算出目标
    void update(double dataLow, double dataHigh);
    double low() const { return m_low; }
    double high() const { return m_high; }

private:
    bool m_valid = false;
    bool m_hysteresis = true;
    double m_low = 0.0;
    double m_high = 0.0;
};

// 滚轮缩放的平滑(手动范围时)：滚一格只定一个目标范围，画的时候每一帧往目标靠一点(一阶低通，
// 时间常数 kZoomMs，约 0.2 秒到位，跟横轴缩放一样)。连着滚时在还没到位的目标上接着缩放，滚得快放得快。
// 波形图的纵轴、XY 散点的两个轴、3D 轨迹时间轴视角的纵轴都用它。纯计算，不碰界面
class ZoomSmoother
{
public:
    static constexpr double kZoomMs = 60.0;

    bool isActive() const { return m_active; }
    void stop() { m_active = false; }
    double targetLow() const { return m_targetLow; }
    double targetHigh() const { return m_targetHigh; }

    // 以 center 为中心缩放 factor 倍(小于 1 放大)。low / high 是现在看到的范围：
    // 还在过渡中就在目标上接着缩放，没在过渡就从看到的范围开始。缩得太小(或不合法)不改，返回 false
    bool zoom(double low, double high, double center, double factor);

    // 往目标走一步：low / high 改成这一帧该显示的范围。返回 true = 还没到，下一帧要接着画
    bool step(double &low, double &high, double elapsedMs);

private:
    bool m_active = false;
    double m_targetLow = 0.0;
    double m_targetHigh = 1.0;
};
