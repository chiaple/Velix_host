#pragma once

#include <QAtomicInteger>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QThread>

#include <functional>
#include <memory>

#include "comm/datasource.h"
#include "comm/rttsource.h"

// 调试器变量：J-Link 在芯片跑着的时候按固定间隔读内存里的几个变量，变成通道画波形
// (跟 SEGGER J-Scope、STM32CubeMonitor 一样，芯片里的程序不用改)。
// 变量从 ELF 文件的符号表里选(ElfSymbols)，也可以手填地址。
// 读到的值打包成 JustFloat 交给解码器，开头发 #CH(变量名、单位)和 #DT(采样间隔)，后面的波形、通道列表不用改；
// 最后多一路「采样时间」(ms，从连接开始算，按实际读到的时刻)，读得慢、间隔不匀时选它当时间戳通道
struct MemoryVariable
{
    enum class Type { U8, I8, U16, I16, U32, I32, F32, F64 };
    QString name;
    quint32 address = 0;
    Type type = Type::F32;
    double scale = 1.0;
    QString unit;

    int size() const;
    // 从 bytes(小端，就是芯片内存里的样子)里取出值，乘以 scale
    double decode(const char *bytes) const;
    static QString typeKey(Type type);  // "u8" / "i16" / "f32" ……
    static Type typeFromKey(const QString &key, Type fallback = Type::F32);
    static Type typeForSize(quint64 bytes);  // 从 ELF 选变量时按大小猜一个(4 字节猜 float)
};

struct MemoryConfig
{
    RttConfig link;  // 用 J-Link 连接的那几项(芯片、接口、速度、序列号、J-Link 库)
    QString elfPath;
    QList<MemoryVariable> variables;
    int intervalMs = 10;

    QJsonObject toJson() const;
    static MemoryConfig fromJson(const QJsonObject &json);

    // 地址挨得近的变量合成一次读(间隔不超过 maxGap 字节、一次不超过 maxSpan 字节)，读的次数少、快很多
    struct Block
    {
        quint32 address = 0;
        int size = 0;
        QList<int> variables;  // variables 里的下标
    };
    QList<Block> blocks(int maxGap = 64, int maxSpan = 1024) const;
};

class MemoryWorker : public QThread
{
    Q_OBJECT

public:
    MemoryWorker(const MemoryConfig &config, std::unique_ptr<RttBackend> backend, QObject *parent = nullptr);
    void requestStop() { m_stop.storeRelaxed(1); }

signals:
    void ready();
    void dataRead(const QByteArray &data);
    void failed(const QString &message);

protected:
    void run() override;

private:
    MemoryConfig m_config;
    std::unique_ptr<RttBackend> m_backend;
    QAtomicInteger<int> m_stop = 0;
};

class MemorySource : public DataSource
{
    Q_OBJECT

public:
    using BackendFactory = std::function<std::unique_ptr<RttBackend>()>;
    explicit MemorySource(QObject *parent = nullptr);
    ~MemorySource() override;

    void setBackendFactory(BackendFactory factory) { m_factory = std::move(factory); }  // 测试用
    void open(const MemoryConfig &config);

    void close() override;
    bool isOpen() const override { return m_open; }
    bool isConnecting() const override { return m_worker && !m_open; }
    qint64 write(const QByteArray &data) override;
    QString description() const override;

private:
    void finishWorker();

    BackendFactory m_factory;
    MemoryConfig m_config;
    MemoryWorker *m_worker = nullptr;
    bool m_open = false;
};
