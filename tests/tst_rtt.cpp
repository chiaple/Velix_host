// J-Link RTT 数据源：用假的调试器测连接、找控制块、读写、出错。真的 J-Link 库只测「找不到 / 加载不了」
#include <QMutex>
#include <QSignalSpy>
#include <QTest>

#include "comm/rttsource.h"

namespace {

// 假调试器：控制块第 N 次问才找到；芯片发的字节放在 toHost；写进来的放在 fromHost
struct FakeState
{
    QMutex mutex;
    QByteArray toHost;
    QByteArray fromHost;
    int findAfter = 3;
    int upBuffers = 2;
    bool startFails = false;
    bool readFails = false;
    int writeLimit = 1 << 20;  // 一次最多收几个字节(模拟芯片缓冲区满)
    bool stopped = false;
};

class FakeBackend : public RttBackend
{
public:
    explicit FakeBackend(FakeState *state) : m_state(state) {}
    bool start(const RttConfig &, QString *error) override
    {
        if (m_state->startFails) {
            *error = QStringLiteral("连不上");
            return false;
        }
        return true;
    }
    int upBufferCount() override
    {
        QMutexLocker lock(&m_state->mutex);
        return --m_state->findAfter > 0 ? -2 : m_state->upBuffers;
    }
    int read(int index, char *buffer, int size) override
    {
        QMutexLocker lock(&m_state->mutex);
        if (m_state->readFails)
            return -1;
        if (index != 0)
            return 0;
        const int n = int(qMin<qsizetype>(size, m_state->toHost.size()));
        memcpy(buffer, m_state->toHost.constData(), n);
        m_state->toHost.remove(0, n);
        return n;
    }
    int write(int, const char *data, int size) override
    {
        QMutexLocker lock(&m_state->mutex);
        const int n = qMin(size, m_state->writeLimit);
        m_state->fromHost.append(data, n);
        return n;
    }
    void stop() override { m_state->stopped = true; }

private:
    FakeState *m_state;
};

}  // namespace

class TestRtt : public QObject
{
    Q_OBJECT

private slots:
    void connectsReadsAndWrites();
    void reportsFailures();
    void missingControlBlock();
    void configRoundTrip();
    void realLibraryMissing();
};

void TestRtt::connectsReadsAndWrites()
{
    FakeState state;
    state.writeLimit = 3;  // 每次只收 3 字节：剩下的要接着写
    RttSource source;
    source.setBackendFactory([&state] { return std::make_unique<FakeBackend>(&state); });
    QSignalSpy opened(&source, &DataSource::opened);
    QSignalSpy bytes(&source, &DataSource::bytesReceived);
    RttConfig config;
    config.device = QStringLiteral("STM32F407VG");
    source.open(config);
    QVERIFY(source.isConnecting());
    QVERIFY(opened.wait(3000));
    QVERIFY(source.isOpen());
    QVERIFY(!source.isConnecting());

    {
        QMutexLocker lock(&state.mutex);
        state.toHost = "hello\r\n";
    }
    QTRY_VERIFY_WITH_TIMEOUT(!bytes.isEmpty(), 2000);
    QByteArray received;
    for (const QList<QVariant> &args : std::as_const(bytes))
        received += args.at(0).toByteArray();
    QCOMPARE(received, QByteArray("hello\r\n"));

    QCOMPARE(source.write("SPEED 100\n"), qint64(10));
    QTRY_COMPARE_WITH_TIMEOUT([&state] { QMutexLocker lock(&state.mutex); return state.fromHost; }(),
                              QByteArray("SPEED 100\n"), 2000);

    QSignalSpy closed(&source, &DataSource::closed);
    source.close();
    QCOMPARE(closed.size(), 1);
    QVERIFY(!source.isOpen());
    QVERIFY(state.stopped);
}

void TestRtt::reportsFailures()
{
    FakeState state;
    state.startFails = true;
    RttSource source;
    source.setBackendFactory([&state] { return std::make_unique<FakeBackend>(&state); });
    QSignalSpy errors(&source, &DataSource::errorOccurred);
    source.open({});
    QVERIFY(errors.wait(3000));
    QCOMPARE(errors.first().at(0).toString(), QStringLiteral("连不上"));
    QVERIFY(!source.isConnecting());

    // 连上以后读失败(J-Link 拔了)：报错并断开
    FakeState second;
    second.findAfter = 1;
    RttSource other;
    other.setBackendFactory([&second] { return std::make_unique<FakeBackend>(&second); });
    QSignalSpy opened(&other, &DataSource::opened);
    QSignalSpy closed(&other, &DataSource::closed);
    QSignalSpy otherErrors(&other, &DataSource::errorOccurred);
    other.open({});
    QVERIFY(opened.wait(3000));
    {
        QMutexLocker lock(&second.mutex);
        second.readFails = true;
    }
    QVERIFY(closed.wait(3000));
    QVERIFY(otherErrors.first().at(0).toString().contains(QStringLiteral("读 RTT 失败")));
    QVERIFY(!other.isOpen());
}

void TestRtt::missingControlBlock()
{
    FakeState state;
    state.findAfter = 1000000;
    RttSource source;
    source.setBackendFactory([&state] { return std::make_unique<FakeBackend>(&state); });
    QSignalSpy errors(&source, &DataSource::errorOccurred);
    RttConfig config;
    config.searchTimeoutMs = 200;
    source.open(config);
    QVERIFY(errors.wait(3000));
    QVERIFY(errors.first().at(0).toString().contains(QStringLiteral("控制块")));

    // 要读的缓冲区编号超了
    FakeState few;
    few.findAfter = 1;
    few.upBuffers = 1;
    RttSource other;
    other.setBackendFactory([&few] { return std::make_unique<FakeBackend>(&few); });
    QSignalSpy otherErrors(&other, &DataSource::errorOccurred);
    RttConfig second;
    second.upBuffer = 2;
    other.open(second);
    QVERIFY(otherErrors.wait(3000));
    QVERIFY(otherErrors.first().at(0).toString().contains(QStringLiteral("只有 1 个")));
}

void TestRtt::configRoundTrip()
{
    RttConfig config;
    config.device = QStringLiteral("GD32F303CC");
    config.swd = false;
    config.speedKHz = 12000;
    config.serialNumber = QStringLiteral("123456");
    config.controlBlock = QStringLiteral("0x20000400");
    config.upBuffer = 1;
    const RttConfig loaded = RttConfig::fromJson(config.toJson());
    QCOMPARE(loaded.device, config.device);
    QVERIFY(!loaded.swd);
    QCOMPARE(loaded.speedKHz, 12000);
    QCOMPARE(loaded.serialNumber, config.serialNumber);
    QCOMPARE(loaded.controlBlock, config.controlBlock);
    QCOMPARE(loaded.upBuffer, 1);
}

void TestRtt::realLibraryMissing()
{
    // 指定一个不存在的库：说清楚加载失败，不崩
    JLinkRttBackend backend;
    RttConfig config;
    config.libraryPath = QStringLiteral("/no/such/libjlinkarm.so");
    QString error;
    QVERIFY(!backend.start(config, &error));
    QVERIFY(error.contains(QStringLiteral("加载 J-Link 库失败")));
    // 不是 J-Link 库的动态库
    config.libraryPath = QStringLiteral("libz.so.1");
    JLinkRttBackend other;
    error.clear();
    QVERIFY(!other.start(config, &error));
    QVERIFY(!error.isEmpty());
}

QTEST_GUILESS_MAIN(TestRtt)
#include "tst_rtt.moc"
