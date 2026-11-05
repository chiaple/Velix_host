#pragma once

#include <QColor>
#include <QElapsedTimer>
#include <QObject>

class QTimer;

// 灯(光晕)的颜色和亮度不突变：设一个目标颜色，显示的颜色每帧往目标靠一点，开灯、关灯、换颜色都是渐变的。
// 呼吸(一明一暗)也在这里：呼吸开关同样是渐变的，从常亮切到呼吸、从呼吸切回常亮都不会跳一下。
// 用在 VELIX 外面的光晕和「Δt」按钮的发光上：拿 color() / level() / brightness() 自己画，changed 时重画
class GlowFader : public QObject
{
    Q_OBJECT

public:
    explicit GlowFader(QObject *parent = nullptr);

    // 目标：color 无效或全透明 = 关灯(慢慢熄灭)；breathe = 要不要一明一暗
    void setTarget(const QColor &color, bool breathe);

    QColor color() const;          // 现在显示的颜色(不透明，亮度另算)
    double level() const;          // 开灯程度 0 ~ 1：0 是灭的
    double brightness() const;     // 最终亮度 = 开灯程度 × 呼吸，0 ~ 1
    bool isOn() const { return m_level > 0.0; }

signals:
    void changed();

private:
    void tick();

    double m_r = 0, m_g = 0, m_b = 0;     // 现在显示的颜色
    double m_tr = 0, m_tg = 0, m_tb = 0;  // 目标颜色
    double m_level = 0, m_targetLevel = 0;
    double m_breathe = 0, m_targetBreathe = 0;  // 呼吸的程度：0 常亮，1 完全呼吸
    QTimer *m_timer;
    QElapsedTimer m_clock;   // 呼吸的相位按真实时间算
    qint64 m_lastMs = 0;
};
