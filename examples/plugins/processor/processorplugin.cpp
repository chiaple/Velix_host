// 信号处理插件例子：一维卡尔曼滤波。function 脚本里这样用：
//   function tick(ctx) {
//       if (!ctx.state.kf) ctx.state.kf = plugins.create("example-kalman", {q: 0.001, r: 0.1});
//       return ctx.state.kf.process([ctx.value("温度")])[0];
//   }
// 输入一路测量值，输出一路滤波后的值；q 是过程噪声，r 是测量噪声(越大越平滑、越慢)
#include <QObject>

#include "velix/velixprocessor.h"

namespace {

class Kalman : public VelixProcessor
{
public:
    explicit Kalman(const QJsonObject &params)
        : m_q(params.value("q").toDouble(0.001))
        , m_r(params.value("r").toDouble(0.1))
    {
    }

    QList<double> process(const QList<double> &inputs) override
    {
        if (inputs.isEmpty())
            return {m_x};
        const double z = inputs.first();
        if (!m_started) {
            m_x = z;
            m_started = true;
            return {m_x};
        }
        m_p += m_q;                     // 预测
        const double k = m_p / (m_p + m_r);
        m_x += k * (z - m_x);           // 更新
        m_p *= 1.0 - k;
        return {m_x};
    }
    void reset() override
    {
        m_started = false;
        m_p = 1.0;
    }

private:
    double m_q;
    double m_r;
    double m_x = 0.0;
    double m_p = 1.0;
    bool m_started = false;
};

class KalmanPlugin : public QObject, public VelixProcessorPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID VelixProcessorPlugin_iid)
    Q_INTERFACES(VelixProcessorPlugin)

public:
    QString type() const override { return QStringLiteral("example-kalman"); }
    QString name() const override { return QStringLiteral("一维卡尔曼滤波(例子)"); }
    QString description() const override { return QStringLiteral("输入 [测量值]，输出 [估计值]；参数 q(过程噪声)、r(测量噪声)"); }
    VelixProcessor *create(const QJsonObject &params) const override { return new Kalman(params); }
};

} // namespace

#include "processorplugin.moc"
