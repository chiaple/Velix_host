#include "ui/glowfader.h"

#include <QTimer>

#include <cmath>

namespace {

constexpr double kFadeMs = 300.0;      // 渐变的时间常数：约 3 倍(1 秒左右)基本到位
constexpr double kBreathMs = 2000.0;   // 一明一暗一个来回
constexpr double kBreathMin = 0.45;    // 呼吸最暗时的亮度
constexpr int kTickMs = 16;            // 变颜色、亮灭时：约 60 次 / 秒
constexpr int kBreathTickMs = 33;      // 只剩呼吸时：约 30 次 / 秒
constexpr double kPi = 3.14159265358979323846;  // M_PI 在 MSVC 上要另开宏，自己写一个

}  // namespace

GlowFader::GlowFader(QObject *parent)
    : QObject(parent)
    , m_timer(new QTimer(this))
{
    m_timer->setInterval(kTickMs);  // 只在变化中、呼吸中跑
    connect(m_timer, &QTimer::timeout, this, &GlowFader::tick);
    m_clock.start();
}

void GlowFader::setTarget(const QColor &color, bool breathe)
{
    const bool on = color.isValid() && color.alpha() > 0;
    // 目标没变(有的地方定时反复设同一个颜色)：什么都不做，不然每次都切回每秒 60 次
    if (m_timer->isActive() && m_targetLevel == (on ? 1.0 : 0.0) && m_targetBreathe == (on && breathe ? 1.0 : 0.0)
        && (!on || (m_tr == color.redF() && m_tg == color.greenF() && m_tb == color.blueF())))
        return;
    if (on) {
        m_tr = color.redF();
        m_tg = color.greenF();
        m_tb = color.blueF();
        if (m_level <= 0.0) {  // 从灭的开始亮：直接用新颜色，不从上次的颜色变过来
            m_r = m_tr;
            m_g = m_tg;
            m_b = m_tb;
        }
    }
    // 关灯时颜色不变，只降亮度：不会熄灭途中变成黑色或别的颜色
    m_targetLevel = on ? 1.0 : 0.0;
    m_targetBreathe = on && breathe ? 1.0 : 0.0;
    m_timer->setInterval(kTickMs);  // 目标变了：先按 60 次 / 秒渐变过去
    if (!m_timer->isActive()) {
        m_lastMs = m_clock.elapsed();
        m_timer->start();
    }
}

void GlowFader::tick()
{
    const qint64 now = m_clock.elapsed();
    const double dt = double(now - m_lastMs);
    m_lastMs = now;
    // 每帧往目标靠一部分(指数逼近)：帧率高低不影响快慢
    const double k = 1.0 - std::exp(-dt / kFadeMs);
    auto approach = [k](double &value, double target) {
        value += (target - value) * k;
        if (std::abs(target - value) < 0.002)
            value = target;
    };
    approach(m_r, m_tr);
    approach(m_g, m_tg);
    approach(m_b, m_tb);
    approach(m_level, m_targetLevel);
    approach(m_breathe, m_targetBreathe);

    const bool settled = m_r == m_tr && m_g == m_tg && m_b == m_tb && m_level == m_targetLevel
                         && m_breathe == m_targetBreathe;
    if (settled && m_breathe == 0.0)  // 到位了、也不呼吸：停下，不白跑
        m_timer->stop();
    // 只剩呼吸(颜色、亮度都到位了)：每秒 30 次就够，明暗变化慢，看不出跟 60 次的差别，
    // 重画少一半(VELIX 的光晕会带着工具栏左边一块一起重画)。还在变颜色、亮灭时用 60 次
    else
        m_timer->setInterval(settled ? kBreathTickMs : kTickMs);
    emit changed();
}

QColor GlowFader::color() const
{
    return QColor::fromRgbF(float(m_r), float(m_g), float(m_b));
}

double GlowFader::level() const
{
    return m_level;
}

double GlowFader::brightness() const
{
    // 呼吸：余弦曲线，1 → kBreathMin → 1，两头和中间都是平滑的
    const double phase = double(m_clock.elapsed() % qint64(kBreathMs)) / kBreathMs;
    const double breath = kBreathMin + (1.0 - kBreathMin) * (0.5 + 0.5 * std::cos(2.0 * kPi * phase));
    return m_level * (1.0 - m_breathe * (1.0 - breath));
}
