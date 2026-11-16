#pragma once

#include <QByteArray>
#include <QElapsedTimer>

#include "comm/datasource.h"
#include "comm/simulatedbootloader.h"

class QTimer;

// 测试数据源：不接硬件，自己生成演示数据。跟串口一样实现 DataSource，
// 生成的字节交给同一个解码器，后面的通道、波形、命令行流程和真串口完全一样。
//
// 字节流里故意混着几种格式，顺便演示混合流分离：
//   开头一行 "#CH ..."          16 个通道的名称和单位（7 路波形 + 横滚 / 俯仰 / 航向 + A / B / C 三相电流
//                               + 状态 + 风 X / 风 Y）；勾了「温度阵列」再加 48 路(6 行 × 8 列)
//   接着一行 "#DT 1ms"          每帧间隔，横轴按时间显示
//   JustFloat 波形帧            每秒 kFrameRate 帧
//   每秒一行文字                "测试数据：已运行 N 秒"
//   状态变了一行                "状态：运行"、"[WARN] 温度偏高"、"[ERROR] 过流保护"(事件流、自动化规则用)
//   发给它的命令                回一行 "收到命令：xxx"
//
// 发 f 或 e 给它，它就像板子的 Bootloader 一样进入升级模式：波形停下，每秒发一个 'C'，
// 用 XMODEM / YMODEM 收文件，收完回一行文件名、大小、CRC32，再回到平时的样子。不接板子也能试传文件
class SimulatedSource : public DataSource
{
    Q_OBJECT

public:
    static constexpr int kFrameRate = 1000;

    explicit SimulatedSource(QObject *parent = nullptr);

    void open();
    // 附带 6×8 温度阵列(多 48 路，给阵列图用)。下次 open() 起生效
    void setArrayEnabled(bool enabled) { m_arrayEnabled = enabled; }
    bool isArrayEnabled() const { return m_arrayEnabled; }
    static constexpr int kArrayRows = 6;
    static constexpr int kArrayColumns = 8;

    // 下次 open() 起，前两路替换为噪声输入和一阶低通输出。
    void setFrequencyResponseEnabled(bool enabled) { m_frequencyResponseEnabled = enabled; }
    void setImageEnabled(bool enabled) { m_imageEnabled = enabled; }
    // 性能场景独立于演示信号，按采样编号生成，调度抖动不会改变信号。
    void setPerformanceTest(bool enabled, int frameRate = 5000, int channels = 8);
    static float performanceSample(qint64 frame, int channel, int frameRate);
    int frameRate() const { return m_performanceEnabled ? m_performanceRate : kFrameRate; }
    void close() override;
    bool isOpen() const override;
    qint64 write(const QByteArray &data) override;
    QString description() const override;

private:
    void generate();

    QTimer *m_timer;
    QElapsedTimer m_clock;        // 从 open() 开始计时
    qint64 m_framesSent = 0;
    qint64 m_secondsReported = 0;
    QByteArray m_pending;         // 下一批跟波形一起发出去的文字(通道描述、命令回显)
    SimulatedBootloader m_bootloader;
    qint64 m_lastPollMs = 0;      // 升级模式下上次发 'C' 的时间
    bool m_arrayEnabled = false;
    bool m_imageEnabled = false;
    bool m_frequencyResponseEnabled = false;
    bool m_performanceEnabled = false;
    int m_performanceRate = 5000, m_performanceChannels = 8;
    double m_responseFilter = 0;
    qint64 m_imageTick = -1;
    int m_lastState = -1;         // 上一帧的「状态」，变了发一行文字
};
