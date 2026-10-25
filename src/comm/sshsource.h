#pragma once

#include <QMutex>
#include <QThread>

#include "comm/datasource.h"

class SshWorker;

// SSH：登录到 Linux 板子、树莓派、服务器，开一个 shell，像在终端里一样收发文字。
// 用 libssh 库(可选：CMake 找到 libssh 才编进来，定义 VELIX_HAS_LIBSSH)。
//
// libssh 的函数是"阻塞"的：连接、登录要等对方回应，可能好几秒。放在界面线程里调，窗口会卡住，
// 所以单开一个线程(QThread)专门跑 SSH，像 RTOS 里单开一个任务：收到的数据通过信号送回界面线程，
// 要发的数据放进一个加了锁的缓冲区，由 SSH 线程取走发出去
class SshSource : public DataSource
{
    Q_OBJECT

public:
    struct Options
    {
        QString host;
        quint16 port = 22;
        QString user;
        QString password;        // 空：不用密码登录
        QString keyFile;         // 私钥文件(比如 ~/.ssh/id_ed25519)，空：试 ssh-agent 和默认的几个私钥
        QString keyPassphrase;   // 私钥的口令，没有就空
    };

    explicit SshSource(QObject *parent = nullptr);
    ~SshSource() override;

    void open(const Options &options);

    void close() override;
    bool isOpen() const override { return m_open; }
    qint64 write(const QByteArray &data) override;
    QString description() const override;

private:
    void stopThread();

    QThread *m_thread = nullptr;
    SshWorker *m_worker = nullptr;
    Options m_options;
    bool m_open = false;
};

// 在 SSH 线程里跑的那一半。只在 sshsource.cpp 里用，放在头文件是因为 Qt 的信号要 moc 处理
class SshWorker : public QObject
{
    Q_OBJECT

public:
    explicit SshWorker(const SshSource::Options &options)
        : m_options(options)
    {
    }

    void run();                              // 连接、登录、开 shell，然后一直收发，直到 stop
    void stop() { m_stopping.storeRelaxed(1); }
    void enqueue(const QByteArray &data);    // 界面线程调：要发的数据放进缓冲区

signals:
    void connected();
    void received(const QByteArray &data);
    void failed(const QString &message);
    void notice(const QString &message);
    void finished();

private:
    SshSource::Options m_options;
    QAtomicInt m_stopping;  // 原子变量：两个线程同时读写也不会出错，像单片机里关中断访问的标志位
    QMutex m_mutex;         // 保护 m_outgoing：两个线程都会碰它
    QByteArray m_outgoing;
};
