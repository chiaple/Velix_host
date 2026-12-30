// 串口参数(数据位、校验、停止位、流控)的说明文字和存取；串口在单独线程里读，界面卡住也不丢字节
#include <QSignalSpy>
#include <QTest>
#include <QThread>

#include <atomic>
#include <thread>

#ifdef Q_OS_LINUX
#include <fcntl.h>
#include <pty.h>
#include <termios.h>
#include <unistd.h>
#endif

#include "comm/serialoptions.h"
#include "comm/serialsource.h"
#include "comm/pacedstream.h"
#ifdef Q_OS_MACOS
#include <util.h>
#include <fcntl.h>
#include <unistd.h>
#endif

class TestSerialOptions : public QObject
{
    Q_OBJECT

private slots:
    void pacedWrite();
    void summary();
    void saveAndLoad();
    void unknownValuesUseDefaults();
    void readsWhileMainThreadBusy();
};

void TestSerialOptions::summary()
{
    SerialOptions options;
    QCOMPARE(options.summary(), QString("8N1"));  // 默认

    options.dataBits = QSerialPort::Data7;
    options.parity = QSerialPort::EvenParity;
    options.stopBits = QSerialPort::TwoStop;
    options.flowControl = QSerialPort::HardwareControl;
    QCOMPARE(options.summary(), QString("7E2 · RTS/CTS"));

    options.parity = QSerialPort::OddParity;
    options.stopBits = QSerialPort::OneAndHalfStop;
    options.flowControl = QSerialPort::SoftwareControl;
    QCOMPARE(options.summary(), QString("7O1.5 · XON/XOFF"));
}

void TestSerialOptions::saveAndLoad()
{
    SerialOptions options;
    options.dataBits = QSerialPort::Data7;
    options.parity = QSerialPort::MarkParity;
    options.stopBits = QSerialPort::OneAndHalfStop;
    options.flowControl = QSerialPort::SoftwareControl;
    QVERIFY(SerialOptions::fromJson(options.toJson()) == options);

    QVERIFY(SerialOptions::fromJson(SerialOptions().toJson()) == SerialOptions());
}

// 手改坏了、或者以后新版本写的值：认不出来就用默认，不至于打不开串口
void TestSerialOptions::unknownValuesUseDefaults()
{
    const SerialOptions options = SerialOptions::fromJson(
        {{"dataBits", 12}, {"parity", "X"}, {"stopBits", 3}, {"flowControl", "magic"}});
    QVERIFY(options == SerialOptions());
    QVERIFY(SerialOptions::fromJson({}) == SerialOptions());
}

// 界面线程卡住 0.6 秒(画图、拖动)时设备照常在发：串口在自己的线程里读走，一个字节都不丢、顺序不乱。
// 用伪终端(pty)当串口，写的一头不等(非阻塞，写不进就算丢)，跟 USB 虚拟串口缓冲满了丢数据一样。
// 原来在界面线程里读，卡住时缓冲一满后面的就丢了
void TestSerialOptions::readsWhileMainThreadBusy()
{
#ifndef Q_OS_LINUX
    QSKIP("只在 Linux 上用伪终端测");
#else
    int master = -1, slave = -1;
    char name[256] = {};
    QVERIFY(openpty(&master, &slave, name, nullptr, nullptr) == 0);
    termios raw{};
    tcgetattr(slave, &raw);
    cfmakeraw(&raw);
    tcsetattr(slave, TCSANOW, &raw);
    fcntl(master, F_SETFL, fcntl(master, F_GETFL) | O_NONBLOCK);

    SerialSource source;
    QByteArray received;
    int deliveries = 0;
    connect(&source, &DataSource::bytesReceived, &source, [&](const QByteArray &data) {
        received += data;
        ++deliveries;
    });
    QVERIFY(source.open(QString::fromLocal8Bit(name), 2000000));
    ::close(slave);  // QSerialPort 自己又打开了一份

    // 设备那一头：0.4 秒里发 200 KB(每 2 ms 1 KB)，写不进的算丢
    QByteArray sent;
    std::atomic<qint64> dropped{0};
    std::thread writer([&] {
        for (int chunk = 0; chunk < 200; ++chunk) {
            QByteArray bytes(1024, '\0');
            for (int i = 0; i < bytes.size(); ++i)
                bytes[i] = char((chunk * 1024 + i) * 7 % 251);
            qsizetype off = 0;
            while (off < bytes.size()) {
                const ssize_t n = ::write(master, bytes.constData() + off, size_t(bytes.size() - off));
                if (n <= 0) {
                    dropped += bytes.size() - off;  // 缓冲满了：丢
                    break;
                }
                off += n;
            }
            sent += bytes.left(off);
            QThread::msleep(2);
        }
    });
    QThread::msleep(600);  // 界面线程卡住
    writer.join();
    QTRY_COMPARE_WITH_TIMEOUT(received.size(), sent.size(), 5000);
    QCOMPARE(dropped.load(), qint64(0));
    QVERIFY(received == sent);
    // 主线程阻塞期间写进来的 200 个分片应当被合并为少量批次，而不是逐片投递 200 次
    QVERIFY2(deliveries < 20, qPrintable(QStringLiteral("expected coalesced batches, got %1").arg(deliveries)));
    source.close();
    ::close(master);
#endif
}

void TestSerialOptions::pacedWrite()
{
#if defined(Q_OS_MACOS) || defined(Q_OS_LINUX)
    int master,slave;
    char name[256]={};
    QVERIFY(openpty(&master,&slave,name,nullptr,nullptr)==0);
    fcntl(master,F_SETFL,fcntl(master,F_GETFL)|O_NONBLOCK);
    SerialSource source;
    QVERIFY(source.open(QString::fromLocal8Bit(name),115200));
    ::close(slave);
    auto stream=std::make_shared<PacedStream>();
    QByteArray expected;
    for (int i=0;i<24;i++) {
        QByteArray packet(92,char('A'+i));
        QVERIFY(stream->append(packet));
        expected+=packet;
    }
    QByteArray actual;
    std::thread reader([&] {
        char data[4096];
        for (int i=0;i<220 && actual.size()<expected.size();i++) {
            auto n=::read(master,data,sizeof(data));
            if (n>0) actual.append(data,n);
            QThread::msleep(1);
        }
    });
    source.startPaced(stream);
    QThread::msleep(100);
    auto during=stream->stats().first;
    reader.join();
    stream->stop();
    qInfo()<<during<<stream->stats().first<<stream->stats().second<<actual.size();
    QVERIFY(during>=12);
    QCOMPARE(stream->stats().second,0U);
    source.close();
    ::close(master);
    QCOMPARE(actual,expected);
#endif
}

QTEST_GUILESS_MAIN(TestSerialOptions)
#include "tst_serialoptions.moc"
