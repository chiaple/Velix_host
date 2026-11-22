// J-Link RTT 数据源：用假的调试器测连接、找控制块、读写、出错。真的 J-Link 库只测「找不到 / 加载不了」
#include <QMutex>
#include <QSignalSpy>
#include <QTest>

#include <QtEndian>

#include <cstring>

#include "comm/elfsymbols.h"
#include "comm/memorysource.h"
#include "comm/rttsource.h"
#include "comm/streamdecoder.h"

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

// 假调试器读内存：0x20000000 起 256 字节的「RAM」，别的地址读不到
class FakeMemory : public RttBackend
{
public:
    explicit FakeMemory(QByteArray *ram, QMutex *mutex, int *reads) : m_ram(ram), m_mutex(mutex), m_reads(reads) {}
    bool start(const RttConfig &config, QString *) override { return !config.startRtt; }
    int upBufferCount() override { return -1; }
    int read(int, char *, int) override { return -1; }
    int write(int, const char *, int) override { return -1; }
    void stop() override {}
    int readMemory(quint32 address, char *buffer, int size) override
    {
        QMutexLocker lock(m_mutex);
        ++*m_reads;
        const qint64 offset = qint64(address) - 0x20000000;
        if (offset < 0 || offset + size > m_ram->size())
            return -1;
        memcpy(buffer, m_ram->constData() + offset, size_t(size));
        return size;
    }

private:
    QByteArray *m_ram;
    QMutex *m_mutex;
    int *m_reads;
};

// 拼一个最小的 32 位 ELF：.bss、.symtab、.strtab、.shstrtab 四节
QByteArray makeElf()
{
    auto u16 = [](QByteArray &b, quint16 v) { char r[2]; qToLittleEndian(v, r); b.append(r, 2); };
    auto u32 = [](QByteArray &b, quint32 v) { char r[4]; qToLittleEndian(v, r); b.append(r, 4); };
    const QByteArray strtab = QByteArray("\0speed\0func\0ext\0zero\0counter\0", 33);
    const QByteArray shstrtab = QByteArray("\0.bss\0.symtab\0.strtab\0.shstrtab\0", 34);
    QByteArray symtab(16, '\0');  // 第 0 项是空的
    auto symbol = [&](quint32 name, quint32 value, quint32 size, quint8 info, quint16 section) {
        u32(symtab, name); u32(symtab, value); u32(symtab, size);
        symtab.append(char(info)); symtab.append('\0'); u16(symtab, section);
    };
    symbol(1, 0x20000010, 4, 0x11, 1);   // speed：全局 OBJECT
    symbol(7, 0x08000101, 20, 0x12, 1);  // func：函数，不要
    symbol(12, 0, 4, 0x11, 0);           // ext：未定义，不要
    symbol(16, 0x20000020, 0, 0x11, 1);  // zero：没大小，不要
    symbol(21, 0x20000014, 2, 0x01, 1);  // counter：局部(static)OBJECT
    QByteArray body;
    const quint32 symtabOffset = 52, strtabOffset = symtabOffset + quint32(symtab.size());
    const quint32 shstrOffset = strtabOffset + quint32(strtab.size());
    const quint32 sectionOffset = shstrOffset + quint32(shstrtab.size());
    QByteArray elf("\x7f" "ELF\x01\x01\x01", 7);
    elf.append(QByteArray(9, '\0'));
    u16(elf, 2); u16(elf, 40); u32(elf, 1); u32(elf, 0); u32(elf, 0); u32(elf, sectionOffset); u32(elf, 0);
    u16(elf, 52); u16(elf, 0); u16(elf, 0); u16(elf, 40); u16(elf, 5); u16(elf, 4);
    elf += symtab + strtab + shstrtab;
    auto section = [&](quint32 name, quint32 type, quint32 offset, quint32 size, quint32 link, quint32 entsize) {
        u32(elf, name); u32(elf, type); u32(elf, 0); u32(elf, 0); u32(elf, offset); u32(elf, size);
        u32(elf, link); u32(elf, 0); u32(elf, 4); u32(elf, entsize);
    };
    section(0, 0, 0, 0, 0, 0);
    section(1, 8, 0, 0x100, 0, 0);                                   // .bss(NOBITS)
    section(6, 2, symtabOffset, quint32(symtab.size()), 3, 16);      // .symtab，字符串在第 3 节
    section(14, 3, strtabOffset, quint32(strtab.size()), 0, 0);      // .strtab
    section(22, 3, shstrOffset, quint32(shstrtab.size()), 0, 0);     // .shstrtab
    return elf;
}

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
    void elfSymbols();
    void memoryVariables();
    void memorySourceSamples();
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
void TestRtt::elfSymbols()
{
    QList<ElfSymbols::Symbol> symbols;
    QString error;
    QVERIFY2(ElfSymbols::parse(makeElf(), &symbols, &error), qPrintable(error));
    // 只要有大小、定义了的数据对象，按名字排
    QCOMPARE(symbols.size(), 2);
    QCOMPARE(symbols.at(0).name, QStringLiteral("counter"));
    QCOMPARE(symbols.at(0).address, quint64(0x20000014));
    QCOMPARE(symbols.at(0).size, quint64(2));
    QCOMPARE(symbols.at(1).name, QStringLiteral("speed"));
    QCOMPARE(symbols.at(1).address, quint64(0x20000010));

    QVERIFY(!ElfSymbols::parse(QByteArray(":10000000"), &symbols, &error));  // .hex 不行
    QVERIFY(!error.isEmpty());
    QByteArray stripped = makeElf();
    stripped[52 + 6 * 16 + 33 + 34 + 2 * 40 + 4] = 1;  // 把 .symtab 改成普通的节：没有符号表
    QVERIFY(!ElfSymbols::parse(stripped, &symbols, &error));
    QVERIFY(error.contains(QStringLiteral("strip")));
    QVERIFY(!ElfSymbols::parse(makeElf().left(60), &symbols, &error));  // 截断的
}

void TestRtt::memoryVariables()
{
    MemoryVariable v;
    const char f[4] = {0, 0, char(0xC0), 0x3F};  // 1.5f
    v.type = MemoryVariable::Type::F32;
    QCOMPARE(v.decode(f), 1.5);
    const char i16[2] = {char(0xF9), char(0xFF)};  // -7
    v.type = MemoryVariable::Type::I16;
    v.scale = 0.5;
    QCOMPARE(v.decode(i16), -3.5);
    v.type = MemoryVariable::Type::U16;
    v.scale = 1.0;
    QCOMPARE(v.decode(i16), 65529.0);
    QCOMPARE(MemoryVariable::typeForSize(1), MemoryVariable::Type::U8);
    QCOMPARE(MemoryVariable::typeForSize(4), MemoryVariable::Type::F32);

    // 挨得近的合成一次读；隔得远的分开
    MemoryConfig config;
    config.variables = {{QStringLiteral("a"), 0x20000010, MemoryVariable::Type::F32, 1.0, {}},
                        {QStringLiteral("far"), 0x20001000, MemoryVariable::Type::U8, 1.0, {}},
                        {QStringLiteral("b"), 0x20000020, MemoryVariable::Type::I16, 1.0, QStringLiteral("rpm")}};
    const QList<MemoryConfig::Block> blocks = config.blocks();
    QCOMPARE(blocks.size(), 2);
    QCOMPARE(blocks.at(0).address, quint32(0x20000010));
    QCOMPARE(blocks.at(0).size, 0x12);
    QCOMPARE(blocks.at(0).variables, (QList<int>{0, 2}));
    QCOMPARE(blocks.at(1).variables, (QList<int>{1}));

    config.link.device = QStringLiteral("STM32F407VG");
    config.elfPath = QStringLiteral("/tmp/app.elf");
    config.intervalMs = 5;
    const MemoryConfig back = MemoryConfig::fromJson(config.toJson());
    QCOMPARE(back.link.device, config.link.device);
    QVERIFY(!back.link.startRtt);
    QCOMPARE(back.elfPath, config.elfPath);
    QCOMPARE(back.intervalMs, 5);
    QCOMPARE(back.variables.size(), 3);
    QCOMPARE(back.variables.at(2).address, quint32(0x20000020));
    QCOMPARE(back.variables.at(2).type, MemoryVariable::Type::I16);
    QCOMPARE(back.variables.at(2).unit, QStringLiteral("rpm"));
}

void TestRtt::memorySourceSamples()
{
    QByteArray ram(256, '\0');
    QMutex mutex;
    int reads = 0;
    const float speed = 1.5f;
    memcpy(ram.data() + 0x10, &speed, 4);
    ram[0x14] = char(0xF9);
    ram[0x15] = char(0xFF);  // int16 −7

    MemorySource source;
    source.setBackendFactory([&] { return std::make_unique<FakeMemory>(&ram, &mutex, &reads); });
    StreamDecoder decoder;
    connect(&source, &DataSource::bytesReceived, &decoder, &StreamDecoder::feed);
    QSignalSpy channels(&decoder, &StreamDecoder::channelInfoReceived);
    QSignalSpy frames(&decoder, &StreamDecoder::framesDecoded);
    QSignalSpy opened(&source, &DataSource::opened);
    MemoryConfig config;
    config.link.device = QStringLiteral("Cortex-M4");
    config.intervalMs = 5;
    config.variables = {{QStringLiteral("speed"), 0x20000010, MemoryVariable::Type::F32, 1.0, QStringLiteral("rpm")},
                        {QStringLiteral("count"), 0x20000014, MemoryVariable::Type::I16, 1.0, {}}};
    source.open(config);
    QTRY_COMPARE(opened.size(), 1);
    QTRY_VERIFY(frames.size() >= 2);
    QCOMPARE(channels.size(), 1);
    const auto names = channels.first().first().value<QList<ChannelMeta>>();
    QCOMPARE(names.size(), 3);  // 两个变量 + 采样时间
    QCOMPARE(names.at(0).name, QStringLiteral("speed"));
    QCOMPARE(names.at(0).unit, QStringLiteral("rpm"));
    const auto first = frames.first().first().value<QList<QList<float>>>();
    QCOMPARE(first.first().size(), 3);
    QCOMPARE(first.first().at(0), 1.5f);
    QCOMPARE(first.first().at(1), -7.0f);
    {
        QMutexLocker lock(&mutex);
        QVERIFY(reads >= 2);  // 两个变量挨着：每轮只读一次
    }
    // 写不了
    QCOMPARE(source.write("x"), qint64(-1));

    // 地址读不到(不在 RAM 里)：连着失败几次就断开、说明原因
    source.close();
    QSignalSpy failed(&source, &DataSource::errorOccurred);
    config.variables = {{QStringLiteral("bad"), 0x30000000, MemoryVariable::Type::U8, 1.0, {}}};
    source.open(config);
    QTRY_COMPARE(failed.size(), 1);
    QVERIFY(!source.isOpen());
}

#include "tst_rtt.moc"
