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
//   开头一行 "#CH ..."          13 个通道的名称和单位（7 路波形 + 横滚 / 俯仰 / 航向 + A / B / C 三相电流）
//   接着一行 "#DT 1ms"          每帧间隔，横轴按时间显示
//   JustFloat 波形帧            每秒 kFrameRate 帧
//   每秒一行文字                "测试数据：已运行 N 秒"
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
};
