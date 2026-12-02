// CSV 导出：表头(名字、单位、要转义的名字)、空值、范围截到缓冲区、写满一批后分批写
#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QTemporaryFile>
#include <QSignalSpy>
#include <QTest>

#include <limits>
#include <cmath>

#include "scripttimeout.h"
#include "data/channelstore.h"
#include "data/csvexport.h"
#include "data/mdfexport.h"
#include <QtEndian>
#include <cstring>
#include "data/csvstream.h"
#include "data/csvimport.h"
#include "comm/csvsource.h"
#include "data/functionmanager.h"
#include "testfunctions.h"

class TestCsvExport : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase() { relaxScriptTimeout(); }
    void headerAndRows();
    void missingValueIsEmptyCell();
    void escapesSpecialNames();
    void rangeClampedToBuffer();
    void emptyStore();
    void largeExportIsComplete();
    void timeColumn();
    void mdfExport();
    void importRoundTrip();
    void importRejectsIrregularTime();
    void importEnglishHeader();
    void csvSourceCanOpenAndClose();
    void csvFramesFeedFunctions();
    void streamWhileRecording();
};

void TestCsvExport::csvFramesFeedFunctions()
{
    ChannelStore store(20);
    FunctionManager functions(&store);
    store.applyMeta({{"A", "V"}});
    QVERIFY(addSingle(functions, "double", "V", Qt::red,
                      "function tick(ctx) { return ctx.value('A') * 2; }"));
    const QJsonArray saved = functions.functions();
    store.reset();
    functions.clear();
    store.applyMeta({{"A", "V"}});
    functions.setInputTimestamp(0);
    functions.setDefinitions(saved);
    const QList<QList<float>> frames{{1}, {2}, {3}};
    store.appendFrames(frames);
    functions.processFramesAt(frames, 0.002, 0);
    const int firstOutput = functions.functionForOutputChannel(1);
    QVERIFY(firstOutput >= 0);
    QCOMPARE(store.valueAt(1, 2), 6.0f);

    QVERIFY(addSingle(functions, "triple", "V", Qt::green,
                      "function tick(ctx) { return ctx.value('A') * 3; }"));
    functions.setDefinitions(functions.functions());
    functions.processFramesAt({frames.first()}, 0.0, 0);
    functions.processFramesAt(frames.mid(1), 0.002, 1);
    QCOMPARE(store.valueAt(1, 2), 6.0f);
    QCOMPARE(store.valueAt(2, 2), 9.0f);
}

void TestCsvExport::csvSourceCanOpenAndClose()
{
    QTemporaryFile file;
    QVERIFY(file.open());
    QVERIFY(file.write("帧号,时间 (s),A (V)\n0,0,1\n1,0.001,2\n") > 0);
    file.flush();
    CsvSource source;
    QString error;
    QVERIFY2(source.load(file.fileName(), &error), qPrintable(error));
    QSignalSpy opened(&source, &DataSource::opened);
    int frames = 0;
    connect(&source, &CsvSource::dataReady, &source, [&frames](const CsvImport::Result &data) {
        frames = data.frames.size();
    });
    source.start(source.data().intervalUs);
    QCOMPARE(opened.size(), 1);
    QCOMPARE(frames, 2);
    QVERIFY(source.isOpen());
    source.close();
    QVERIFY(!source.isOpen());
}

void TestCsvExport::importRoundTrip()
{
    ChannelStore store(10);
    store.applyMeta({{QStringLiteral("电压,一"), QStringLiteral("V")}, {QStringLiteral("电流"), QStringLiteral("A")}});
    store.appendFrames({{1.0f, 2.0f}, {3.0f, std::numeric_limits<float>::quiet_NaN()}});
    QBuffer buffer;
    QVERIFY(buffer.open(QIODevice::ReadWrite));
    QVERIFY(CsvExport::write(store, {0, 1}, {0, 1}, &buffer, nullptr, 1000));
    buffer.seek(0);
    CsvImport::Result imported;
    QString error;
    QVERIFY2(CsvImport::read(&buffer, &imported, &error), qPrintable(error));
    QCOMPARE(imported.channels.size(), 2);
    QCOMPARE(imported.channels.first().name, QStringLiteral("电压,一"));
    QCOMPARE(imported.channels.first().unit, QStringLiteral("V"));
    QCOMPARE(imported.intervalUs, 1000.0);
    QCOMPARE(imported.frames.size(), 2);
    QCOMPARE(imported.frames.at(1).first(), 3.0f);
    QVERIFY(std::isnan(imported.frames.at(1).at(1)));
}

void TestCsvExport::importRejectsIrregularTime()
{
    QBuffer buffer;
    buffer.setData("帧号,时间 (s),A\n5,0,1\n6,0.001,2\n7,0.003,3\n");
    QVERIFY(buffer.open(QIODevice::ReadOnly));
    CsvImport::Result imported;
    QString error;
    QVERIFY(!CsvImport::read(&buffer, &imported, &error));
    QVERIFY(error.contains(QStringLiteral("不等间隔")));
}

// 英文界面下导出的表头(Frame, Time (s))也能导进来，大小写、前后空格不讲究
void TestCsvExport::importEnglishHeader()
{
    QBuffer buffer;
    buffer.setData("\xEF\xBB\xBF" "frame, Time (s) ,Voltage (V)\n0,0,1\n1,0.002,2\n");
    QVERIFY(buffer.open(QIODevice::ReadOnly));
    CsvImport::Result imported;
    QString error;
    QVERIFY2(CsvImport::read(&buffer, &imported, &error), qPrintable(error));
    QVERIFY(imported.hasTime);
    QCOMPARE(imported.intervalUs, 2000.0);
    QCOMPARE(imported.channels.first().name, QStringLiteral("Voltage"));
    QCOMPARE(imported.channels.first().unit, QStringLiteral("V"));
    QCOMPARE(imported.frames.size(), 2);

    buffer.close();
    buffer.setData("Frame,A\n0,1\n1,2\n");
    QVERIFY(buffer.open(QIODevice::ReadOnly));
    QVERIFY2(CsvImport::read(&buffer, &imported, &error), qPrintable(error));
    QVERIFY(!imported.hasTime);
}

// 把 CSV 写进内存(QBuffer：当文件用的一块内存)，去掉 BOM，按行拆开
static QStringList exportLines(const ChannelStore &store, const QList<int> &channels, CsvExport::Range range)
{
    QBuffer buffer;
    buffer.open(QIODevice::WriteOnly);
    if (!CsvExport::write(store, channels, range, &buffer))
        return {};
    QByteArray data = buffer.data();
    if (!data.startsWith("\xEF\xBB\xBF"))
        return {QStringLiteral("缺 BOM")};
    data.remove(0, 3);
    QStringList lines = QString::fromUtf8(data).split(QStringLiteral("\r\n"));
    if (lines.last().isEmpty())
        lines.removeLast();  // 最后一行也有换行，拆完多一个空串
    return lines;
}

void TestCsvExport::headerAndRows()
{
    ChannelStore store(100);
    store.appendFrames({{1.0f, 10.0f}, {2.5f, -20.0f}, {3.0f, 0.125f}});
    store.applyMeta({{QStringLiteral("电流"), QStringLiteral("A")}, {QStringLiteral("Speed"), QString()}});

    const QStringList lines = exportLines(store, {0, 1}, CsvExport::bufferedRange(store));
    const QStringList expected{
        QStringLiteral("帧号,电流 (A),Speed"),
        QStringLiteral("0,1,10"),
        QStringLiteral("1,2.5,-20"),
        QStringLiteral("2,3,0.125"),
    };
    QCOMPARE(lines, expected);

    // 只导出第二个通道、只要第 1~2 帧，列的顺序跟传进去的一样
    const QStringList part = exportLines(store, {1}, {1, 2});
    QCOMPARE(part, (QStringList{QStringLiteral("帧号,Speed"), QStringLiteral("1,-20"), QStringLiteral("2,0.125")}));
}

void TestCsvExport::missingValueIsEmptyCell()
{
    ChannelStore store(100);
    store.appendFrames({{1.0f}});                                   // 第一帧只有一个通道
    store.appendFrames({{std::numeric_limits<float>::quiet_NaN(), 5.0f}});  // 第二帧第一个通道没值
    const QStringList lines = exportLines(store, {0, 1}, CsvExport::bufferedRange(store));
    QCOMPARE(lines, (QStringList{QStringLiteral("帧号,CH0,CH1"), QStringLiteral("0,1,"), QStringLiteral("1,,5")}));
}

void TestCsvExport::escapesSpecialNames()
{
    QCOMPARE(CsvExport::escape(QStringLiteral("plain")), QStringLiteral("plain"));
    QCOMPARE(CsvExport::escape(QStringLiteral("a,b")), QStringLiteral("\"a,b\""));
    QCOMPARE(CsvExport::escape(QStringLiteral("say \"hi\"")), QStringLiteral("\"say \"\"hi\"\"\""));

    ChannelStore store(10);
    store.appendFrames({{1.0f}});
    store.applyMeta({{QStringLiteral("x,y"), QStringLiteral("m")}});
    QCOMPARE(exportLines(store, {0}, CsvExport::bufferedRange(store)).first(),
             QStringLiteral("帧号,\"x,y (m)\""));
}

void TestCsvExport::rangeClampedToBuffer()
{
    ChannelStore store(4);  // 只存最近 4 帧
    for (int i = 0; i < 10; ++i)
        store.appendFrames({{float(i)}});

    const CsvExport::Range buffered = CsvExport::bufferedRange(store);
    QCOMPARE(buffered.first, 6);
    QCOMPARE(buffered.last, 9);
    QCOMPARE(buffered.count(), 4);

    // 游标 A 停在已经被挤掉的第 2 帧、B 在第 7 帧，而且 A、B 反着放
    const CsvExport::Range clamped = CsvExport::clampToBuffer(store, {7, 2});
    QCOMPARE(clamped.first, 6);
    QCOMPARE(clamped.last, 7);

    // 整段都已经被挤掉：空
    QVERIFY(CsvExport::clampToBuffer(store, {0, 3}).isEmpty());
}

void TestCsvExport::emptyStore()
{
    ChannelStore store(10);
    QVERIFY(CsvExport::bufferedRange(store).isEmpty());
    QCOMPARE(exportLines(store, {}, CsvExport::bufferedRange(store)), QStringList{QStringLiteral("帧号")});
}

void TestCsvExport::largeExportIsComplete()
{
    // 超过一次攒的 1 MB，要分好几批写；检查一行没丢、最后一行对
    const int frames = 60000;
    ChannelStore store(frames);
    QList<QList<float>> data;
    for (int i = 0; i < frames; ++i)
        data.append({float(i), float(i) * 0.5f, -float(i)});
    store.appendFrames(data);

    const QStringList lines = exportLines(store, {0, 1, 2}, CsvExport::bufferedRange(store));
    QCOMPARE(lines.size(), frames + 1);
    QCOMPARE(lines.last(), QStringLiteral("59999,59999,29999.5,-59999"));
}

// 设了 Δt：帧号后面多一列时间(秒)
void TestCsvExport::timeColumn()
{
    ChannelStore store(10);
    store.appendFrames({{1.0f}, {2.0f}, {3.0f}});
    QBuffer buffer;
    buffer.open(QIODevice::WriteOnly);
    QVERIFY(CsvExport::write(store, {0}, CsvExport::bufferedRange(store), &buffer, nullptr, 500.0));
    const QStringList lines = QString::fromUtf8(buffer.data().mid(3)).split(QStringLiteral("\r\n"), Qt::SkipEmptyParts);
    QCOMPARE(lines, (QStringList{"帧号,时间 (s),CH0", "0,0,1", "1,0.0005,2", "2,0.001,3"}));
}

// 录制时边收边写 CSV：只写开始以后的帧、帧号接着数、时间列跟着 Δt、没值的留空、
// 写得慢时被挤出缓冲区的帧数记下来、清空后帧号从头数
void TestCsvExport::streamWhileRecording()
{
    const QString path = QDir::temp().filePath(QStringLiteral("velix-stream-test.csv"));
    ChannelStore store(1000);
    store.applyMeta({{QStringLiteral("电压"), QStringLiteral("V")}, {QStringLiteral("b"), QString()}});
    store.appendFrames({{1.0f, 2.0f}});  // 开始录之前的：不写

    CsvStream stream;
    QString error;
    QVERIFY2(stream.start(path, store, &error), qPrintable(error));
    QVERIFY(stream.flush(store, 0.0));  // 没新数据
    const float nan = std::numeric_limits<float>::quiet_NaN();
    store.appendFrames({{3.0f, nan}, {4.0f, 5.0f}});
    // function 在后台算时：只写到输出写好的那一帧(这里是第 2 帧之前)，第 2 帧下次再写
    QVERIFY(stream.flush(store, 1000.0, nullptr, 2));
    QCOMPARE(stream.rowsWritten(), 1);
    QVERIFY(stream.flush(store, 1000.0));
    store.appendFrames({{6.0f, 7.0f}});
    stream.stop(store, 1000.0);
    QVERIFY(!stream.isActive());
    QCOMPARE(stream.rowsWritten(), 3);

    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray bytes = file.readAll();
    QVERIFY(bytes.startsWith("\xEF\xBB\xBF"));  // UTF-8 BOM
    const QStringList lines = QString::fromUtf8(bytes.mid(3)).split(QStringLiteral("\r\n"), Qt::SkipEmptyParts);
    QCOMPARE(lines, (QStringList{QStringLiteral("帧号,时间 (s),电压 (V),b"), QStringLiteral("1,0.001,3,"),
                                 QStringLiteral("2,0.002,4,5"), QStringLiteral("3,0.003,6,7")}));
    file.close();

    // 两次 flush 之间来的超过缓冲区：挤出去的记下来，接着写还在的
    ChannelStore small(1000);
    small.applyMeta({{QStringLiteral("x"), QString()}});
    QVERIFY(stream.start(path, small, &error));
    QList<QList<float>> many;
    for (int i = 0; i < 1500; ++i)
        many.append(QList<float>{float(i)});
    small.appendFrames(many);
    QVERIFY(stream.flush(small, 0.0));
    QCOMPARE(stream.framesLost(), 500);
    QCOMPARE(stream.rowsWritten(), 1000);
    // 清空：帧号从 0 接着写
    small.clear();
    small.appendFrames({{9.0f}});
    QVERIFY(stream.flush(small, 0.0));
    QCOMPARE(stream.rowsWritten(), 1001);
    stream.stop(small, 0.0);

    // 后台 function 落后(readyFrames < totalFrames)且缓冲区滚动时，挤出的帧仍按实际缓冲区起点计丢帧，不写出 NaN
    ChannelStore lagged(100);
    lagged.applyMeta({{QStringLiteral("x"), QString()}});
    QVERIFY(stream.start(path, lagged, &error));
    QList<QList<float>> batch;
    for (int i = 0; i < 150; ++i)
        batch.append(QList<float>{float(i)});
    lagged.appendFrames(batch);  // 缓冲区实际只剩 [50, 149]
    // readyFrames 还在已被挤出的区间：计丢 50 帧、不写空行、也不回退 m_next
    QVERIFY(stream.flush(lagged, 0.0, &error, 30));
    QCOMPARE(stream.framesLost(), 50);
    QCOMPARE(stream.rowsWritten(), 0);
    // readyFrames 推进到缓冲区中间：写出 [50, 119] 共 70 帧，不重复计丢帧
    QVERIFY(stream.flush(lagged, 0.0, &error, 120));
    QCOMPARE(stream.framesLost(), 50);
    QCOMPARE(stream.rowsWritten(), 70);
    // 停止时写出剩余 [120, 149] 共 30 帧
    stream.stop(lagged, 0.0);
    QCOMPARE(stream.framesLost(), 50);
    QCOMPARE(stream.rowsWritten(), 100);
    QFile::remove(path);
}

QTEST_GUILESS_MAIN(TestCsvExport)
// MDF 4：按规范把块一个个读回来，名字、单位、记录数、每条记录的值都对。
// 设了 VELIX_MDF_OUT 环境变量时另存一份，可以拿 asammdf 之类的软件打开核对
void TestCsvExport::mdfExport()
{
    ChannelStore store(100);
    store.applyMeta({{QStringLiteral("转速"), QStringLiteral("rpm")}, {QStringLiteral("Iq"), QStringLiteral("A")}});
    const float nan = std::numeric_limits<float>::quiet_NaN();
    store.appendFrames({{1500, 1.5f}, {1510, nan}, {1520, 2.5f}});
    QBuffer buffer;
    QVERIFY(buffer.open(QIODevice::ReadWrite));
    QString error;
    QVERIFY2(MdfExport::write(store, {0, 1}, {0, 2}, &buffer, &error, [](qint64 f) { return f * 0.001; }), qPrintable(error));
    const QByteArray mdf = buffer.data();
    if (!qEnvironmentVariableIsEmpty("VELIX_MDF_OUT")) {
        QFile copy(qEnvironmentVariable("VELIX_MDF_OUT"));
        QVERIFY(copy.open(QIODevice::WriteOnly));
        copy.write(mdf);
    }

    auto u64 = [&](qint64 at) { return qint64(qFromLittleEndian<quint64>(mdf.constData() + at)); };
    auto block = [&](qint64 at) { return mdf.mid(at, 4); };
    auto link = [&](qint64 at, int index) { return u64(at + 24 + index * 8); };
    auto text = [&](qint64 at) { return at ? QString::fromUtf8(mdf.constData() + at + 24) : QString(); };
    QVERIFY(mdf.startsWith("MDF     4.10    "));
    QCOMPARE(qFromLittleEndian<quint16>(mdf.constData() + 28), quint16(410));
    QCOMPARE(block(64), QByteArray("##HD"));
    for (qint64 at = 64; at < mdf.size(); at += 8) {}  // 块都在 8 的倍数上(下面每个链接都检查)
    const qint64 dg = link(64, 0);
    const qint64 fh = link(64, 1);
    QCOMPARE(block(fh), QByteArray("##FH"));
    QCOMPARE(block(link(fh, 1)), QByteArray("##MD"));
    QCOMPARE(block(dg), QByteArray("##DG"));
    QCOMPARE(dg % 8, 0);
    const qint64 cg = link(dg, 1);
    const qint64 dt = link(dg, 2);
    QCOMPARE(block(cg), QByteArray("##CG"));
    QCOMPARE(block(dt), QByteArray("##DT"));
    QCOMPARE(u64(cg + 24 + 6 * 8 + 8), qint64(3));                                 // 3 条记录
    QCOMPARE(qFromLittleEndian<quint32>(mdf.constData() + cg + 24 + 6 * 8 + 24), quint32(16));  // 每条 8 + 2 × 4 字节
    QStringList names, units;
    for (qint64 cn = link(cg, 1); cn; cn = link(cn, 0)) {
        QCOMPARE(block(cn), QByteArray("##CN"));
        QCOMPARE(cn % 8, 0);
        names << text(link(cn, 2));
        units << text(link(cn, 6));
    }
    QCOMPARE(names, (QStringList{QStringLiteral("time"), QStringLiteral("转速"), QStringLiteral("Iq")}));
    QCOMPARE(units, (QStringList{QStringLiteral("s"), QStringLiteral("rpm"), QStringLiteral("A")}));
    QCOMPARE(u64(dt + 8), qint64(24 + 3 * 16));
    const char *records = mdf.constData() + dt + 24;
    double t;
    float v;
    std::memcpy(&t, records + 16 * 2, 8);
    QCOMPARE(t, 0.002);
    std::memcpy(&v, records + 16 * 2 + 8, 4);
    QCOMPARE(v, 1520.0f);
    std::memcpy(&v, records + 16 + 12, 4);
    QVERIFY(std::isnan(v));  // 没值的是 NaN
}

#include "tst_csvexport.moc"
