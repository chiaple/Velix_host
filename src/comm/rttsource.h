#pragma once

#include <QAtomicInteger>
#include <QByteArray>
#include <QJsonObject>
#include <QMutex>
#include <QString>
#include <QThread>

#include <functional>
#include <memory>

#include "comm/datasource.h"

// J-Link RTT 连接的参数
struct RttConfig
{
    QString libraryPath;            // J-Link 库(JLink_x64.dll / libjlinkarm.dylib / .so)，空 = 自动找
    QString device;                 // 芯片型号，比如 STM32F407VG(不知道可以填 Cortex-M4)
    bool swd = true;                // SWD；false = JTAG
    int speedKHz = 4000;
    QString serialNumber;           // 插了好几个 J-Link 时选哪个，空 = 默认那个
    QString controlBlock;           // RTT 控制块地址(map 文件里 _SEGGER_RTT 的地址)，空 = 自动搜索
    int upBuffer = 0;               // 读第几个上行缓冲区(芯片 -> 电脑)，一般是 0
    int downBuffer = 0;             // 写第几个下行缓冲区(电脑 -> 芯片)
    int searchTimeoutMs = 5000;     // 自动搜索控制块最多等多久
    bool startRtt = true;           // false = 只连上芯片不开 RTT(读内存画变量用，见 MemorySource)；不存

    QJsonObject toJson() const;
    static RttConfig fromJson(const QJsonObject &json);
};

// 真正跟调试器打交道的那一层。J-Link 用 JLinkRttBackend(运行时加载 SEGGER 的库)；
// 测试用假的。所有调用都在 RttSource 的后台线程里
class RttBackend
{
public:
    virtual ~RttBackend() = default;
    // 打开调试器、连上芯片、开始 RTT(找控制块)。失败把原因写进 error
    virtual bool start(const RttConfig &config, QString *error) = 0;
    virtual int upBufferCount() = 0;  // 找到控制块以前返回负数
    virtual int read(int index, char *buffer, int size) = 0;         // 返回读到几个字节，出错负数
    virtual int write(int index, const char *data, int size) = 0;    // 返回写进去几个字节(缓冲区满了会少)，出错负数
    virtual void stop() = 0;
    // 芯片在跑的时候后台读一段内存(Cortex-M 经 AHB-AP，不停 CPU)。返回读到几个字节，出错负数
    virtual int readMemory(quint32 address, char *buffer, int size)
    {
        Q_UNUSED(address) Q_UNUSED(buffer) Q_UNUSED(size)
        return -1;
    }
};

// SEGGER J-Link 库：运行时加载，用户装了 J-Link 软件就有，不用随程序带
class JLinkRttBackend : public RttBackend
{
public:
    JLinkRttBackend();
    ~JLinkRttBackend() override;
    bool start(const RttConfig &config, QString *error) override;
    int upBufferCount() override;
    int read(int index, char *buffer, int size) override;
    int write(int index, const char *data, int size) override;
    void stop() override;
    int readMemory(quint32 address, char *buffer, int size) override;

    // 常见的安装位置里找 J-Link 库，找到的按版本从新到旧排；没找到返回空
    static QStringList candidateLibraries();
    static QString findLibrary();

private:
    struct Api;
    std::unique_ptr<Api> m_api;
    bool m_rttStarted = false;
    bool m_opened = false;
};

// 后台线程：连接、找控制块、一直读，写的数据排队发。DLL 的调用会阻塞几毫秒，不放主线程
class RttWorker : public QThread
{
    Q_OBJECT

public:
    RttWorker(const RttConfig &config, std::unique_ptr<RttBackend> backend, QObject *parent = nullptr);
    void requestStop() { m_stop.storeRelaxed(1); }
    void enqueue(const QByteArray &data);

signals:
    void ready(int upBuffers, int downBuffers);
    void dataRead(const QByteArray &data);
    void failed(const QString &message);

protected:
    void run() override;

private:
    RttConfig m_config;
    std::unique_ptr<RttBackend> m_backend;
    QAtomicInteger<int> m_stop = 0;
    QMutex m_mutex;
    QByteArray m_pending;
};

// J-Link RTT 数据源：芯片里的程序用 SEGGER_RTT_Write / printf 写的字节，跟串口收到的一样交给后面解析
// (文字、JustFloat、FireWater 都行)；命令行发的字节写进下行缓冲区(芯片里用 SEGGER_RTT_Read 读)
class RttSource : public DataSource
{
    Q_OBJECT

public:
    using BackendFactory = std::function<std::unique_ptr<RttBackend>()>;
    explicit RttSource(QObject *parent = nullptr);
    ~RttSource() override;

    void setBackendFactory(BackendFactory factory) { m_factory = std::move(factory); }  // 测试用
    void open(const RttConfig &config);

    void close() override;
    bool isOpen() const override { return m_open; }
    bool isConnecting() const override { return m_worker && !m_open; }
    qint64 write(const QByteArray &data) override;
    QString description() const override;

private:
    void finishWorker();

    BackendFactory m_factory;
    RttConfig m_config;
    RttWorker *m_worker = nullptr;
    bool m_open = false;
};
