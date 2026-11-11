// 分格统计：每格平均、整段最小最大、空值跳过、数据多时隔着取、缓冲区没满时右边的格子空着
#include <QTest>

#include <cmath>

#include "analysis/binning.h"

class TestBinning : public QObject
{
    Q_OBJECT
private slots:
    void meansAndRange();
    void skipsNaN();
    void partialWindow();
    void strided();
};

static RingBuffer<float> ramp(int n)
{
    RingBuffer<float> buffer(n);
    for (int i = 0; i < n; ++i)
        buffer.push(float(i));
    return buffer;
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
