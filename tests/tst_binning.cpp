// 分格统计：每格平均、整段最小最大、空值跳过、数据多时隔着取、缓冲区没满时右边的格子空着
#include <QTest>

#include <cmath>
#include <limits>

#include "analysis/binning.h"

class TestBinning : public QObject
{
    Q_OBJECT
private slots:
    void rangeRevisionsTrackOnlyRelevantWrites();
    void envelopePreservesOrderAndSpikes();
    void envelopeKeepsGapsAndAlignment();
    void meansAndRange();
    void envelopeCacheMatchesRollingAndEdits();
    void skipsNaN();
    void partialWindow();
    void strided();
};

void TestBinning::rangeRevisionsTrackOnlyRelevantWrites()
{
    RingBuffer<float> buffer(1024);
    QVERIFY(buffer.rangeRevision(0, 1) == 0);
    for (int i = 0; i < 768; ++i) buffer.push(float(i));
    const auto first = buffer.rangeRevision(0, 256);
    const auto second = buffer.rangeRevision(256, 256);
    for (int i = 768; i < 896; ++i) buffer.push(float(i));
    QCOMPARE(buffer.rangeRevision(0, 256), first);
    buffer.setAt(42, -1);
    QVERIFY(buffer.rangeRevision(0, 256) > first);
    QCOMPARE(buffer.rangeRevision(256, 256), second);
    buffer.resizeKeepingNewest(2048);
    QCOMPARE(buffer.at(42), -1.0f);
    QVERIFY(buffer.rangeRevision(256, 256) > second); // 容量变化后物理布局变了。

    RingBuffer<float> wrapped(1024);
    for (int i = 0; i < 1536; ++i) wrapped.push(float(i));
    const auto retained = wrapped.rangeRevision(300, 50);
    for (int i = 1536; i < 1600; ++i) wrapped.push(float(i));
    QCOMPARE(wrapped.at(236), 812.0f);
    QCOMPARE(wrapped.rangeRevision(236, 50), retained); // 相同绝对帧，逻辑下标随新数据移动。
    // 跨过物理缓冲区尾部的区间，任一点被改写都必须使缓存失效。
    for (int index = 0; index < 500; ++index) {
        const auto before = wrapped.rangeRevision(200, 500);
        wrapped.setAt(200 + index, float(-index - 1));
        QVERIFY(wrapped.rangeRevision(200, 500) > before);
    }
    wrapped.resizeKeepingNewest(257);
    wrapped.push(7);
    QCOMPARE(wrapped.at(256), 7.0f);
    QVERIFY(wrapped.rangeRevision(0, 257) > 0);
    wrapped.clear();
    QCOMPARE(wrapped.rangeRevision(0, 100), quint64(0));
    wrapped.setCapacity(0);
    wrapped.push(1);
    QCOMPARE(wrapped.rangeRevision(0, 100), quint64(0));
}

static RingBuffer<float> ramp(int n)
{
    RingBuffer<float> buffer(n);
    for (int i = 0; i < n; ++i)
        buffer.push(float(i));
    return buffer;
}

void TestBinning::envelopePreservesOrderAndSpikes()
{
    std::vector<float> values{0, 0, 10, 0, -8, 0, 0, 2};
    const auto points = Binning::orderedEnvelope(values, 0, values.size(), 0, 8);
    QCOMPARE(points.size(), size_t(4));
    QCOMPARE(points[0].offset, 0);
    QCOMPARE(points[1].offset, 2); // 最大值出现在最小值之前，不能倒着连。
    QCOMPARE(points[2].offset, 4);
    QCOMPARE(points[3].offset, 7);
    for (const auto &point : points) QCOMPARE(point.value, values[size_t(point.offset)]);
    RingBuffer<float> descending(1000);
    for (int i = 0; i < 1000; ++i) descending.push(float(1000 - i));
    const auto ramp = Binning::orderedEnvelope(descending, 0, 1000, 0, 10);
    QVERIFY(ramp.size() <= 400);
    for (size_t i = 1; i < ramp.size(); ++i) {
        QVERIFY(ramp[i].offset > ramp[i - 1].offset);
        QVERIFY(ramp[i].value <= ramp[i - 1].value); // 单调下降输入不能制造向上的锯齿。
        QCOMPARE(ramp[i].value, descending.at(ramp[i].offset));
    }
}

void TestBinning::envelopeKeepsGapsAndAlignment()
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const std::vector<float> values{1, 2, nan, nan, 8, 9};
    const auto points = Binning::orderedEnvelope(values, 0, values.size(), 0, 20);
    QCOMPARE(points.size(), size_t(5));
    QVERIFY(std::isnan(points[2].value));
    QCOMPARE(points[3].offset, 4);
    RingBuffer<float> buffer(100);
    for (int i = 0; i < 150; ++i) buffer.push(float(i)); // 环形缓冲区已绕回。
    const auto first = Binning::orderedEnvelope(buffer, 0, 90, 50, 10);
    const auto shifted = Binning::orderedEnvelope(buffer, 10, 80, 60, 10);
    QCOMPARE(first.size(), shifted.size() + 2);
    for (size_t i = 0; i < shifted.size(); ++i) {
        QCOMPARE(first[i + 2].offset, shifted[i].offset + 10);
        QCOMPARE(first[i + 2].value, shifted[i].value);
    }
    QVERIFY(Binning::orderedEnvelope(buffer, -1, 10, 0, 2).empty());
    QVERIFY(Binning::orderedEnvelope(buffer, 0, 10, 0, 0).empty());
}

void TestBinning::envelopeCacheMatchesRollingAndEdits()
{
    RingBuffer<float> buffer(8192);
    Binning::EnvelopeCache cache;
    quint32 seed = 1;
    qint64 total = 0;
    auto append = [&](int n) {
        for (int i = 0; i < n; ++i, ++total) {
            seed = seed * 1664525u + 1013904223u;
            buffer.push(total % 197 < 15 ? NAN : float(int(seed >> 16) - 32768));
        }
    };
    append(10000);
    auto compare = [&](qsizetype first, qsizetype count, double width, qint64 origin) {
        const auto actual = cache.update(buffer, first, count, origin, width);
        const auto expected = Binning::orderedEnvelope(buffer, first, count, origin, width);
        QCOMPARE(actual.size(), expected.size());
        for (size_t i = 0; i < actual.size(); ++i) {
            QCOMPARE(actual[i].offset, expected[i].offset);
            if (std::isfinite(expected[i].value)) QCOMPARE(actual[i].value, expected[i].value);
            else QVERIFY(std::isnan(actual[i].value));
        }
    };
    for (double width : {1.0, 2.0, 7.13, 31.721, 4096.0}) {
        for (int step = 0; step < 30; ++step) {
            append(19);
            const qsizetype first = 300 + step;
            const auto origin = total - buffer.size() + first;
            compare(first, 7000, width, origin);
            const auto before = cache.recomputedSamples();
            compare(first, 7000, width, origin);
            QCOMPARE(cache.recomputedSamples(), before);
            if (step % 3 == 0) {
                buffer.setAt(first + 333, step % 2 ? NAN : 1e6f);
                compare(first, 7000, width, origin);
            }
        }
    }
    // 固定大小窗口小步滚动，旧采样无需重新扫描；首尾分组和发生写入的块仍然重算。
    compare(0, 7000, 31.721, total - buffer.size());
    const auto before = cache.recomputedSamples();
    compare(1, 7000, 31.721, total - buffer.size() + 1);
    QVERIFY(cache.recomputedSamples() - before < 100);
    buffer.resizeKeepingNewest(12000);
    compare(0, 7000, 31.721, total - buffer.size());
    buffer.clear();
    QVERIFY(cache.update(buffer, 0, 7000, 0, 32).empty());
    total = 0; append(7000);
    compare(0, 7000, 31.721, 0);
    compare(0, 7000, 31.721, 1000000000000LL);
}

void TestBinning::meansAndRange()
{
    const RingBuffer<float> buffer = ramp(100);
    const Binning::Result result = Binning::summarize(buffer, 0, 100, 4);
    QVERIFY(result.valid);
    QCOMPARE(result.means.size(), 4);
    QCOMPARE(result.means[0], 12.0f);  // 0 ~ 24
    QCOMPARE(result.means[3], 87.0f);  // 75 ~ 99
    QCOMPARE(result.minimum, 0.0f);
    QCOMPARE(result.maximum, 99.0f);
}

void TestBinning::skipsNaN()
{
    RingBuffer<float> buffer(4);
    buffer.push(1.0f);
    buffer.push(NAN);
    buffer.push(NAN);
    buffer.push(3.0f);
    const Binning::Result result = Binning::summarize(buffer, 0, 4, 2);
    QCOMPARE(result.means[0], 1.0f);
    QCOMPARE(result.means[1], 3.0f);

    RingBuffer<float> empty(4);
    empty.push(NAN);
    const Binning::Result none = Binning::summarize(empty, 0, 1, 3);
    QVERIFY(!none.valid);
    QVERIFY(std::isnan(none.means[0]));
}

void TestBinning::partialWindow()
{
    // 要看 100 帧，缓冲区只有 50 帧：前一半的格子有值，后一半空着
    const RingBuffer<float> buffer = ramp(50);
    const Binning::Result result = Binning::summarize(buffer, 0, 100, 4);
    QVERIFY(!std::isnan(result.means[0]) && !std::isnan(result.means[1]));
    QVERIFY(std::isnan(result.means[2]) && std::isnan(result.means[3]));
}

void TestBinning::strided()
{
    // 10 万帧最多看 1000 个点：平均值和范围大致对
    const RingBuffer<float> buffer = ramp(100000);
    const Binning::Result result = Binning::summarize(buffer, 0, 100000, 2, 1000);
    QVERIFY(std::abs(result.means[0] - 25000.0f) < 200.0f);
    QVERIFY(std::abs(result.means[1] - 75000.0f) < 200.0f);
    QCOMPARE(result.minimum, 0.0f);
    QVERIFY(result.maximum > 99800.0f);
}

QTEST_MAIN(TestBinning)
#include "tst_binning.moc"
