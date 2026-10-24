#pragma once

#include <QByteArray>
#include <QString>

// 「测试数据」里假装的 Bootloader 接收端：收 XMODEM / XMODEM-1K / YMODEM，不接板子也能试传文件。
// 不是 QObject，也不碰定时器：SimulatedSource 把上位机发来的字节交给 feed()，把返回的字节发回去，
// 每秒调一次 poll() 让它发 'C'(还没开始传时)。
//
// 跟真板子一样：进入接收状态后一直发 'C'，第一块是第 0 块就按 YMODEM 收，否则按 XMODEM 收
class SimulatedBootloader
{
public:
    void begin();                       // 进入接收状态
    bool isReceiving() const { return m_receiving; }

    QByteArray feed(QByteArrayView bytes);  // 收到上位机发的字节，返回要回的字节
    QByteArray poll();                      // 每秒调一次：还没开始传就发 'C'；太久没动静就退出

    // 结束后的说明(给命令行看)，比如"收到文件 app.bin，48000 字节，CRC32 1A2B3C4D"
    QString takeReport();

private:
    void finish(const QString &report);

    bool m_receiving = false;
    bool m_started = false;   // 收到第一块了
    bool m_ymodem = false;
    QByteArray m_buffer;      // 还没凑够一整块的字节
    QByteArray m_file;
    QString m_fileName;
    qint64 m_fileSize = -1;
    quint8 m_expected = 1;    // 下一块应该是几号
    int m_eots = 0;
    int m_idleSeconds = 0;
    QString m_report;
};
