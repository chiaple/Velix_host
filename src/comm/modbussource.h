#pragma once

#include <QElapsedTimer>
#include <QJsonObject>
#include <QList>
#include <QSet>

#include "comm/datasource.h"
#include "comm/modbus.h"
#include "comm/serialoptions.h"

class QTimer;

// Modbus 连接的参数：走串口(RTU)还是网络(TCP)、站号、轮询间隔、要读哪些点
struct ModbusConfig
{
    enum class Mode { Rtu, Tcp };
    Mode mode = Mode::Rtu;
    QString port;               // RTU：串口
    qint32 baudRate = 9600;
    SerialOptions serial;       // RTU：数据位、校验、停止位(很多仪表是 8E1)
    QString host = QStringLiteral("192.168.1.10");  // TCP
    quint16 tcpPort = 502;
    quint8 slave = 1;           // 站号(TCP 里叫单元号)
    int intervalMs = 100;       // 每隔多久读一轮
    int timeoutMs = 500;        // 一条请求等多久没应答算超时
    QList<Modbus::Point> points;

    QJsonObject toJson() const;
    static ModbusConfig fromJson(const QJsonObject &json);
};

// Modbus 主站数据源：按配置一轮一轮地读寄存器，每读完一轮把所有点的值打包成一帧 JustFloat 交给后面，
// 连上时先发一行 "#CH 名字[单位],…" 和 "#DT 间隔"，所以通道名、单位、横轴时间都不用另外设置。
// 读不到的点这一帧是空值(NaN)，出错 / 恢复时在命令行提示一次。
//
// 命令行、指令、按钮发的文字当写命令：
//   W 名字 值     按这个点的类型写(16 位用 06，32 位用 16，线圈用 05)
//   W 地址 值     不在读取列表里的也能写：40101 这种写保持寄存器(06)，00005 这种写线圈(05)；
//                 只写数字编号(W 99 5)是从 0 开始的保持寄存器编号。寄存器的值是 0~65535 或 -32768~32767
// 写命令插在两次读之间发，写完在命令行提示结果，同时发 writeResult 给自动化(流程的「等待」、规则能等到它)
class ModbusSource : public DataSource
{
    Q_OBJECT

public:
    explicit ModbusSource(QObject *parent = nullptr);
    ~ModbusSource() override;

    // RTU 马上打开串口；TCP 开始连，连上才发 opened。参数不对返回 false
    bool open(const ModbusConfig &config, QString *error = nullptr);

    void close() override;
    bool isOpen() const override;
    bool isConnecting() const override;
    qint64 write(const QByteArray &data) override;
    QString description() const override;

    // 给测试用：直接塞一个已经建好的收发通道(假设备)，不用真的串口 / 网络
    void openWithTransport(const ModbusConfig &config, DataSource *transport);

signals:
    // 写的结果，固定格式的一行，交给自动化(跟设备发来的文字行一样，流程「等待」、规则都能用)：
    //   MODBUS OK 40101 5            写成了(目标是命令里写的名字或地址，后面是值)
    //   MODBUS FAIL 40101 5 原因     没写成：超时、异常码、只读、看不懂的命令……
    void writeResult(const QString &line);

private:
    struct Request
    {
        QByteArray pdu;
        quint8 function = 0;
        int block = -1;     // 读：第几段；写：-1
        QString what;       // 写：提示里用的说明
        QString target;     // 写：命令里写的名字或地址(给 writeResult)
        QString value;      // 写：命令里写的值
    };

    void attach(DataSource *transport);
    void onOpened();
    void onBytes(const QByteArray &data);
    void startCycle();
    void next();
    void send(const Request &request);
    void finish(const Modbus::Response *response);  // nullptr = 超时
    void reportBlock(int block, const QString &error);
    bool queueWrite(const QString &line, QString *error);

    ModbusConfig m_config;
    QList<Modbus::Block> m_blocks;
    QList<double> m_values;
    DataSource *m_transport = nullptr;
    QTimer *m_timeout;
    QTimer *m_pollTimer;
    QElapsedTimer m_cycleTime;
    int m_nextBlock = 0;
    bool m_hasPending = false;
    Request m_pending;
    QList<Request> m_writes;
    QByteArray m_buffer;
    quint16 m_transaction = 0;
    QHash<int, QString> m_blockErrors;  // 哪几段正在出错(只在变化时提示)
    bool m_open = false;
};
