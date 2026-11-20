// function 放到后台线程算(「function 最长延时」大于 0)：结果跟当场算一样、帧的先后不乱、
// 慢脚本不卡调用的线程、跟不上时跳帧、清数据时旧结果作废、补帧照常、变量照常读
#include <QElapsedTimer>
#include <QSignalSpy>
#include <QtTest>

#include <cmath>

#include "data/channelstore.h"
#include "data/functionmanager.h"
#include "scripttimeout.h"
#include "testfunctions.h"

class TestFunctionAsync : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase() { relaxScriptTimeout(); }
    void sameResultsInOrder();
    void slowScriptDoesNotBlock();
    void skipsWhenBehind();
    void clearDiscardsPending();
    void idleFramesInBackground();
    void variablesAndSwitchingBack();
    void fileTimeWaitsAndNeverSkips();
};

static QList<QList<float>> frames(int count, float base)
{
    QList<QList<float>> list;
    for (int i = 0; i < count; ++i)
        list.append(QList<float>{base + float(i)});
    return list;
}

static const auto kFollow = FunctionDefinition::RunMode::FollowInput;

void TestFunctionAsync::sameResultsInOrder()
{
    ChannelStore store(10000);
    store.applyMeta({{QStringLiteral("A"), QStringLiteral("V")}});
    FunctionManager functions(&store);
    functions.setMaxDelayMs(1000);
    QVERIFY(addSingle(functions, "double", "V", Qt::red, "function tick(ctx) { return ctx.value('A') * 2; }",
                      nullptr, kFollow));
    QVERIFY(addSingle(functions, "sum", "V", Qt::blue,
                      "function tick(ctx) { ctx.state.s = (ctx.state.s || 0) + ctx.value('A'); return ctx.state.s; }",
                      nullptr, kFollow));
    QSignalSpy ready(&functions, &FunctionManager::framesReady);
    float expectedSum = 0;
    for (int batch = 0; batch < 20; ++batch) {
        const QList<QList<float>> batchFrames = frames(50, float(batch * 50));
        store.appendFrames(batchFrames);
        functions.processFramesAt(batchFrames, 0.01 * (batch + 1), qint64(batch) * 50);
        for (const auto &row : batchFrames)
            expectedSum += row.first();
    }
    QTRY_COMPARE_WITH_TIMEOUT(ready.size(), 20, 5000);
    for (int i = 0; i < ready.size(); ++i)
        QCOMPARE(ready.at(i).at(0).toLongLong(), qint64(i) * 50);  // 按帧的先后发
    QCOMPARE(store.valueAt(1, 999), 999.0f * 2);
    QCOMPARE(store.valueAt(2, 999), expectedSum);  // ctx.state 跨批照样累计
}

// 脚本一次 5 ms：主线程交出去马上返回，不等它算
void TestFunctionAsync::slowScriptDoesNotBlock()
{
    ChannelStore store(10000);
    store.applyMeta({{QStringLiteral("A"), QStringLiteral("V")}});
    FunctionManager functions(&store);
    functions.setMaxDelayMs(5000);
    QVERIFY(addSingle(functions, "slow", "", Qt::red,
                      "function tick(ctx) { var t = Date.now(); while (Date.now() - t < 5) {} return ctx.value('A'); }",
                      nullptr, kFollow));
    QSignalSpy ready(&functions, &FunctionManager::framesReady);
    const QList<QList<float>> batch = frames(40, 1);  // 40 × 5 ms = 200 ms 的活
    store.appendFrames(batch);
    QElapsedTimer clock;
    clock.start();
    functions.processFramesAt(batch, 0.1, 0);
    QVERIFY2(clock.elapsed() < 50, qPrintable(QString::number(clock.elapsed())));
    QCOMPARE(ready.size(), 0);  // 还没算完
    QVERIFY(ready.wait(5000));
    QCOMPARE(store.valueAt(1, 39), 40.0f);
}

// 后台跟不上(每帧 2 ms，每批 50 帧 = 100 ms 的活，最长延时 50 ms)：排太久的批跳过，不会越拖越远
void TestFunctionAsync::skipsWhenBehind()
{
    ChannelStore store(10000);
    store.applyMeta({{QStringLiteral("A"), QStringLiteral("V")}});
    FunctionManager functions(&store);
    functions.setMaxDelayMs(50);
    QVERIFY(addSingle(functions, "slow", "", Qt::red,
                      "function tick(ctx) { var t = Date.now(); while (Date.now() - t < 2) {} return ctx.value('A'); }",
                      nullptr, kFollow));
    QSignalSpy ready(&functions, &FunctionManager::framesReady);
    QSignalSpy skipped(&functions, &FunctionManager::framesSkipped);
    for (int batch = 0; batch < 10; ++batch) {
        const QList<QList<float>> batchFrames = frames(50, float(batch * 50));
        store.appendFrames(batchFrames);
        functions.processFramesAt(batchFrames, 0.01 * (batch + 1), qint64(batch) * 50);
    }
    QTRY_COMPARE_WITH_TIMEOUT(ready.size(), 10, 5000);  // 每批都发 framesReady(跳过的输出留空)
    QVERIFY(!skipped.isEmpty());
    int total = 0;
    for (const auto &args : skipped)
        total += args.at(1).toInt();
    QVERIFY(total > 0 && total < 500);
    // 写运行日志用的：哪一批(帧号)、等了多久、哪个 function
    const QList<QVariant> first = skipped.first();
    QVERIFY(first.at(0).toLongLong() >= 50 && first.at(0).toLongLong() % 50 == 0);
    QCOMPARE(first.at(1).toInt(), 50);
    QVERIFY(first.at(2).toInt() > 50);
    QCOMPARE(first.at(3).toStringList(), QStringList{QStringLiteral("slow")});
    QCOMPARE(store.valueAt(1, 0), 0.0f);  // 第一批算了
}

// 清数据(换数据源)时还在后台算的不要了：帧号从 0 重数，旧结果写回去会写错地方
void TestFunctionAsync::clearDiscardsPending()
{
    ChannelStore store(10000);
    store.applyMeta({{QStringLiteral("A"), QStringLiteral("V")}});
    FunctionManager functions(&store);
    functions.setMaxDelayMs(5000);
    QVERIFY(addSingle(functions, "slow", "", Qt::red,
                      "function tick(ctx) { var t = Date.now(); while (Date.now() - t < 3) {} return 7; }",
                      nullptr, kFollow));
    QSignalSpy ready(&functions, &FunctionManager::framesReady);
    const QList<QList<float>> batch = frames(20, 1);
    store.appendFrames(batch);
    functions.processFramesAt(batch, 0.1, 0);
    store.reset();
    functions.clear();
    QTest::qWait(300);
    QCOMPARE(ready.size(), 0);
    QCOMPARE(store.count(), 0);
}

// 持续生成的 function 没有设备数据时在后台补帧，算好了一帧帧加进数据中心。
// 定时器每 20 ms 叫一次，每次交 20 ms 的量；欠得多(界面卡过)时只补最新的一段，其余跳过
void TestFunctionAsync::idleFramesInBackground()
{
    ChannelStore store(10000);
    FunctionManager functions(&store);
    functions.setMaxDelayMs(1000);
    functions.setInputTimestamp(0);  // 关掉按墙上时间补帧的定时器，时间由测试自己给
    QVERIFY(addSingle(functions, "gen", "", Qt::red, "function tick(ctx) { return 5; } tick.sampleRate = 1000;"));
    QSignalSpy ready(&functions, &FunctionManager::framesReady);
    QSignalSpy skipped(&functions, &FunctionManager::framesSkipped);
    double time = functions.currentTime();
    for (int tick = 0; tick < 10; ++tick) {  // 10 次 × 20 ms = 200 帧
        time += 0.02;
        functions.advanceIdleTo(time);
        QTRY_VERIFY_WITH_TIMEOUT(store.totalFrames() >= (tick + 1) * 20 - 1, 3000);
    }
    QVERIFY(store.totalFrames() >= 199);
    QCOMPARE(store.valueAt(0, store.totalFrames() - 1), 5.0f);
    QCOMPARE(ready.size(), int(store.totalFrames()));
    QCOMPARE(skipped.size(), 0);  // 跟得上：一帧不跳

    const qint64 before = store.totalFrames();
    functions.advanceIdleTo(time + 1.0);  // 欠了一秒(1000 帧)：只补 20 帧，其余跳过
    QTRY_VERIFY_WITH_TIMEOUT(store.totalFrames() > before, 3000);
    QCOMPARE(store.totalFrames() - before, qint64(20));
    QCOMPARE(skipped.size(), 1);
    QCOMPARE(skipped.first().at(0).toLongLong(), qint64(-1));  // 补的帧还没有帧号
    QCOMPARE(skipped.first().at(1).toInt(), 980);
    QCOMPARE(skipped.first().at(3).toStringList(), QStringList{QStringLiteral("gen")});
}

void TestFunctionAsync::variablesAndSwitchingBack()
{
    ChannelStore store(10000);
    store.applyMeta({{QStringLiteral("A"), QStringLiteral("V")}});
    FunctionManager functions(&store);
    FunctionVariables vars{{QStringLiteral("K"), QStringLiteral("3")}};
    functions.setVariableSource([&vars] { return vars; });
    QVERIFY(addSingle(functions, "scaled", "", Qt::red, "function tick(ctx) { return ctx.value('A') * ctx.var('K'); }",
                      nullptr, kFollow));
    functions.setMaxDelayMs(1000);  // 当场算 → 后台算：脚本挪到后台线程重新编译
    QSignalSpy ready(&functions, &FunctionManager::framesReady);
    QList<QList<float>> batch = frames(1, 2);
    store.appendFrames(batch);
    functions.processFramesAt(batch, 0.1, 0);
    QVERIFY(ready.wait(3000));
    QCOMPARE(store.valueAt(1, 0), 6.0f);

    functions.setMaxDelayMs(0);  // 回到当场算：马上就有结果
    vars.insert(QStringLiteral("K"), QStringLiteral("10"));
    store.appendFrames(batch);
    functions.processFramesAt(batch, 0.2, 1);
    QCOMPARE(store.valueAt(1, 1), 20.0f);
    QVERIFY(functions.functionError(0).isEmpty());
}

// 按文件时间算(打开 CSV、回放录制)：后台算，但这边等它算完，一帧不跳，结果马上能用
void TestFunctionAsync::fileTimeWaitsAndNeverSkips()
{
    ChannelStore store(10000);
    store.applyMeta({{QStringLiteral("A"), QStringLiteral("V")}});
    FunctionManager functions(&store);
    functions.setMaxDelayMs(50);
    functions.setInputTimestamp(0);
    QVERIFY(addSingle(functions, "slow", "", Qt::red,
                      "function tick(ctx) { var t = Date.now(); while (Date.now() - t < 2) {} return ctx.value('A') + 1; }",
                      nullptr, kFollow));
    QSignalSpy ready(&functions, &FunctionManager::framesReady);
    QSignalSpy skipped(&functions, &FunctionManager::framesSkipped);
    for (int batch = 0; batch < 3; ++batch) {  // 每批 50 × 2 ms = 100 ms，比最长延时还长
        const QList<QList<float>> batchFrames = frames(50, float(batch * 50));
        store.appendFrames(batchFrames);
        functions.processFramesAt(batchFrames, 0.01 * (batch + 1), qint64(batch) * 50);
        QCOMPARE(ready.size(), batch + 1);  // 返回时已经算好
    }
    QCOMPARE(skipped.size(), 0);
    QCOMPARE(store.valueAt(1, 149), 150.0f);
}

QTEST_GUILESS_MAIN(TestFunctionAsync)
#include "tst_functionasync.moc"
