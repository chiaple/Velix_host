#pragma once

#include <QElapsedTimer>
#include <QJsonObject>
#include <QList>
#include <QSet>

#include "comm/datasource.h"
#include "comm/modbus.h"
#include "comm/modbuscommand.h"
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
    int addressBase = 0;  // 仅影响十进制命令和界面，points 始终保存协议地址

    QJsonObject toJson() const;
    static ModbusConfig fromJson(const QJsonObject &json);
};

// Modbus 主站数据源：按配置一轮一轮地读寄存器，每读完一轮把所有点的值打包成一帧 JustFloat 交给后面，
// 连上时先发一行 "#CH 名字[单位],…" 和 "#DT 间隔"，所以通道名、单位、横轴时间都不用另外设置。
// 读不到的点这一帧是空值(NaN)，出错 / 恢复时在命令行提示一次。
//
// 命令行、指令、按钮、流程发的文字当 Modbus 命令(写法见 comm/modbuscommand.h)：
//   W 名字 值 / W 40101 5 / W16 @2 0x0100 1.5 float32 / W 00001 1,0,1   写
//   R 30001 / R03 @2 40001 4                                             单次读
//   RAW 03 00 00 00 02                                                   原始 PDU
// 命令插在两次读之间发，做完在命令行提示结果，同时发 writeResult 给自动化(流程的「等待」、规则能等到它)
class ModbusSource : public DataSource
{
    Q_OBJECT

public:
    struct Statistics {
        quint64 tx = 0, rx = 0, broadcasts = 0, exceptions = 0, timeouts = 0;
        quint64 txBytes = 0, rxBytes = 0;
        double totalResponseMs = 0, maxResponseMs = 0;
        quint64 completed() const { return rx + timeouts; }
        double successPercent() const { return completed() ? 100.0 * (rx - exceptions) / completed() : 0.0; }
        double averageResponseMs() const { return rx ? totalResponseMs / rx : 0.0; }
    };
    const Statistics &statistics() const { return m_statistics; }
    void resetStatistics();

    enum class DeviceState { Disconnected, Waiting, Online, Unresponsive };
    Q_ENUM(DeviceState)
    DeviceState deviceState() const { return m_deviceState; }
    int failedPoints() const { return m_failedPoints; }
    int pointCount() const { return int(m_config.points.size()); }
    int checkedPoints() const { return m_checkedPoints; }
    const QStringList &pointErrors() const { return m_pointErrors; }
    const QString &commandError() const { return m_commandError; }
    QString diagnosticDetails() const;
    const ModbusConfig &config() const { return m_config; }
    int station() const { return m_config.slave; }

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
    void deviceStateChanged();
    void diagnosticsChanged();
    // 命令的结果，固定格式的一行，交给自动化(跟设备发来的文字行一样，流程「等待」、规则都能用)：
    //   MODBUS OK 40101 5            写成了(目标是命令里写的名字或地址，后面是值)
    //   MODBUS READ 30001 12.5 13    读到了(读几个就几个值)
    //   MODBUS RAW 03 04 00 01 00 02 原始帧的应答 PDU
    //   MODBUS FAIL 40101 5 原因     没做成：超时、异常码、只读、看不懂的命令……
    void writeResult(const QString &line);

private:
    struct Request
    {
        QByteArray pdu;
        quint8 function = 0;
        quint8 slave = 1;
        int block = -1;  // 轮询：第几段；命令：-1
        Modbus::CommandRequest command;  // 命令(写、单次读、原始帧)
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

    void setDeviceState(DeviceState state);
    DeviceState m_deviceState = DeviceState::Disconnected;
    int m_timeouts = 0;
    int m_checkedPoints = 0;
    int m_failedPoints = 0;
    QStringList m_pointErrors;
    QString m_commandError;  // 本站最近一次单独读写的错误，轮询成功不能掩盖写失败
    QString blockRange(int block) const;

    ModbusConfig m_config;
    QList<Modbus::Block> m_blocks;
    QList<double> m_values;
    bool m_hasSample = false;  // 本次连接至少有一个轮询测点读到有效值
    DataSource *m_transport = nullptr;
    QTimer *m_timeout;
    QTimer *m_pollTimer;
    QElapsedTimer m_cycleTime;
    Statistics m_statistics;
    QElapsedTimer m_responseClock;  // 只为已完整提交、需要应答且未清零的请求计时
    int m_nextBlock = 0;
    bool m_hasPending = false;
    Request m_pending;
    QList<Request> m_writes;
    QByteArray m_buffer;
    quint16 m_transaction = 0;
    QHash<int, QString> m_blockErrors;  // 哪几段正在出错(只在变化时提示)
    bool m_open = false;
};
