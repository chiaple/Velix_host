#include <QSignalSpy>
#include <QTest>

#include "comm/datasource.h"
#include "data/channelsender.h"
#include "data/channelstore.h"

class TestSource : public DataSource
{
    Q_OBJECT
public:
    using DataSource::DataSource;
    void close() override { m_open = false; emit closed(); }
    bool isOpen() const override { return m_open; }
    qint64 write(const QByteArray &bytes) override { writes.append(bytes); return bytes.size(); }
    QString description() const override { return QStringLiteral("测试"); }
    QList<QByteArray> writes;
    bool m_open = true;
};

class TestChannelSender : public QObject
{
    Q_OBJECT
private slots:
    void sendsActualAndFunctionOutputs();
    void stopsOnFailedWrite();
};

void TestChannelSender::sendsActualAndFunctionOutputs()
{
    ChannelStore store;
    store.applyMeta({{"电压", "V"}});
    const int virtualIndex = store.addVirtualChannel("功率", "W", Qt::red);
    TestSource source;
    ChannelSender sender(&store);
    QString error;
    sender.setConfig({"电压", "V={value}\\n", 10});
    QVERIFY(sender.start(&source, &error));
    QTest::qWait(25);
    QVERIFY(source.writes.isEmpty());
    store.appendFrames({{12.5f}});
    store.setSampleAtFrame(virtualIndex, 0, 25.0f);
    QTRY_COMPARE(source.writes.size(), 1);
    QCOMPARE(source.writes.first(), QByteArray("V=12.5\n"));
    store.appendVirtualFrame({{virtualIndex, 26.0f}});
    QTest::qWait(25);
    QCOMPARE(source.writes.size(), 1); // 虚拟帧的实际通道为空，不能重发旧值
    store.appendFrames({{13.0f}});
    store.appendVirtualFrame({{virtualIndex, 27.0f}});
    QTRY_COMPARE(source.writes.size(), 2);
    QCOMPARE(source.writes.last(), QByteArray("V=13\n"));
    QTest::qWait(30);
    QCOMPARE(source.writes.size(), 2); // 不能重发旧样本
    sender.stop();
    sender.setConfig({"功率", "P={value}\\n", 10});
    QVERIFY(sender.sendOnce(&source, &error));
    QCOMPARE(source.writes.last(), QByteArray("P=27\n"));
    source.close();
    QVERIFY(!sender.start(&source, &error));
}

void TestChannelSender::stopsOnFailedWrite()
{
    ChannelStore store;
    store.applyMeta({{"A", ""}});
    store.appendFrames({{1}});
    TestSource source;
    ChannelSender sender(&store);
    sender.setConfig({"A", "{value}", 10});
    QSignalSpy failed(&sender, &ChannelSender::failed);
    QVERIFY(sender.start(&source));
    source.m_open = false;
    QTRY_COMPARE(failed.size(), 1);
    QVERIFY(!sender.isRunning());
}

QTEST_GUILESS_MAIN(TestChannelSender)
#include "tst_channelsender.moc"
