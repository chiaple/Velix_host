#pragma once

#include <QByteArray>
#include <QElapsedTimer>

#include "comm/datasource.h"

class QTimer;

// 测试数据源：不接硬件，自己生成演示数据。跟串口一样实现 DataSource，
// 生成的字节交给同一个解码器，后面的通道、波形、命令行流程和真串口完全一样。
//
// 字节流里故意混着几种格式，顺便演示混合流分离：
//   开头一行 "#CH ..."          6 个通道的名称和单位
//   JustFloat 波形帧            每秒 kFrameRate 帧
//   每秒一行文字                "测试数据：已运行 N 秒"
//   发给它的命令                回一行 "收到命令：xxx"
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
};
