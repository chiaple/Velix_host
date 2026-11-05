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
