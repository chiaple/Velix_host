#include "comm/simulatedsource.h"

#include <QRandomGenerator>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

namespace {

// 每 5 ms 发一批，跟 USB 转串口差不多(它每 1~2 ms 到一批)。
// 原来 20 ms 一批，一秒只有 50 批，波形图有新数据才重画，所以最多只能画 50 次/秒
constexpr int kTimerIntervalMs = 5;
constexpr double kTwoPi = 6.283185307179586;

// 通道名和单位，跟 generate() 里生成的 13 路信号一一对应。量程故意不一样，方便试多个波形图；
// 第 8 ~ 10 路是姿态（横滚 / 俯仰 / 航向，单位度），给姿态仪控件用；
// 最后三路是三相电流(50 Hz、峰值 10 A，C 相小 5%)，给光环控件用。新的往最后加，前面的编号不变
// 后面跟一行 #DT：每秒 kFrameRate(1000)帧，每帧 1 ms，横轴直接按时间显示
const char kChannelInfo[] = "#CH 正弦,余弦,方波,三角波,锯齿波[%],带噪声[mV],谐波[A],横滚[°],俯仰[°],航向[°],"
                            "A相[A],B相[A],C相[A]\r\n"
                            "#DT 1ms\r\n";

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

    m_clock.start();
    m_framesSent = 0;
    m_secondsReported = 0;
    m_pending = kChannelInfo;  // 一开始先告诉上位机通道叫什么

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

QString SimulatedSource::description() const
{
    return tr("测试数据 · %1 帧/秒").arg(kFrameRate);
}

void SimulatedSource::generate()
{
    // 定时器不会分毫不差地每 20 ms 触发一次。按实际过去了多少时间算"应该发到第几帧"，
    // 少发的这次补上，长时间跑下来速率才准
    const qint64 due = m_clock.elapsed() * kFrameRate / 1000;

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

    for (; m_framesSent < due; ++m_framesSent) {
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
            // 三相电流：峰值 10 A、50 Hz、正序，C 相故意小 5%(光环的余辉是个略扁的椭圆)，带一点噪声
            float(10.0 * std::cos(kTwoPi * 50.0 * t) + noise * 0.005),
            float(10.0 * std::cos(kTwoPi * 50.0 * t - kTwoPi / 3.0) + noise * 0.005),
            float(9.5 * std::cos(kTwoPi * 50.0 * t + kTwoPi / 3.0) + noise * 0.005),
        };
        appendJustFloat(bytes, values, int(std::size(values)));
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
