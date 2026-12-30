#include "comm/serialsource.h"

#include "comm/pacedstream.h"
#include <QTimer>
#include <QElapsedTimer>
#include <QMutex>
#include <QMutexLocker>
#include <QSerialPort>
#include <QThread>

#include <memory>

namespace {

// 读串口线程与主线程之间的合并队列：高波特率下 readyRead 可能每毫秒触发多次小分片，
// 先在队列里拼成一批，主线程一次取走，避免事件队列积压大量碎片字节块
struct PendingQueue
{
    QMutex mutex;
    QByteArray bytes;
    quint64 session = 0;
    bool scheduled = false;
};

// 住在读串口的线程里：串口对象只在这个线程里建、读、写、关。
// QSerialPort 收到数据时发 readyRead(相当于固件里的串口接收中断回调)，在这个线程里马上读走，
// 再合并排队交给界面线程。界面卡住时数据在内存缓冲里攒着，不会憋在系统的串口缓冲里溢出丢掉
struct SerialWorker : QObject
{
    QSerialPort *port = nullptr;
    quint64 session = 0;  // 这次打开是第几次(跟 SerialSource::m_session 对)
    std::shared_ptr<PendingQueue> pending = std::make_shared<PendingQueue>();
};

} // namespace

SerialSource::SerialSource(QObject *parent)
    : DataSource(parent)
    , m_thread(new QThread(this))
{
    m_thread->setObjectName(QStringLiteral("serialReader"));
    auto *worker = new SerialWorker;
    m_worker = worker;
    worker->moveToThread(m_thread);
    connect(m_thread, &QThread::finished, worker, &QObject::deleteLater);
    m_thread->start();

    // 串口对象在读串口的线程里建，它的信号也在那个线程里处理
    QMetaObject::invokeMethod(worker, [this, worker] {
        worker->port = new QSerialPort(worker);
        connect(worker->port, &QSerialPort::readyRead, worker, [this, worker] {
            const QByteArray data = worker->port->readAll();
            if (data.isEmpty())
                return;
            const auto queue = worker->pending;
            bool needSchedule = false;
            {
                QMutexLocker lock(&queue->mutex);
                if (queue->session != worker->session) {
                    queue->bytes.clear();
                    queue->session = worker->session;
                }
                queue->bytes.append(data);
                if (!queue->scheduled) {
                    queue->scheduled = true;
                    needSchedule = true;
                }
            }
            if (!needSchedule)
                return;
            QMetaObject::invokeMethod(this, [this, queue] {
                QByteArray batch;
                quint64 session = 0;
                {
                    QMutexLocker lock(&queue->mutex);
                    batch.swap(queue->bytes);
                    session = queue->session;
                    queue->scheduled = false;
                }
                if (m_open && session == m_session && !batch.isEmpty())
                    emit bytesReceived(batch);
            }, Qt::QueuedConnection);
        });
        connect(worker->port, &QSerialPort::errorOccurred, worker, [this, worker](QSerialPort::SerialPortError error) {
            // 打开失败已经在 open() 里报过了，这里只管已经打开之后出的错
            if (error == QSerialPort::NoError || !worker->port->isOpen())
                return;
            const QString message = worker->port->errorString();
            // ResourceError 一般是 USB 线被拔了，端口已经不存在，只能关掉
            const bool lost = error == QSerialPort::ResourceError;
            if (lost)
                worker->port->close();
            const quint64 session = worker->session;
            QMetaObject::invokeMethod(this, [this, message, lost, session] {
                if (!m_open || session != m_session)
                    return;
                emit errorOccurred(tr("串口错误：%1").arg(message));
                if (lost) {
                    m_open = false;
                    ++m_session;
                    emit closed();
                }
            }, Qt::QueuedConnection);
        });
    }, Qt::BlockingQueuedConnection);
}

SerialSource::~SerialSource()
{
    if (!m_thread->isRunning())
        return;
    auto *worker = static_cast<SerialWorker *>(m_worker);
    QMetaObject::invokeMethod(worker, [worker] {
        if (worker->port->isOpen())
            worker->port->close();
    }, Qt::BlockingQueuedConnection);
    m_thread->quit();
    m_thread->wait();  // 线程结束时把 worker(连同串口对象)在它自己的线程里删掉
}

bool SerialSource::open(const QString &portName, qint32 baudRate, const SerialOptions &options)
{
    close();

    // 默认 8N1、无流控，绝大多数单片机串口都是这样；要别的在「串口设置」里改
    m_options = options;
    m_portName = portName;
    m_baudRate = baudRate;
    const quint64 session = ++m_session;
    auto *worker = static_cast<SerialWorker *>(m_worker);
    QString error;
    bool ok = false;
    QMetaObject::invokeMethod(worker, [worker, portName, baudRate, options, session, &error] {
        QSerialPort *port = worker->port;
        worker->session = session;
        {
            QMutexLocker lock(&worker->pending->mutex);
            worker->pending->bytes.clear();
            worker->pending->session = session;
        }
        port->setPortName(portName);
        port->setBaudRate(baudRate);
        port->setDataBits(options.dataBits);
        port->setParity(options.parity);
        port->setStopBits(options.stopBits);
        port->setFlowControl(options.flowControl);
        port->setReadBufferSize(0);  // 读缓冲不设上限：收到多少攒多少，不丢
        if (!port->open(QIODevice::ReadWrite)) {
            error = port->errorString();
            return false;
        }
        return true;
    }, Qt::BlockingQueuedConnection, &ok);

    if (!ok) {
        emit errorOccurred(tr("打开 %1 失败：%2").arg(portName, error));
        return false;
    }
    m_open = true;
    emit opened();
    return true;
}

bool SerialSource::setOptions(const SerialOptions &options)
{
    m_options = options;
    if (!m_open)
        return true;
    auto *worker = static_cast<SerialWorker *>(m_worker);
    bool ok = false;
    // QSerialPort 打开着也能改，当场生效
    QMetaObject::invokeMethod(worker, [worker, options] {
        QSerialPort *port = worker->port;
        return port->setDataBits(options.dataBits) && port->setParity(options.parity)
               && port->setStopBits(options.stopBits) && port->setFlowControl(options.flowControl);
    }, Qt::BlockingQueuedConnection, &ok);
    return ok;
}

bool SerialSource::setDtr(bool on)
{
    if (!m_open)
        return false;
    auto *worker = static_cast<SerialWorker *>(m_worker);
    bool ok = false;
    QMetaObject::invokeMethod(worker, [worker, on] {
        return worker->port->isOpen() && worker->port->setDataTerminalReady(on);
    }, Qt::BlockingQueuedConnection, &ok);
    return ok;
}

bool SerialSource::setRts(bool on)
{
    if (!m_open)
        return false;
    auto *worker = static_cast<SerialWorker *>(m_worker);
    bool ok = false;
    QMetaObject::invokeMethod(worker, [worker, on] {
        QSerialPort *port = worker->port;
        if (!port->isOpen() || port->flowControl() == QSerialPort::HardwareControl)
            return false;
        return port->setRequestToSend(on);
    }, Qt::BlockingQueuedConnection, &ok);
    return ok;
}

bool SerialSource::dtr() const
{
    if (!m_open)
        return false;
    auto *worker = static_cast<SerialWorker *>(m_worker);
    bool on = false;
    QMetaObject::invokeMethod(worker, [worker] { return worker->port->isOpen() && worker->port->isDataTerminalReady(); },
                              Qt::BlockingQueuedConnection, &on);
    return on;
}

bool SerialSource::rts() const
{
    if (!m_open)
        return false;
    auto *worker = static_cast<SerialWorker *>(m_worker);
    bool on = false;
    QMetaObject::invokeMethod(worker, [worker] { return worker->port->isOpen() && worker->port->isRequestToSend(); },
                              Qt::BlockingQueuedConnection, &on);
    return on;
}

void SerialSource::close()
{
    if (!m_open)
        return;
    m_open = false;
    ++m_session;  // 还在路上的字节不要了
    auto *worker = static_cast<SerialWorker *>(m_worker);
    QMetaObject::invokeMethod(worker, [worker] {
        QSerialPort *port = worker->port;
        if (!port->isOpen())
            return;
        // 前面排队的写(比如关通道前发的 "C\r")先发完再关
        if (port->bytesToWrite() > 0)
            port->waitForBytesWritten(200);
        port->close();
        {
            QMutexLocker lock(&worker->pending->mutex);
            worker->pending->bytes.clear();
        }
    }, Qt::BlockingQueuedConnection);
    emit closed();
}

bool SerialSource::isOpen() const
{
    return m_open;
}

void SerialSource::startPaced(std::shared_ptr<PacedStream> stream)
{
    auto *worker=static_cast<SerialWorker *>(m_worker);
    QMetaObject::invokeMethod(worker,[worker,session=m_session,stream] {
        auto *timer=new QTimer(worker);
        timer->setTimerType(Qt::PreciseTimer);
        QElapsedTimer clock;
        clock.start();
        QObject::connect(timer,&QTimer::timeout,timer,[worker,session,stream,clock,timer] {
            auto *port=worker->port;
            if (worker->session!=session || !port->isOpen() ||
                !stream->pump(clock.elapsed(),[port](const QByteArray &frame) {
                    if (port->bytesToWrite()>4*frame.size() || port->write(frame)!=frame.size())
                        return false;
                    port->flush();
                    return true;
                })) {
                timer->stop();
                timer->deleteLater();
            }
        });
        timer->start(1);
    },Qt::QueuedConnection);
}

qint64 SerialSource::write(const QByteArray &data)
{
    if (!m_open)
        return -1;
    // 排队到读串口的线程里写(写不会卡住界面)。按顺序写，跟以前一样
    auto *worker = static_cast<SerialWorker *>(m_worker);
    QMetaObject::invokeMethod(worker, [worker, data] {
        if (worker->port->isOpen())
            worker->port->write(data);
    }, Qt::QueuedConnection);
    return data.size();
}

QString SerialSource::description() const
{
    return QStringLiteral("%1 @ %2 %3").arg(m_portName).arg(m_baudRate).arg(m_options.summary());
}
