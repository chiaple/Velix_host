#pragma once

#include <QMutex>
#include <QPointer>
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
    bool isConnecting() const override { return m_connecting; }  // SSH 线程在连接、登录，还没开出 shell
    qint64 write(const QByteArray &data) override;
    QString description() const override;
    void setTerminal(bool enabled, int rows, int cols) override;
    bool terminalFixedAtConnect() const override { return true; }

private:
    void stopThread();

    QThread *m_thread = nullptr;
    // QPointer：会话结束后 SSH 线程把 worker 删掉，指针自动变空，不会用到已经删掉的对象
    QPointer<SshWorker> m_worker;
    Options m_options;
    bool m_open = false;
    bool m_connecting = false;
    // 终端：连接时决定向服务器要哪种终端(终端类型开 shell 时就定了，中途改不了)
    bool m_terminal = false;
    bool m_sessionTerminal = false;  // 这次连接实际用的是不是终端类型
    int m_rows = 24;
    int m_cols = 80;
};

// 在 SSH 线程里跑的那一半。只在 sshsource.cpp 里用，放在头文件是因为 Qt 的信号要 moc 处理
class SshWorker : public QObject
{
    Q_OBJECT

public:
    // terminal：开 shell 时要 xterm-256color(能清屏、有颜色、光标控制，给终端模式用)，
    // 否则要 dumb(服务器尽量只发干净的文字，给普通命令行用)
    SshWorker(const SshSource::Options &options, bool terminal, int rows, int cols)
        : m_options(options)
        , m_terminal(terminal)
        , m_rows(rows)
        , m_cols(cols)
    {
    }

    void run();                              // 连接、登录、开 shell，然后一直收发，直到 stop
    void stop() { m_stopping.storeRelaxed(1); }
    void enqueue(const QByteArray &data);    // 界面线程调：要发的数据放进缓冲区
    void resizeTerminal(int rows, int cols); // 界面线程调：终端窗口改了大小，SSH 线程下一轮告诉服务器

signals:
    void connected();
    void received(const QByteArray &data);
    void failed(const QString &message);
    void notice(const QString &message);
    void finished();

private:
    SshSource::Options m_options;
    bool m_terminal;
    int m_rows;
    int m_cols;
    bool m_resized = false;  // 有新的窗口大小要告诉服务器(m_mutex 保护)
    QAtomicInt m_stopping;  // 原子变量：两个线程同时读写也不会出错，像单片机里关中断访问的标志位
    QMutex m_mutex;         // 保护 m_outgoing 和窗口大小：两个线程都会碰它
    QByteArray m_outgoing;
};
