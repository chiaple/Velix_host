// 文件区和文件传输协议的测试。
// 传输协议用一个"假接收方"测：它按 XMODEM / YMODEM 接收方的规矩解析收到的块、回 ACK / NAK，
// 还能故意回错、装死、取消，看发送方处理得对不对。不用接板子
#include <QDir>
#include <QFile>
#include <functional>
#include <memory>
#include <QTimer>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include "comm/filetransfer.h"
#include "comm/simulatedbootloader.h"
#include "comm/xmodem.h"
#include "comm/stm32isp.h"
#include "comm/programmer.h"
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
    void findMissingFilesInFolder();
    void removeSeveralAndClear();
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
    void stm32Isp_data();
    void stm32Isp();
    void stm32IspFailures();
    void programmerCommands();
    void programmerRuns();
};

void TestFileTransfer::checksums()
{
    // 两个都是公认的校验值("123456789" 这串的标准结果)
    QCOMPARE(XmodemTransfer::crc16("123456789"), quint16(0x31C3));
    QCOMPARE(FileEntry::crc32("123456789"), quint32(0xCBF43926));

    // 边读边算：超过一块(1 MB)的文件跟整个读进来算的一样
    QTemporaryDir dir;
    QFile file(dir.filePath("big.bin"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    QByteArray big(3 * 1024 * 1024 + 17, Qt::Uninitialized);
    for (int i = 0; i < big.size(); ++i)
        big[i] = char(i * 31 + (i >> 8));
    file.write(big);
    file.close();
    quint32 crc = 0;
    QVERIFY(FileEntry::crc32OfFile(file.fileName(), &crc));
    QCOMPARE(crc, FileEntry::crc32(big));
    QVERIFY(!FileEntry::crc32OfFile(dir.filePath("none.bin"), &crc));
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
    QVERIFY(message.contains("仍未发送 'C'"));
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
    // 文件不再带传输方式(流程步骤里设、手动发时选)：新文件存出来没有 "transfer"
    QVERIFY(!store.toJson().last().toObject().contains("transfer"));
    QVERIFY(!copy.at(0).hasLegacyOptions);
    // 老版本存的文件带着传输方式：读进来记成 legacyOptions，原样存回去(老流程还要用)
    QJsonArray old = store.toJson();
    QJsonObject oldFile = old.last().toObject();
    oldFile.insert("transfer", QJsonObject{{"protocol", "xmodem1k"}, {"handshakeTimeoutMs", 5000}});
    old.replace(old.size() - 1, oldFile);
    FileStore legacy;
    legacy.loadJson(old);
    QVERIFY(legacy.at(0).hasLegacyOptions);
    QCOMPARE(legacy.at(0).legacyOptions.protocol, TransferOptions::Protocol::Xmodem1K);
    QCOMPARE(legacy.at(0).legacyOptions.handshakeTimeoutMs, 5000);
    QVERIFY(legacy.toJson().last().toObject().contains("transfer"));

    // 文件被删了：读的时候说清楚
    QFile::remove(path);
    QString error;
    QVERIFY(!copy.at(0).read(&data, &error));
    QVERIFY(error.contains("文件不存在"));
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

// 换了电脑，文件区里的路径对不上：选一个文件夹，按文件名找回
void TestFileTransfer::findMissingFilesInFolder()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    auto touch = [&](const QString &relative) {
        QDir().mkpath(QFileInfo(root + "/" + relative).absolutePath());
        QFile file(root + "/" + relative);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("x");
    };
    touch("主程序/fw.bin");
    touch("备份/fw.bin");
    touch("测试程序/单相/a.bin");
    touch(".hidden/b.bin");
    touch("here.bin");

    FileStore store;
    auto add = [&](const QString &name, const QString &path) {
        FileEntry entry;
        entry.name = name;
        entry.path = path;
        store.add(entry);
    };
    add("主程序", "D:/桌面/主程序/fw.bin");      // 0：两个 fw.bin，跟「主程序」那个对得上一层
    add("单相", "D:\\桌面\\测试程序\\单相\\A.BIN");  // 1：Windows 的 \、大小写不一样
    add("说不清", "D:/别处/fw.bin");            // 2：两个 fw.bin 都对不上，不选
    add("隐藏", "D:/x/b.bin");                 // 3：只在隐藏文件夹里，不算
    add("本来就在", root + "/here.bin");        // 4：路径在，不管
    QCOMPARE(store.missingCount(), 4);

    const FileStore::Relink result = store.findMissingIn(root);
    QCOMPARE(result.found.size(), 2);
    QCOMPARE(result.found.at(0).first, 0);
    QCOMPARE(QDir::cleanPath(result.found.at(0).second), QDir::cleanPath(root + "/主程序/fw.bin"));
    QCOMPARE(result.found.at(1).first, 1);
    QCOMPARE(QDir::cleanPath(result.found.at(1).second), QDir::cleanPath(root + "/测试程序/单相/a.bin"));
    QCOMPARE(result.ambiguous, QList<int>{2});
    QCOMPARE(result.notFound, QList<int>{3});
    QVERIFY(!result.stopped);

    QVERIFY(store.findMissingIn(root, 1).stopped);  // 翻到上限就停
}

// 多选删除：一次移除几个只通知一次；全部删除连文件夹一起清掉
void TestFileTransfer::removeSeveralAndClear()
{
    FileStore store;
    QStringList ids;
    for (const char *name : {"a", "b", "c"}) {
        FileEntry entry;
        entry.name = name;
        entry.folder = "主控";
        ids.append(store.add(entry));
    }
    QSignalSpy changed(&store, &FileStore::changed);
    store.removeFiles({ids.at(0), ids.at(2), "不存在"});
    QCOMPARE(changed.size(), 1);
    QCOMPARE(store.count(), 1);
    QCOMPARE(store.at(0).name, QString("b"));
    store.removeFiles({"不存在"});
    QCOMPARE(changed.size(), 1);  // 什么都没删：不通知

    store.clear();
    QCOMPARE(store.count(), 0);
    QVERIFY(store.folders().isEmpty());
}

QTEST_GUILESS_MAIN(TestFileTransfer)
// 假的 STM32 系统 Bootloader(AN3155)：认 0x7F、GET、扩展 / 老擦除、写、读、运行；Flash 64 KB 放在 0x08000000
class FakeStm32 : public QObject
{
public:
    explicit FakeStm32(FileTransfer *transfer, bool extendedErase = true)
        : flash(65536, char(0x00)), m_transfer(transfer), m_extended(extendedErase)
    {
        connect(transfer, &FileTransfer::sendRequested, this, [this](const QByteArray &data) {
            for (char c : data) handle(quint8(c));
        });
    }
    QByteArray flash;
    bool erased = false;
    quint32 goAddress = 0;
    bool corruptRead = false;  // 读回来故意改一个字节：测校验
    bool nackWrite = false;    // 写命令回 NACK：测读保护
    bool silent = false;       // 不理 0x7F：测 BOOT0 没拉高

private:
    void reply(const QByteArray &bytes)
    {
        QTimer::singleShot(0, this, [this, bytes] { m_transfer->feed(bytes); });
    }
    static QByteArray ack() { return QByteArray(1, Stm32IspTransfer::ACK); }
    void handle(quint8 c)
    {
        m_buf.append(char(c));
        const QByteArray &b = m_buf;
        auto done = [this] { m_buf.clear(); };
        switch (m_state) {
        case 0:  // 等命令
            if (b.size() == 1 && c == 0x7F) {
                if (!silent) { m_synced = true; reply(ack()); }
                done();
            } else if (b.size() == 2) {
                const quint8 code = quint8(b[0]);
                if (quint8(b[1]) != quint8(~code)) { reply(QByteArray(1, Stm32IspTransfer::NACK)); done(); break; }
                done();
                if (code == 0x00) {
                    QByteArray r = ack();
                    const QByteArray commands = m_extended ? QByteArray("\x00\x01\x02\x11\x21\x31\x44", 7)
                                                           : QByteArray("\x00\x01\x02\x11\x21\x31\x43", 7);
                    r.append(char(commands.size())).append(char(0x31)).append(commands).append(Stm32IspTransfer::ACK);
                    reply(r);
                } else if (code == 0x44 || code == 0x43) { reply(ack()); m_state = code; }
                else if (code == 0x31) { if (nackWrite) { reply(QByteArray(1, Stm32IspTransfer::NACK)); } else { reply(ack()); m_state = 0x31; } }
                else if (code == 0x11 || code == 0x21) { reply(ack()); m_state = code; }
                else reply(QByteArray(1, Stm32IspTransfer::NACK));
            }
            break;
        case 0x44:
            if (b.size() == 3) { erased = quint8(b[0]) == 0xFF && quint8(b[1]) == 0xFF; flash.fill(char(0xFF)); reply(ack()); done(); m_state = 0; }
            break;
        case 0x43:
            if (b.size() == 2) { erased = quint8(b[0]) == 0xFF; flash.fill(char(0xFF)); reply(ack()); done(); m_state = 0; }
            break;
        case 0x31: case 0x11: case 0x21:  // 地址 + 异或
            if (b.size() == 5) {
                m_address = (quint32(quint8(b[0])) << 24) | (quint32(quint8(b[1])) << 16) | (quint32(quint8(b[2])) << 8) | quint8(b[3]);
                done();
                reply(ack());
                if (m_state == 0x21) { goAddress = m_address; m_state = 0; }
                else m_state = m_state == 0x31 ? 0x131 : 0x111;
            }
            break;
        case 0x131:  // 长度-1、数据、异或
            if (b.size() >= 1 && b.size() == quint8(b[0]) + 3) {
                const QByteArray data = b.mid(1, quint8(b[0]) + 1);
                flash.replace(int(m_address - 0x08000000), data.size(), data);
                done(); reply(ack()); m_state = 0;
            }
            break;
        case 0x111:  // 长度-1、取反
            if (b.size() == 2) {
                const int n = quint8(b[0]) + 1;
                QByteArray r = ack() + flash.mid(int(m_address - 0x08000000), n);
                if (corruptRead) r[3] = char(r[3] ^ 1);
                done(); reply(r); m_state = 0;
            }
            break;
        }
    }
    FileTransfer *m_transfer;
    bool m_extended;
    QByteArray m_buf;
    int m_state = 0;
    quint32 m_address = 0;
    bool m_synced = false;
};

void TestFileTransfer::stm32Isp_data()
{
    QTest::addColumn<bool>("extended");
    QTest::newRow("扩展擦除 0x44") << true;
    QTest::newRow("老擦除 0x43") << false;
}

// 1000 字节(不是 4 的倍数)写到 0x08000100：先同步、GET、擦除、按 256 字节写、读回来校验、从那里运行
void TestFileTransfer::stm32Isp()
{
    QFETCH(bool, extended);
    TransferOptions options;
    QString error;
    QVERIFY2(TransferOptions::fromJson(QJsonObject{{"protocol", "stm32isp"}, {"address", "0x08000100"}}, options, &error),
             qPrintable(error));
    QCOMPARE(options.address, 0x08000100u);
    QVERIFY(options.erase && options.verify && options.go);
    TransferOptions again;
    QVERIFY(TransferOptions::fromJson(options.toJson(), again, &error));
    QCOMPARE(again.address, 0x08000100u);
    QVERIFY(options.describe().contains(QStringLiteral("08000100")));

    std::unique_ptr<FileTransfer> transfer(FileTransfer::create(options));
    QVERIFY(dynamic_cast<Stm32IspTransfer *>(transfer.get()));
    FakeStm32 chip(transfer.get(), extended);
    QSignalSpy finished(transfer.get(), &FileTransfer::finished);
    QSignalSpy progress(transfer.get(), &FileTransfer::progress);
    QByteArray firmware;
    for (int i = 0; i < 1000; ++i) firmware.append(char(i * 7));
    transfer->start(firmware, QStringLiteral("app.bin"));
    QVERIFY(finished.wait(5000));
    QCOMPARE(finished.at(0).at(0).value<FileTransfer::Result>(), FileTransfer::Result::Success);
    QVERIFY(chip.erased);
    QCOMPARE(chip.flash.mid(0x100, 1000), firmware);
    QCOMPARE(chip.flash.mid(0x100 + 1000, 4), QByteArray(4, char(0xFF)));  // 补到 4 的倍数用 FF
    QCOMPARE(chip.goAddress, 0x08000100u);
    QCOMPARE(progress.last().at(0).toLongLong(), qint64(1000));
}

// 读回来不一样、写命令 NACK(读保护)、芯片不理 0x7F(BOOT0 没拉高)：都按失败结束，说清楚是哪一步
void TestFileTransfer::stm32IspFailures()
{
    auto run = [](const std::function<void(FakeStm32 &)> &setup, int syncTimeout = 3000) {
        Stm32IspTransfer::Options options;
        options.syncTimeoutMs = syncTimeout;
        Stm32IspTransfer transfer(options);
        transfer.setStepTimeout(300);
        FakeStm32 chip(&transfer);
        setup(chip);
        QSignalSpy finished(&transfer, &FileTransfer::finished);
        transfer.start(QByteArray(600, 'x'), QString());
        if (!finished.wait(5000)) return QString(QStringLiteral("没结束"));
        return finished.at(0).at(0).value<FileTransfer::Result>() == FileTransfer::Result::Failed
                   ? finished.at(0).at(1).toString() : QStringLiteral("没失败");
    };
    QString message = run([](FakeStm32 &chip) { chip.corruptRead = true; });
    QVERIFY2(message.contains(QStringLiteral("校验不对")), qPrintable(message));
    message = run([](FakeStm32 &chip) { chip.nackWrite = true; });
    QVERIFY2(message.contains(QStringLiteral("NACK")), qPrintable(message));
    message = run([](FakeStm32 &chip) { chip.silent = true; }, 1200);
    QVERIFY2(message.contains(QStringLiteral("同步")), qPrintable(message));
}

// 各种烧录工具的命令行：.bin 带地址、.hex 不带；擦除 / 校验 / 运行开关；J-Link 用脚本
void TestFileTransfer::programmerCommands()
{
    TransferOptions o;
    o.protocol = TransferOptions::Protocol::Programmer;
    o.program = QStringLiteral("/x/tool");
    o.address = 0x08004000;
    o.device = QStringLiteral("STM32F407VG");
    auto c = ProgrammerTransfer::command(o, QStringLiteral("/t/a.bin"), QStringLiteral("/t/s.jlink"));
    QCOMPARE(c.program, QStringLiteral("/x/tool"));
    QVERIFY(c.arguments.join(' ').contains(QStringLiteral("-device STM32F407VG -if SWD -speed 4000")));
    QVERIFY(c.arguments.endsWith(QStringLiteral("/t/s.jlink")));
    QVERIFY(c.script.contains(QStringLiteral("erase\nloadfile \"/t/a.bin\" 0x08004000\nverifybin \"/t/a.bin\" 0x08004000\nr\ng\nqc")));
    c = ProgrammerTransfer::command(o, QStringLiteral("/t/a.hex"), QStringLiteral("/t/s.jlink"));
    QVERIFY(c.script.contains(QStringLiteral("loadfile \"/t/a.hex\"\n")));  // hex 自带地址
    QVERIFY(!c.script.contains(QStringLiteral("verifybin")));

    o.tool = TransferOptions::Tool::StLink;
    o.erase = false;
    c = ProgrammerTransfer::command(o, QStringLiteral("/t/a.bin"), QString());
    QCOMPARE(c.arguments, QStringList({"-c", "port=SWD", "freq=4000", "-w", "/t/a.bin", "0x08004000", "-v", "-rst"}));

    o.tool = TransferOptions::Tool::OpenOcd;
    o.device = QStringLiteral("target/stm32f4x.cfg");
    o.go = false;
    c = ProgrammerTransfer::command(o, QStringLiteral("/t/a.elf"), QString());
    QCOMPARE(c.arguments, QStringList({"-f", "interface/stlink.cfg", "-f", "target/stm32f4x.cfg", "-c",
                                       "program \"/t/a.elf\" verify exit"}));

    o.tool = TransferOptions::Tool::Dfu;
    o.device = QStringLiteral("0483:df11");
    o.go = true;
    c = ProgrammerTransfer::command(o, QStringLiteral("/t/a.bin"), QString());
    QCOMPARE(c.arguments, QStringList({"-d", "0483:df11", "-a", "0", "-s", "0x08004000:leave", "-D", "/t/a.bin"}));

    o.tool = TransferOptions::Tool::Custom;
    o.arguments = QStringLiteral("flash \"${file}\" --base ${address}");
    c = ProgrammerTransfer::command(o, QStringLiteral("/t/my file.bin"), QString());
    QCOMPARE(c.arguments, QStringList({"flash", "/t/my file.bin", "--base", "0x08004000"}));

    // 存取
    TransferOptions loaded;
    QString error;
    QVERIFY2(TransferOptions::fromJson(o.toJson(), loaded, &error), qPrintable(error));
    QVERIFY(loaded.protocol == TransferOptions::Protocol::Programmer && loaded.tool == TransferOptions::Tool::Custom);
    QCOMPARE(loaded.arguments, o.arguments);
    QCOMPARE(loaded.address, 0x08004000u);
    QVERIFY(!TransferOptions::fromJson(QJsonObject{{"protocol", "programmer"}, {"tool", "magic"}}, loaded, &error));
}

// 真的跑一个程序(假烧录工具)：固件写进临时文件交给它，进度按输出里的百分比，退出码不是 0 算失败；不用连接
void TestFileTransfer::programmerRuns()
{
    TransferOptions o;
    o.protocol = TransferOptions::Protocol::Programmer;
    o.tool = TransferOptions::Tool::Custom;
    o.program = QStringLiteral(FAKE_PROGRAMMER);
    o.arguments = QStringLiteral("--file ${file} --at ${address}");
    {
        std::unique_ptr<FileTransfer> transfer(FileTransfer::create(o));
        QVERIFY(!transfer->needsConnection());
        QSignalSpy finished(transfer.get(), &FileTransfer::finished);
        QSignalSpy progress(transfer.get(), &FileTransfer::progress);
        QSignalSpy log(transfer.get(), &FileTransfer::logMessage);
        transfer->start(QByteArray(1234, 'x'), QStringLiteral("app.bin"));
        QVERIFY(finished.wait(10000));
        QCOMPARE(finished.at(0).at(0).value<FileTransfer::Result>(), FileTransfer::Result::Success);
        QStringList lines;
        for (const auto &args : log) lines << args.at(0).toString();
        QVERIFY2(lines.contains(QStringLiteral("size=1234")), qPrintable(lines.join('\n')));
        QVERIFY(lines.contains(QStringLiteral("arg 0x08000000")));
        QVERIFY(progress.count() >= 2);
        QCOMPARE(progress.at(0).at(0).toLongLong(), qint64(617));  // 50%
    }
    {
        qputenv("FAKE_PROGRAMMER_EXIT", "3");
        std::unique_ptr<FileTransfer> transfer(FileTransfer::create(o));
        QSignalSpy finished(transfer.get(), &FileTransfer::finished);
        transfer->start(QByteArray(16, 'x'), QStringLiteral("app.hex"));
        QVERIFY(finished.wait(10000));
        qunsetenv("FAKE_PROGRAMMER_EXIT");
        QCOMPARE(finished.at(0).at(0).value<FileTransfer::Result>(), FileTransfer::Result::Failed);
        QVERIFY2(finished.at(0).at(1).toString().contains(QStringLiteral("target not found")),
                 qPrintable(finished.at(0).at(1).toString()));
    }
    {
        o.program = QStringLiteral("/no/such/programmer");
        std::unique_ptr<FileTransfer> transfer(FileTransfer::create(o));
        QSignalSpy finished(transfer.get(), &FileTransfer::finished);
        transfer->start(QByteArray(16, 'x'), QStringLiteral("app.bin"));
        QVERIFY(!finished.isEmpty() || finished.wait(10000));
        QCOMPARE(finished.at(0).at(0).value<FileTransfer::Result>(), FileTransfer::Result::Failed);
    }
}

#include "tst_filetransfer.moc"
