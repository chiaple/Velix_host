#include "comm/simulatedsource.h"
#include "comm/imageframe.h"

#include <QRandomGenerator>
#include <QTimer>
#include <QPainter>
#include <QPolygonF>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

namespace {

// 每 5 ms 发一批，跟 USB 转串口差不多(它每 1~2 ms 到一批)。
// 原来 20 ms 一批，一秒只有 50 批，波形图有新数据才重画，所以最多只能画 50 次/秒
constexpr int kTimerIntervalMs = 5;
constexpr double kTwoPi = 6.283185307179586;

// 通道名和单位，跟 generate() 里生成的信号一一对应。量程故意不一样，方便试多个波形图；
// 第 8 ~ 10 路是姿态（横滚 / 俯仰 / 航向，单位度），给姿态仪控件用；
// 第 11 ~ 13 路是三相电流(50 Hz、峰值 10 A，C 相小 5%)，看三相波形、谐波用；
// 第 14 路「状态」0 停机 / 1 运行 / 2 警告 / 3 故障，给枚举显示、状态灯、开关用；
// 第 15、16 路是一个慢慢转向、带阵风的风矢量，给粒子流用。
// 勾了温度阵列再加 6×8 = 48 路 T1-1 ~ T6-8(一行一行排)，给阵列图用。新的往最后加，前面的编号不变
// 后面跟一行 #DT：每秒 kFrameRate(1000)帧，每帧 1 ms，横轴直接按时间显示
QByteArray channelInfo(bool array, bool frequencyResponse)
{
    QByteArray info = "#CH 正弦,余弦,方波,三角波,锯齿波[%],带噪声[mV],谐波[A],横滚[°],俯仰[°],航向[°],"
                      "A相[A],B相[A],C相[A],状态,风 X[m/s],风 Y[m/s]";
    if (array) {
        for (int r = 1; r <= SimulatedSource::kArrayRows; ++r) {
            for (int c = 1; c <= SimulatedSource::kArrayColumns; ++c)
                info += QStringLiteral(",T%1-%2[°C]").arg(r).arg(c).toUtf8();
        }
    }
    if (frequencyResponse) info.replace("#CH 正弦,余弦,", "#CH 频响输入,频响输出,");
    return info + "\r\n#DT 1ms\r\n";
}

// 状态：12 秒一轮，停机 2 秒 → 运行 6 秒 → 警告 2 秒 → 故障 2 秒
int stateAt(double t)
{
    const double phase = std::fmod(t, 12.0);
    return phase < 2.0 ? 0 : phase < 8.0 ? 1 : phase < 10.0 ? 2 : 3;
}

// 小数部分：frac(2.7) = 0.7，用来做周期信号
double frac(double x)
{
    return x - std::floor(x);
}

// 按 JustFloat 格式追加一帧：N 个小端 float + 帧尾 00 00 80 7F
void appendJustFloat(QByteArray &bytes, const float *values, int count)
{
    bytes.append(reinterpret_cast<const char *>(values), qsizetype(count * sizeof(float)));
    bytes.append("\x00\x00\x80\x7f", 4);
}

} // namespace

SimulatedSource::SimulatedSource(QObject *parent)
    : DataSource(parent)
    , m_timer(new QTimer(this))
{
    connect(m_timer, &QTimer::timeout, this, &SimulatedSource::generate);
}

void SimulatedSource::open()
{
    if (isOpen())
        return;

    m_imageTick = -1;
    m_responseFilter = 0;
    m_clock.start();
    m_framesSent = 0;
    m_secondsReported = 0;
    if (m_performanceEnabled) {
        m_pending = "#CH ";
        const QStringList names{tr("阶跃"), tr("尖峰"), tr("量程切换"), tr("密集跳变")};
        for (int c = 0; c < m_performanceChannels; ++c) {
            if (c) m_pending += ',';
            m_pending += QStringLiteral("%1 %2").arg(names[c % 4]).arg(c / 4 + 1).toUtf8();
        }
        m_pending += "\r\n#DT " + QByteArray::number(1000.0 / frameRate(), 'g', 12) + "ms\r\n";
    } else m_pending = channelInfo(m_arrayEnabled, m_frequencyResponseEnabled);  // 一开始先告诉上位机通道叫什么
    m_lastState = -1;

    m_timer->setTimerType(Qt::PreciseTimer);  // 默认的粗略定时 5 ms 会被拖成 10 多 ms
    m_timer->start(kTimerIntervalMs);
    emit opened();
}

void SimulatedSource::close()
{
    if (!isOpen())
        return;

    m_timer->stop();
    m_pending.clear();
    emit closed();
}

bool SimulatedSource::isOpen() const
{
    return m_timer->isActive();
}

// 假装是设备：收到什么命令就回一行，下一批数据里发出去。
// 收到的不是文字(比如十六进制指令 AA 55 01)就按十六进制回，免得回一串乱码
qint64 SimulatedSource::write(const QByteArray &data)
{
    if (!isOpen())
        return -1;

    if (m_bootloader.isReceiving()) {  // 升级模式：字节交给假 Bootloader，它的回复下一批发出去
        m_pending += m_bootloader.feed(data);
        return data.size();
    }

    const QString text = QString::fromUtf8(data).trimmed();
    // QChar::ReplacementCharacter 是 "�"：fromUtf8 碰到不是 UTF-8 的字节就换成它
    const bool printable = std::all_of(text.cbegin(), text.cend(), [](QChar c) {
        return c.isPrint() && c != QChar::ReplacementCharacter;
    });
    if (printable)
        m_pending += tr("收到命令：%1\r\n").arg(text).toUtf8();
    else
        m_pending += tr("收到命令(十六进制)：%1\r\n").arg(QString::fromLatin1(data.toHex(' ').toUpper())).toUtf8();

    // f(Flash 升级)、e(EEPROM 升级)都进升级模式，跟用户的板子菜单一样
    if (text.compare(QLatin1String("f"), Qt::CaseInsensitive) == 0 || text.compare(QLatin1String("e"), Qt::CaseInsensitive) == 0) {
        m_pending += tr("进入升级模式，等待 XMODEM / YMODEM 文件(10 秒没收到就退出)\r\n").toUtf8();
        m_bootloader.begin();
        m_lastPollMs = m_clock.elapsed();
        m_pending += m_bootloader.poll();  // 马上发第一个 'C'
    }
    return data.size();
}

void SimulatedSource::setPerformanceTest(bool enabled, int rate, int channels)
{
    m_performanceEnabled = enabled;
    m_performanceRate = qBound(1, rate, 20000);
    m_performanceChannels = qBound(1, channels, 64);
}

float SimulatedSource::performanceSample(qint64 frame, int channel, int rate)
{
    if (rate <= 0) return 0;
    // 低速时按采样点控制周期，避免整秒采样总落在同一个相位。
    if (rate < 100) {
        const int period = qMax(8, rate);
        const double phase = double(frame % period) / period;
        switch (channel % 4) {
        case 0: return phase < 0.5 ? 800.f : 4000.f;
        case 1: return frame % period == 0 ? 10000.f : 0.f;
        case 2: return float((frame / period % 2 ? 10 : 1) * std::sin(kTwoPi * phase));
        default: return frame % 2 ? 1000.f : -1000.f;
        }
    }
    if (frame < 3) return 0; // 先建立二进制帧锁。
    const double t = double(frame) / rate;
    quint32 bits = quint32(frame) ^ (quint32(channel + 1) * 0x9e3779b9u);
    bits ^= bits >> 16; bits *= 0x7feb352du; bits ^= bits >> 15;
    const double noise = double(bits & 65535) / 32767.5 - 1;
    const int phase = int((frame / rate) % 8) / 2;
    const double scale[] = {0.1, 10, 10000, 1};
    switch (channel % 4) {
    case 0: return float((qint64(t * 4) % 2 ? 4000 : 800) + noise * 2);
    case 1: return frame % qMax(1, rate / 4) == 0 ? 10000.f : float(noise * .1);
    case 2: return float(scale[phase] * std::sin(kTwoPi * 7 * t));
    default: return float(noise * 1000);
    }
}

QString SimulatedSource::description() const
{
    if (m_performanceEnabled)
        return tr("性能测试 · %1 帧/秒 · %2 通道").arg(frameRate()).arg(m_performanceChannels);
    const auto text = m_arrayEnabled ? tr("测试数据 · %1 帧/秒 · 含温度阵列").arg(kFrameRate) : tr("测试数据 · %1 帧/秒").arg(kFrameRate);
    return m_frequencyResponseEnabled ? text + tr(" · 频响测试") : text;
}

void SimulatedSource::generate()
{
    // 定时器不会分毫不差地每 5 ms 触发一次。按实际过去了多少时间算"应该发到第几帧"，
    // 少发的这次补上，长时间跑下来速率才准
    const qint64 due = m_clock.elapsed() * frameRate() / 1000;

    // std::exchange：把 m_pending 的内容拿出来，同时把它清空
    QByteArray bytes = std::exchange(m_pending, QByteArray());

    // 升级模式：只发 Bootloader 的回复和每秒一个 'C'，不发波形和文字(真板子这时也只顾着收文件)
    if (m_bootloader.isReceiving()) {
        if (m_clock.elapsed() - m_lastPollMs >= 1000) {
            m_lastPollMs = m_clock.elapsed();
            bytes += m_bootloader.poll();
        }
    }
    const QString report = m_bootloader.takeReport();
    if (!report.isEmpty()) {
        bytes += (report + QStringLiteral("\r\n")).toUtf8();
        // 回到平时：升级期间没发的波形不补，从现在接着发
        m_framesSent = due;
        m_secondsReported = m_clock.elapsed() / 1000;
    }
    if (m_bootloader.isReceiving()) {
        if (!bytes.isEmpty())
            emit bytesReceived(bytes);
        return;
    }

    // 压测负载过高时分批追赶，避免一个回调长时间霸占界面线程；不跳过采样。
    const qint64 batchEnd = m_performanceEnabled ? qMin(due, m_framesSent + 2048) : due;
    for (; m_framesSent < batchEnd; ++m_framesSent) {
        if (m_performanceEnabled) {
            float frame[64];
            for (int c = 0; c < m_performanceChannels; ++c)
                frame[c] = performanceSample(m_framesSent, c, frameRate());
            appendJustFloat(bytes, frame, m_performanceChannels);
            continue;
        }
        const double t = double(m_framesSent) / kFrameRate;  // 这一帧的时间，秒
        const double noise = QRandomGenerator::global()->bounded(40.0) - 20.0;

        const float values[] = {
            float(std::sin(kTwoPi * 1.0 * t)),                         // 正弦，1 Hz
            float(std::cos(kTwoPi * 1.0 * t)),                         // 余弦，1 Hz
            frac(0.5 * t) < 0.5 ? 1.0f : -1.0f,                        // 方波，0.5 Hz
            float(4.0 * std::abs(frac(0.25 * t) - 0.5) - 1.0),         // 三角波，0.25 Hz，-1 ~ 1
            float(100.0 * frac(0.2 * t)),                              // 锯齿波，0.2 Hz，0 ~ 100
            float(500.0 + 100.0 * std::sin(kTwoPi * 0.1 * t) + noise), // 慢变化加噪声
            // 像电机相电流：50 Hz 基波加 5 次、7 次谐波，打开频谱能看到 50 / 250 / 350 Hz 三根峰
            float(std::sin(kTwoPi * 50.0 * t) + 0.15 * std::sin(kTwoPi * 250.0 * t)
                  + 0.08 * std::sin(kTwoPi * 350.0 * t)),
            // 姿态幅度大、转得快一点，3D 姿态控件看起来更明显
            float(55.0 * std::sin(kTwoPi * 0.22 * t)),        // 横滚，±55°，约 4.5 秒一个来回
            float(28.0 * std::sin(kTwoPi * 0.16 * t + 0.7)),  // 俯仰，±28°
            float(360.0 * frac(0.06 * t)),                    // 航向，0~360°，约 29°/秒
            // 三相电流：峰值 10 A、50 Hz、正序，C 相故意小 5%(三相不平衡)，带一点噪声
            float(10.0 * std::cos(kTwoPi * 50.0 * t) + noise * 0.005),
            float(10.0 * std::cos(kTwoPi * 50.0 * t - kTwoPi / 3.0) + noise * 0.005),
            float(9.5 * std::cos(kTwoPi * 50.0 * t + kTwoPi / 3.0) + noise * 0.005),
        };
        float frame[64];
        int n = 0;
        for (float v : values)
            frame[n++] = v;

        // 状态：变了发一行文字，像设备打日志
        const int state = stateAt(t);
        frame[n++] = float(state);
        if (state != m_lastState) {
            m_lastState = state;
            static const char *const kStateText[] = {
                QT_TRANSLATE_NOOP("SimulatedSource", "状态：停机"),
                QT_TRANSLATE_NOOP("SimulatedSource", "状态：运行，转速 1500 rpm"),
                QT_TRANSLATE_NOOP("SimulatedSource", "[WARN] 温度偏高 72.4 °C"),
                QT_TRANSLATE_NOOP("SimulatedSource", "[ERROR] 过流保护，2 秒后自动恢复"),
            };
            bytes += (tr(kStateText[state]) + QStringLiteral("\r\n")).toUtf8();
        }

        // 风：风速 6 m/s 上下慢慢变、偶尔一阵大风，风向在 40° 左右来回摆 ±70°
        const double gust = std::max(0.0, std::sin(kTwoPi * 0.07 * t)) * 4.0 * std::max(0.0, std::sin(kTwoPi * 0.9 * t));
        const double speed = 6.0 + 2.5 * std::sin(kTwoPi * 0.03 * t) + gust;
        const double heading = (40.0 + 70.0 * std::sin(kTwoPi * 0.025 * t)) * kTwoPi / 360.0;
        frame[n++] = float(speed * std::cos(heading));
        frame[n++] = float(speed * std::sin(heading));

        // 温度阵列：左凉右热(右边像功率器件)，一个热点绕着板子慢慢转；
        // 故障时右上角(第 2 行第 7 列附近)多一块很烫的地方，存了正常时的参考就能看出来
        if (m_arrayEnabled) {
            const double hx = 3.5 + 2.6 * std::cos(kTwoPi * 0.05 * t);
            const double hy = 2.5 + 1.6 * std::sin(kTwoPi * 0.05 * t);
            for (int r = 0; r < kArrayRows; ++r) {
                for (int c = 0; c < kArrayColumns; ++c) {
                    double temp = 28.0 + 1.6 * c + 0.4 * r;
                    temp += 16.0 * std::exp(-((c - hx) * (c - hx) + (r - hy) * (r - hy)) / 2.5);
                    if (state == 3)
                        temp += 30.0 * std::exp(-((c - 6.0) * (c - 6.0) + (r - 1.0) * (r - 1.0)) / 1.2);
                    frame[n++] = float(temp + noise * 0.004);
                }
            }
        }
        if (m_frequencyResponseEnabled) {
            // 前三帧用零建立 JustFloat 通道锁，避免随机噪声字节在锁定前碰巧像文本换行。
            frame[0] = m_framesSent < 3 ? 0.0f : float(noise / 20.0);
            m_responseFilter = 0.9 * m_responseFilter + 0.1 * frame[0];
            frame[1] = float(m_responseFilter);
        }
        appendJustFloat(bytes, frame, n);
    }

    // 20 FPS 黑白剪影；轮廓由上位机从每帧图像提取，不另行伪造坐标。
    const qint64 tick = m_clock.elapsed() / 50;
    if (!m_performanceEnabled && m_imageEnabled && tick != m_imageTick) {
        m_imageTick = tick;
        ImageFrame image;
        image.format = ImageFrame::Format::Gray8;
        image.width = 160;
        image.height = 120;
        QImage canvas(160, 120, QImage::Format_RGB32);
        canvas.fill(Qt::white);
        const double phase = double(tick) * 0.05;
        const double flap = 0.2 * std::sin(phase * 3);
        {
            QPainter painter(&canvas);
            painter.translate(80, 60);
            painter.rotate(6 * std::sin(phase));
            painter.scale(60, 45);
            painter.setPen(Qt::NoPen);
            painter.setBrush(Qt::black);
            painter.drawPolygon(QPolygonF{{-1, flap}, {-0.65, -0.1}, {-0.5, -0.35}, {-0.25, -0.1},
                {-0.16, -0.42}, {-0.13, -0.7}, {0, -0.53}, {0.13, -0.7}, {0.16, -0.42},
                {0.25, -0.1}, {0.5, -0.35}, {0.65, -0.1}, {1, flap}, {0.65, 0.22},
                {0.5, 0.04}, {0.35, 0.28}, {0.17, 0.12}, {0.12, 0.6}, {0, 0.8},
                {-0.12, 0.6}, {-0.17, 0.12}, {-0.35, 0.28}, {-0.5, 0.04}, {-0.65, 0.22}});
        }
        const QImage gray = canvas.convertToFormat(QImage::Format_Grayscale8);
        for (int y = 0; y < gray.height(); ++y)
            image.data.append(reinterpret_cast<const char *>(gray.constScanLine(y)), gray.width());
        bytes += image.encode();
    }

    // 每过一秒发一行文字，演示文字和波形混在同一条数据流里
    const qint64 seconds = m_clock.elapsed() / 1000;
    if (seconds > m_secondsReported) {
        m_secondsReported = seconds;
        bytes += tr("测试数据：已运行 %1 秒\r\n").arg(seconds).toUtf8();
    }

    if (!bytes.isEmpty())
        emit bytesReceived(bytes);
}
