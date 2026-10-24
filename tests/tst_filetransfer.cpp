// 文件区和文件传输协议的测试。
// 传输协议用一个"假接收方"测：它按 XMODEM / YMODEM 接收方的规矩解析收到的块、回 ACK / NAK，
// 还能故意回错、装死、取消，看发送方处理得对不对。不用接板子
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include "comm/filetransfer.h"
#include "comm/simulatedbootloader.h"
#include "comm/xmodem.h"
#include "data/filestore.h"

namespace {

// 假接收方。transfer 发出的字节交给 onSend，它要回的字节放进 outbox，测试循环里一个个喂回去
struct FakeReceiver
{
    bool ymodem = false;
    bool checksum = false;     // 要累加和校验(开头发 NAK 而不是 'C')
    int nakBlocks = 0;         // 前几次收到数据块时回 NAK
    int ignoreBlocks = 0;      // 前几次收到数据块时不理(让发送方超时重发)
    int cancelAfterBlocks = -1;  // 收到第几块后发 CAN CAN

    QByteArray file;           // 收到的数据(XMODEM 带着末尾的填充)
    QString fileName;
    qint64 fileSize = -1;
    QList<char> headers;       // 每个数据块的开头字节(SOH / STX)，看块大小对不对
    int eots = 0;
    bool finalBlock = false;   // YMODEM 收到了空的结束块
    bool gotCancel = false;
    QByteArrayList outbox;

    void onSend(const QByteArray &data)
    {
        if (data == QByteArray(2, XmodemTransfer::CAN)) {
            gotCancel = true;
            return;
        }
        if (data.size() == 1 && data[0] == XmodemTransfer::EOT) {
            ++eots;
            // YMODEM：第一个 EOT 回 NAK，第二个回 ACK 再发 'C' 要结束块
            if (ymodem && eots == 1)
                outbox.append(QByteArray(1, XmodemTransfer::NAK));
            else
                outbox.append(ymodem ? QByteArray("\x06" "C") : QByteArray(1, XmodemTransfer::ACK));
            return;
        }

        const int size = data[0] == XmodemTransfer::SOH ? 128 : 1024;
        QVERIFY(data.size() == 3 + size + (checksum ? 1 : 2));
        const quint8 number = quint8(data[1]);
        QCOMPARE(quint8(data[2]), quint8(255 - number));
        const QByteArray body = data.mid(3, size);
        if (checksum) {
            quint8 sum = 0;
            for (char c : body)
                sum += quint8(c);
            QCOMPARE(quint8(data.back()), sum);
        } else {
            const quint16 crc = XmodemTransfer::crc16(body);
            QCOMPARE(quint8(data[3 + size]), quint8(crc >> 8));
            QCOMPARE(quint8(data[4 + size]), quint8(crc & 0xFF));
        }

        if (ymodem && number == 0 && fileName.isEmpty() && file.isEmpty()) {  // 文件信息块
            fileName = QString::fromUtf8(body.constData());
            fileSize = body.mid(body.indexOf('\0') + 1).split('\0').first().toLongLong();
            outbox.append(QByteArray("\x06" "C"));
            return;
        }
        if (ymodem && eots > 0) {  // EOT 之后的空块
            finalBlock = body == QByteArray(128, '\0');
            outbox.append(QByteArray(1, XmodemTransfer::ACK));
            return;
        }

        if (ignoreBlocks > 0) {
            --ignoreBlocks;
            return;
        }
        if (nakBlocks > 0) {
            --nakBlocks;
            outbox.append(QByteArray(1, XmodemTransfer::NAK));
            return;
        }
        headers.append(data[0]);
        file.append(body);
        if (cancelAfterBlocks >= 0 && headers.size() >= cancelAfterBlocks) {
            outbox.append(QByteArray(2, XmodemTransfer::CAN));
            return;
        }
        outbox.append(QByteArray(1, XmodemTransfer::ACK));
    }
};

// 跑完一次传输：接收方先发 'C'(或 NAK)，之后一来一回，直到传输结束
FileTransfer::Result run(FileTransfer &transfer, FakeReceiver &receiver, const QByteArray &data,
                         QString *message = nullptr, bool startByReceiver = true)
{
    QObject::connect(&transfer, &FileTransfer::sendRequested, [&](const QByteArray &bytes) { receiver.onSend(bytes); });
    QSignalSpy finished(&transfer, &FileTransfer::finished);
    transfer.start(data, QStringLiteral("app.bin"));
    if (startByReceiver)
        receiver.outbox.append(QByteArray(1, receiver.checksum ? XmodemTransfer::NAK : 'C'));

    for (int guard = 0; transfer.isActive() && guard < 10000; ++guard) {
        if (!receiver.outbox.isEmpty())
            transfer.feed(receiver.outbox.takeFirst());
        else
            QTest::qWait(5);  // 没东西可喂：让定时器(超时、原样发送的间隔)有机会跑
    }
    if (finished.isEmpty())
        return FileTransfer::Result::Failed;
    if (message)
        *message = finished.first().at(1).toString();
    return finished.first().at(0).value<FileTransfer::Result>();
}

QByteArray sampleData(int size)
{
    QByteArray data;
    for (int i = 0; i < size; ++i)
        data.append(char(i * 7 + 3));
    return data;
}

} // namespace

class TestFileTransfer : public QObject
{
    Q_OBJECT

private slots:
    void checksums();
    void xmodemCrc();
    void xmodemChecksum();
    void xmodem1kBlockSizes();
    void ymodem();
    void resendOnNakAndTimeout();
    void handshakeTimeout();
    void receiverCancels();
    void manualCancel();
    void rawChunks();
    void optionsJson();
    void fileStore();
    void againstSimulatedBootloader_data();
    void againstSimulatedBootloader();
    void leftoverBytesAfterFinish();
};

void TestFileTransfer::checksums()
{
    // 两个都是公认的校验值("123456789" 这串的标准结果)
    QCOMPARE(XmodemTransfer::crc16("123456789"), quint16(0x31C3));
    QCOMPARE(FileEntry::crc32("123456789"), quint32(0xCBF43926));
}

void TestFileTransfer::xmodemCrc()
{
    XmodemTransfer transfer(XmodemTransfer::Variant::Xmodem, 1000);
    FakeReceiver receiver;
    QSignalSpy progress(&transfer, &FileTransfer::progress);
    QSignalSpy handshake(&transfer, &FileTransfer::received);
    const QByteArray data = sampleData(300);
    QCOMPARE(run(transfer, receiver, data), FileTransfer::Result::Success);

    QCOMPARE(receiver.headers.size(), 3);  // 300 字节 = 128 + 128 + 44(补齐到 128)
    QCOMPARE(receiver.file.size(), 384);
    QCOMPARE(receiver.file.left(300), data);
    QCOMPARE(receiver.file.mid(300), QByteArray(84, XmodemTransfer::PAD));
    QCOMPARE(receiver.eots, 1);
    QCOMPARE(handshake.size(), 1);  // 收到的握手 'C' 报出来，命令行显示成 ← C
    QCOMPARE(handshake.first().at(0).toString(), QString("C"));
    QCOMPARE(progress.last().at(0).toLongLong(), 300);
}

void TestFileTransfer::xmodemChecksum()
{
    XmodemTransfer transfer(XmodemTransfer::Variant::Xmodem, 1000);
    FakeReceiver receiver;
    receiver.checksum = true;  // 开头发 NAK：老式累加和
    const QByteArray data = sampleData(200);
    QCOMPARE(run(transfer, receiver, data), FileTransfer::Result::Success);
    QCOMPARE(receiver.file.left(200), data);
}

void TestFileTransfer::xmodem1kBlockSizes()
{
    XmodemTransfer transfer(XmodemTransfer::Variant::Xmodem1K, 1000);
    FakeReceiver receiver;
    const QByteArray data = sampleData(2100);  // 1024 + 1024 + 52：最后一块也是 1024，跟超级终端一样
    QCOMPARE(run(transfer, receiver, data), FileTransfer::Result::Success);
    QCOMPARE(receiver.headers, (QList<char>{XmodemTransfer::STX, XmodemTransfer::STX, XmodemTransfer::STX}));
    QCOMPARE(receiver.file.size(), 3072);
    QCOMPARE(receiver.file.left(2100), data);
    QCOMPARE(receiver.file.mid(2100), QByteArray(972, XmodemTransfer::PAD));
}

void TestFileTransfer::ymodem()
{
    XmodemTransfer transfer(XmodemTransfer::Variant::Ymodem, 1000);
    FakeReceiver receiver;
    receiver.ymodem = true;
    const QByteArray data = sampleData(3000);
    QCOMPARE(run(transfer, receiver, data), FileTransfer::Result::Success);

    QCOMPARE(receiver.fileName, QString("app.bin"));
    QCOMPARE(receiver.fileSize, 3000);
    QCOMPARE(receiver.file.left(receiver.fileSize), data);  // YMODEM 按文件大小截掉填充
    QCOMPARE(receiver.eots, 2);  // 第一个 EOT 被 NAK，又发了一次
    QVERIFY(receiver.finalBlock);
}

void TestFileTransfer::resendOnNakAndTimeout()
{
    XmodemTransfer transfer(XmodemTransfer::Variant::Ymodem, 1000);
    transfer.setBlockTimeout(30);
    FakeReceiver receiver;
    receiver.ymodem = true;
    receiver.nakBlocks = 2;     // 前两次回 NAK
    receiver.ignoreBlocks = 1;  // 再有一次不理，等发送方超时重发
    const QByteArray data = sampleData(1500);
    QCOMPARE(run(transfer, receiver, data), FileTransfer::Result::Success);
    QCOMPARE(receiver.file.left(1500), data);  // 重发的块没有重复收进来
}

void TestFileTransfer::handshakeTimeout()
{
    XmodemTransfer transfer(XmodemTransfer::Variant::Ymodem, 50);
    FakeReceiver receiver;
    QString message;
    QCOMPARE(run(transfer, receiver, sampleData(10), &message, false), FileTransfer::Result::Failed);
    QVERIFY(message.contains("没有发 'C'"));
    QVERIFY(receiver.gotCancel);  // 放弃时告诉接收方
}

void TestFileTransfer::receiverCancels()
{
    XmodemTransfer transfer(XmodemTransfer::Variant::Xmodem, 1000);
    FakeReceiver receiver;
    receiver.cancelAfterBlocks = 1;
    QString message;
    QCOMPARE(run(transfer, receiver, sampleData(500), &message), FileTransfer::Result::Failed);
    QVERIFY(message.contains("接收方取消"));
}

void TestFileTransfer::manualCancel()
{
    XmodemTransfer transfer(XmodemTransfer::Variant::Xmodem, 1000);
    FakeReceiver receiver;
    QObject::connect(&transfer, &FileTransfer::sendRequested, [&](const QByteArray &bytes) { receiver.onSend(bytes); });
    QSignalSpy finished(&transfer, &FileTransfer::finished);
    transfer.start(sampleData(500), "a.bin");
    transfer.feed("C");  // 发出第 1 块
    transfer.cancel();
    QCOMPARE(finished.size(), 1);
    QCOMPARE(finished.first().at(0).value<FileTransfer::Result>(), FileTransfer::Result::Cancelled);
    QVERIFY(receiver.gotCancel);
    QVERIFY(!transfer.isActive());
}

void TestFileTransfer::rawChunks()
{
    RawTransfer transfer(256, 0);
    QList<QByteArray> chunks;
    QObject::connect(&transfer, &FileTransfer::sendRequested, [&](const QByteArray &bytes) { chunks.append(bytes); });
    QSignalSpy finished(&transfer, &FileTransfer::finished);
    const QByteArray data = sampleData(1000);
    transfer.start(data, "a.bin");
    QVERIFY(finished.wait(1000));
    QCOMPARE(chunks.size(), 4);  // 256 × 3 + 232
    QCOMPARE(chunks.last().size(), 232);
    QCOMPARE(chunks.join(), data);
    QCOMPARE(finished.first().at(0).value<FileTransfer::Result>(), FileTransfer::Result::Success);
}

void TestFileTransfer::optionsJson()
{
    TransferOptions options;
    options.protocol = TransferOptions::Protocol::Raw;
    options.chunkSize = 64;
    options.intervalMs = 20;
    TransferOptions copy;
    QVERIFY(TransferOptions::fromJson(options.toJson(), copy, nullptr));
    QCOMPARE(copy.protocol, TransferOptions::Protocol::Raw);
    QCOMPARE(copy.chunkSize, 64);
    QCOMPARE(copy.intervalMs, 20);
    QCOMPARE(copy.describe(), QString("原样发送 · 每块 64 字节 · 间隔 20 ms"));

    QString error;
    QVERIFY(!TransferOptions::fromJson(QJsonObject{{"protocol", "zmodem"}}, copy, &error));
    QVERIFY(error.contains("zmodem"));
    QVERIFY(!TransferOptions::fromJson(QJsonObject{{"protocol", "raw"}, {"chunkSize", 0}}, copy, &error));
}

void TestFileTransfer::fileStore()
{
    QTemporaryDir dir;
    const QString path = dir.filePath("app.bin");
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("hello");
    file.close();

    FileStore store;
    FileEntry entry;
    entry.name = "固件";
    entry.path = path;
    entry.options.protocol = TransferOptions::Protocol::Xmodem1K;
    const QString id = store.add(entry);
    QVERIFY(!id.isEmpty());

    QByteArray data;
    QVERIFY(store.at(0).read(&data, nullptr));
    QCOMPARE(data, QByteArray("hello"));
    QCOMPARE(store.at(0).fileName(), QString("app.bin"));

    // 存出来再读回去
    FileStore copy;
    copy.loadJson(store.toJson());
    QCOMPARE(copy.count(), 1);
    QCOMPARE(copy.at(0).id, id);
    QCOMPARE(copy.at(0).path, path);
    QCOMPARE(copy.at(0).options.protocol, TransferOptions::Protocol::Xmodem1K);

    // 文件被删了：读的时候说清楚
    QFile::remove(path);
    QString error;
    QVERIFY(!copy.at(0).read(&data, &error));
    QVERIFY(error.contains("文件不在了"));
}

// 「测试数据」里的假 Bootloader 跟发送方对一遍：三种协议都要能收全，收到的 CRC32 跟原文件一样
void TestFileTransfer::againstSimulatedBootloader_data()
{
    QTest::addColumn<int>("variant");
    QTest::addColumn<int>("size");
    QTest::newRow("xmodem") << int(XmodemTransfer::Variant::Xmodem) << 1000;
    QTest::newRow("xmodem1k") << int(XmodemTransfer::Variant::Xmodem1K) << 5000;
    QTest::newRow("ymodem") << int(XmodemTransfer::Variant::Ymodem) << 5000;
    QTest::newRow("ymodem-256blocks") << int(XmodemTransfer::Variant::Ymodem) << 300 * 1024;  // 块号绕回 0
}

void TestFileTransfer::againstSimulatedBootloader()
{
    QFETCH(int, variant);
    QFETCH(int, size);
    XmodemTransfer transfer(XmodemTransfer::Variant(variant), 1000);
    SimulatedBootloader bootloader;
    bootloader.begin();

    QByteArrayList outbox{bootloader.poll()};  // 开头的 'C'
    QObject::connect(&transfer, &FileTransfer::sendRequested, [&](const QByteArray &bytes) {
        outbox.append(bootloader.feed(bytes));
    });
    QSignalSpy finished(&transfer, &FileTransfer::finished);
    QByteArray data = sampleData(size);
    data.append(XmodemTransfer::PAD);  // 文件本身以 0x1A 结尾：YMODEM 按大小截，不能误删
    if (variant == int(XmodemTransfer::Variant::Xmodem) || variant == int(XmodemTransfer::Variant::Xmodem1K))
        data.chop(1);  // XMODEM 不带大小，接收方只能去掉末尾的 0x1A，这种文件本来就分不清
    transfer.start(data, "fw.bin");
    for (int guard = 0; transfer.isActive() && guard < 100000 && !outbox.isEmpty(); ++guard)
        transfer.feed(outbox.takeFirst());

    QCOMPARE(finished.size(), 1);
    QCOMPARE(finished.first().at(0).value<FileTransfer::Result>(), FileTransfer::Result::Success);
    QVERIFY(!bootloader.isReceiving());
    const QString report = bootloader.takeReport();
    QVERIFY2(report.contains(QString("%1 字节").arg(data.size())), qPrintable(report));
    QVERIFY2(report.contains(QString("%1").arg(FileEntry::crc32(data), 8, 16, QLatin1Char('0')).toUpper()), qPrintable(report));
}

// 设备把最后的 ACK 和"收到文件……"一起发过来：传输只用掉 ACK，后面的文字交回解码器
void TestFileTransfer::leftoverBytesAfterFinish()
{
    XmodemTransfer transfer(XmodemTransfer::Variant::Xmodem, 1000);
    transfer.start(sampleData(10), "a.bin");
    QCOMPARE(transfer.feed("C"), qsizetype(1));     // 发出第 1 块
    QCOMPARE(transfer.feed("\x06"), qsizetype(1));  // ACK，发出 EOT
    QCOMPARE(transfer.feed("\x06OK\r\n"), qsizetype(1));  // ACK 结束，后面 4 个字节不归它
    QVERIFY(!transfer.isActive());

    RawTransfer raw(256, 0);
    raw.start(sampleData(10), "a.bin");
    QCOMPARE(raw.feed("hello"), qsizetype(0));  // 原样发送不看回复，设备的文字照常显示
}

QTEST_GUILESS_MAIN(TestFileTransfer)
#include "tst_filetransfer.moc"
