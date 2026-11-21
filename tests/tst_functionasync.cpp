// function 放到后台线程算(「function 最长延时」大于 0)：结果跟当场算一样、帧的先后不乱、
// 慢脚本不卡调用的线程、跟不上时跳帧、清数据时旧结果作废、补帧照常、变量照常读
#include <QElapsedTimer>
#include <QEventLoop>
#include <QTimer>
#include <QJsonObject>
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
    void everyFramesHoldsValue_data();
    void everyFramesHoldsValue();
    void everyMsUsesDataTime_data();
    void everyMsUsesDataTime();
    void paceSavedInJson();
    void disableKeepsStateAndSaves_data();
    void disableKeepsStateAndSaves();
    void lateOutputsMarkedForRedrawAndCsv();
    void finishPendingComputesEverything();
    void waitWithEventLoopLikeMainWindow();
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

// 跟随输入「每隔几帧算一次」：第 0、10、20 … 帧跑脚本，中间的帧输出沿用上一次的值。当场算、后台算一样
void TestFunctionAsync::everyFramesHoldsValue_data()
{
    QTest::addColumn<int>("delay");
    QTest::newRow("当场算") << 0;
    QTest::newRow("后台算") << 1000;
}

void TestFunctionAsync::everyFramesHoldsValue()
{
    QFETCH(int, delay);
    ChannelStore store(10000);
    store.applyMeta({{QStringLiteral("A"), QStringLiteral("V")}});
    FunctionManager functions(&store);
    functions.setMaxDelayMs(delay);
    FunctionDefinition def = singleFunction("count", "", Qt::red,
        "function tick(ctx) { ctx.state.n = (ctx.state.n || 0) + 1; return ctx.state.n * 1000 + ctx.value('A'); }", kFollow);
    def.everyFrames = 10;
    QVERIFY(functions.addFunction(def));
    QSignalSpy ready(&functions, &FunctionManager::framesReady);
    const QList<QList<float>> batch = frames(35, 0);  // A = 0 … 34
    store.appendFrames(batch);
    functions.processFramesAt(batch, 0.035, 0);
    QTRY_COMPARE_WITH_TIMEOUT(ready.size(), 1, 3000);
    QCOMPARE(store.valueAt(1, 0), 1000.0f);   // 第 0 帧算：第 1 次
    QCOMPARE(store.valueAt(1, 9), 1000.0f);   // 没算，沿用
    QCOMPARE(store.valueAt(1, 10), 2010.0f);  // 第 10 帧算：第 2 次，A = 10
    QCOMPARE(store.valueAt(1, 29), 3020.0f);
    QCOMPARE(store.valueAt(1, 34), 4030.0f);  // 一共只跑了 4 次
}

// 「每隔一段时间算一次」按数据的时间：1 秒的数据(1000 帧)每 100 ms 算一次，正好 10 次
void TestFunctionAsync::everyMsUsesDataTime_data()
{
    everyFramesHoldsValue_data();
}

void TestFunctionAsync::everyMsUsesDataTime()
{
    QFETCH(int, delay);
    ChannelStore store(10000);
    store.applyMeta({{QStringLiteral("A"), QStringLiteral("V")}});
    FunctionManager functions(&store);
    functions.setMaxDelayMs(delay);
    FunctionDefinition def = singleFunction("count", "", Qt::red,
        "function tick(ctx) { ctx.state.n = (ctx.state.n || 0) + 1; return ctx.state.n; }", kFollow);
    def.everyMs = 100;
    QVERIFY(functions.addFunction(def));
    QSignalSpy ready(&functions, &FunctionManager::framesReady);
    const QList<QList<float>> first = frames(1, 0);
    store.appendFrames(first);
    functions.processFramesAt(first, 1.0, 0);  // 第一批：定下时间起点
    for (int batch = 0; batch < 10; ++batch) {  // 再来 1 秒，每批 100 帧(100 ms)
        const QList<QList<float>> part = frames(100, 0);
        store.appendFrames(part);
        functions.processFramesAt(part, 1.0 + 0.1 * (batch + 1), 1 + qint64(batch) * 100);
    }
    QTRY_COMPARE_WITH_TIMEOUT(ready.size(), 11, 3000);
    QCOMPARE(store.valueAt(1, 0), 1.0f);
    QCOMPARE(store.valueAt(1, 1000), 11.0f);  // 起点 1 次 + 之后每 100 ms 1 次
    QCOMPARE(store.valueAt(1, 50), 1.0f);     // 第一个 100 ms 里沿用
}

// 存进布局再读出来不丢；老布局没有这两项就是每帧都算
void TestFunctionAsync::paceSavedInJson()
{
    FunctionDefinition def = singleFunction("x", "", Qt::red, "function tick(ctx) { return 1; }", kFollow);
    def.everyMs = 250;
    FunctionDefinition loaded;
    QVERIFY(FunctionDefinition::fromJson(def.toJson(), &loaded));
    QCOMPARE(loaded.everyMs, 250);
    QCOMPARE(loaded.everyFrames, 1);
    QJsonObject old = def.toJson();
    old.remove(QStringLiteral("everyMs"));
    old.remove(QStringLiteral("everyFrames"));
    QVERIFY(FunctionDefinition::fromJson(old, &loaded));
    QCOMPARE(loaded.everyMs, 0);
    QCOMPARE(loaded.everyFrames, 1);
}

void TestFunctionAsync::disableKeepsStateAndSaves_data()
{
    everyFramesHoldsValue_data();
}

// 停用：不再出新值，ctx.state 留着；再启用接着算(第 3 次，不是从 1 重来)；停用存进布局
void TestFunctionAsync::disableKeepsStateAndSaves()
{
    QFETCH(int, delay);
    ChannelStore store(10000);
    store.applyMeta({{QStringLiteral("A"), QStringLiteral("V")}});
    FunctionManager functions(&store);
    functions.setMaxDelayMs(delay);
    QVERIFY(functions.addFunction(singleFunction("count", "", Qt::red,
        "function tick(ctx) { ctx.state.n = (ctx.state.n || 0) + 1; return ctx.state.n; }", kFollow)));
    QSignalSpy ready(&functions, &FunctionManager::framesReady);
    QSignalSpy changed(&functions, &FunctionManager::definitionsChanged);
    auto feed = [&](qint64 first, int count) {
        const QList<QList<float>> batch = frames(count, 0);
        store.appendFrames(batch);
        functions.processFramesAt(batch, 0.001 * double(first + count), first);
    };
    feed(0, 2);
    QTRY_COMPARE_WITH_TIMEOUT(ready.size(), 1, 3000);
    functions.setFunctionEnabled(0, false);
    QVERIFY(!functions.functionEnabled(0));
    QCOMPARE(changed.size(), 1);
    QCOMPARE(functions.functions().at(0).toObject().value(QStringLiteral("enabled")).toBool(true), false);
    feed(2, 3);
    QTRY_COMPARE_WITH_TIMEOUT(ready.size(), 2, 3000);
    QVERIFY(std::isnan(store.valueAt(1, 3)));  // 停用期间没有值
    functions.setFunctionEnabled(0, true);
    feed(5, 1);
    QTRY_COMPARE_WITH_TIMEOUT(ready.size(), 3, 3000);
    QCOMPARE(store.valueAt(1, 1), 2.0f);
    QCOMPARE(store.valueAt(1, 5), 3.0f);
}

// 后台算的输出晚到：readyFrames 等输出写好了才往前走(录制 CSV 只写到这里)；写回去时 rewriteRevision 加一(波形据此重画)
void TestFunctionAsync::lateOutputsMarkedForRedrawAndCsv()
{
    ChannelStore store(10000);
    store.applyMeta({{QStringLiteral("A"), QStringLiteral("V")}});
    FunctionManager functions(&store);
    functions.setMaxDelayMs(1000);
    QVERIFY(addSingle(functions, "slow", "", Qt::red,
                      "function tick(ctx) { var t = Date.now(); while (Date.now() - t < 2) {} return 1; }", nullptr, kFollow));
    QSignalSpy ready(&functions, &FunctionManager::framesReady);
    const quint64 revision = store.rewriteRevision();
    const QList<QList<float>> batch = frames(20, 0);
    store.appendFrames(batch);
    functions.processFramesAt(batch, 0.1, 0);
    QCOMPARE(functions.readyFrames(), qint64(0));  // 还在后台算
    QCOMPARE(store.rewriteRevision(), revision);
    QVERIFY(ready.wait(3000));
    QCOMPARE(functions.readyFrames(), qint64(20));
    QVERIFY(store.rewriteRevision() > revision);

    // 当场算：写入紧跟着新帧，不算改写(暂停的图不用每批都重画)
    functions.setMaxDelayMs(0);
    const quint64 syncRevision = store.rewriteRevision();
    store.appendFrames(batch);
    functions.processFramesAt(batch, 0.2, 20);
    QCOMPARE(functions.readyFrames(), qint64(40));
    QCOMPARE(store.rewriteRevision(), syncRevision);
}

// 导出、停止录制前 finishPending：交给后台的都算完、写回来才返回，排队再久也不跳(平时会跳)
void TestFunctionAsync::finishPendingComputesEverything()
{
    ChannelStore store(10000);
    store.applyMeta({{QStringLiteral("A"), QStringLiteral("V")}});
    FunctionManager functions(&store);
    functions.setMaxDelayMs(20);
    QVERIFY(addSingle(functions, "slow", "", Qt::red,
                      "function tick(ctx) { var t = Date.now(); while (Date.now() - t < 2) {} return ctx.value('A') + 1; }",
                      nullptr, kFollow));
    QSignalSpy skipped(&functions, &FunctionManager::framesSkipped);
    for (int batch = 0; batch < 5; ++batch) {  // 5 批 × 20 帧 × 2 ms：后面几批排队远超 20 ms
        const QList<QList<float>> part = frames(20, float(batch * 20));
        store.appendFrames(part);
        functions.processFramesAt(part, 0.01 * (batch + 1), qint64(batch) * 20);
    }
    functions.finishPending();
    QCOMPARE(functions.readyFrames(), qint64(100));
    QCOMPARE(skipped.size(), 0);
    for (int frame = 0; frame < 100; ++frame)
        QCOMPARE(store.valueAt(1, frame), float(frame) + 1.0f);

    // 之后照常：跟不上还是跳
    for (int batch = 5; batch < 10; ++batch) {
        const QList<QList<float>> part = frames(20, float(batch * 20));
        store.appendFrames(part);
        functions.processFramesAt(part, 0.01 * (batch + 1), qint64(batch) * 20);
    }
    QTRY_VERIFY_WITH_TIMEOUT(functions.readyFrames() == 200, 3000);
    QVERIFY(!skipped.isEmpty());
}

// 主窗口带进度框地等(waitForFunctions)：记下现在交过去多少批，一边处理事件一边等交回来的追上；
// 等的期间不跳帧、进度帧数对得上；等的时候又来的新数据不用等
void TestFunctionAsync::waitWithEventLoopLikeMainWindow()
{
    ChannelStore store(10000);
    store.applyMeta({{QStringLiteral("A"), QStringLiteral("V")}});
    FunctionManager functions(&store);
    functions.setMaxDelayMs(20);
    QVERIFY(functions.computesInBackground());
    QVERIFY(addSingle(functions, "slow", "", Qt::red,
                      "function tick(ctx) { var t = Date.now(); while (Date.now() - t < 2) {} return ctx.value('A') + 1; }",
                      nullptr, kFollow));
    QSignalSpy skipped(&functions, &FunctionManager::framesSkipped);
    for (int batch = 0; batch < 5; ++batch) {
        const QList<QList<float>> part = frames(20, float(batch * 20));
        store.appendFrames(part);
        functions.processFramesAt(part, 0.01 * (batch + 1), qint64(batch) * 20);
    }
    const quint64 target = functions.postedJobs();
    QCOMPARE(target, quint64(5));
    const qint64 startFrames = functions.appliedFrames();
    QCOMPARE(functions.postedFrames() - startFrames, qint64(100));
    functions.setFinishing(true);
    QEventLoop loop;
    QList<qint64> progress;
    connect(&functions, &FunctionManager::resultApplied, &loop, [&] {
        progress.append(functions.appliedFrames() - startFrames);
        if (functions.appliedJobs() >= target)
            loop.quit();
    });
    // 等的时候设备又来了一批：不在要等的范围里
    QTimer::singleShot(10, &loop, [&] {
        const QList<QList<float>> part = frames(20, 100);
        store.appendFrames(part);
        functions.processFramesAt(part, 0.06, 100);
    });
    QTimer::singleShot(5000, &loop, &QEventLoop::quit);  // 保险
    loop.exec();
    functions.setFinishing(false);
    QVERIFY(functions.appliedJobs() >= target);
    QCOMPARE(skipped.size(), 0);
    QVERIFY(progress.size() >= 5);
    QCOMPARE(progress.at(4), qint64(100));  // 五批交回来正好 100 帧
    for (int frame = 0; frame < 100; ++frame)
        QCOMPARE(store.valueAt(1, frame), float(frame) + 1.0f);
}

QTEST_GUILESS_MAIN(TestFunctionAsync)
#include "tst_functionasync.moc"
