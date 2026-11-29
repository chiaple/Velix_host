// 主线程上几样容易拖慢界面的计算各花多少时间：function、规则(文字行和通道数值)、流程等待。
// 打印实测耗时(QINFO)，再按很宽的上限检查，防止以后改坏了慢上一个数量级。
// 典型负载：5000 帧/秒、8 个设备通道、3 个 function；设备每秒打印 200 行文字、配 10 条规则
#include <QElapsedTimer>
#include <QJsonObject>
#include <QtTest>

#include <cmath>

#include "automation/rule.h"
#include "data/channelstore.h"
#include "data/functionmanager.h"
#include "data/perfmonitor.h"
#include "data/scriptwatchdog.h"
#include "testfunctions.h"

class TestPerformance : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase() { ScriptWatchdog::setTimeoutMs(2000); }
    void functionsPerSecondOfData();
    void textRulesPerLine();
    void channelRulesPerFrame();
    void slowGenerateFunctionDoesNotFreeze();
    void busyTimeReported();
    void busyJudgeWaitsForWaveform();
};

static QList<QList<float>> makeFrames(int count, int channels, int offset = 0)
{
    QList<QList<float>> frames;
    frames.reserve(count);
    for (int i = 0; i < count; ++i) {
        QList<float> row;
        for (int c = 0; c < channels; ++c)
            row.append(float(std::sin((i + offset) * 0.01 + c)));
        frames.append(row);
    }
    return frames;
}

// 一秒的数据(5000 帧)交给 3 个 function 算要多久：超过几百毫秒，界面就会一顿一顿
void TestPerformance::functionsPerSecondOfData()
{
    ChannelStore store(200000);
    FunctionManager functions(&store);
    QList<ChannelMeta> meta;
    for (int c = 0; c < 8; ++c)
        meta.append({QStringLiteral("CH%1").arg(c), QStringLiteral("V")});
    store.applyMeta(meta);
    const auto follow = FunctionDefinition::RunMode::FollowInput;
    QVERIFY(addSingle(functions, "sum", "V", Qt::red,
                      "function tick(ctx) { return ctx.value('CH0') + ctx.value('CH1'); }", nullptr, follow));
    QVERIFY(addSingle(functions, "filter", "V", Qt::green,
                      "function tick(ctx) { var s = ctx.state; s.y = (s.y || 0) * 0.9 + ctx.value('CH2') * 0.1; return s.y; }",
                      nullptr, follow));
    QVERIFY(addSingle(functions, "power", "W", Qt::blue,
                      "function tick(ctx) { return ctx.value('CH3') * ctx.value('CH4'); }", nullptr, follow));
    functions.setInputTimestamp(0);

    // 先跑一小批让 JS 引擎热起来(第一次调用要编译)
    const QList<QList<float>> warm = makeFrames(100, 8);
    store.appendFrames(warm);
    functions.processFramesAt(warm, 0.02, 0);

    double seconds = 0.02;
    QElapsedTimer clock;
    clock.start();
    qint64 first = store.totalFrames();
    for (int batch = 0; batch < 50; ++batch) {  // 50 批 × 100 帧 = 1 秒的数据
        const QList<QList<float>> frames = makeFrames(100, 8, int(first));
        store.appendFrames(frames);
        seconds += 0.02;
        functions.processFramesAt(frames, seconds, first);
        first += frames.size();
    }
    const double ms = clock.nsecsElapsed() / 1e6;
    qInfo().noquote() << QStringLiteral("function：5000 帧 × 3 个 用了 %1 ms(主线程每秒占这么多)").arg(ms, 0, 'f', 1);
    QVERIFY(functions.functionError(0).isEmpty());
    QVERIFY2(ms < 2000, qPrintable(QString::number(ms)));
}

// 10 条文字规则(正则、关键字、按数值比较)，设备一秒打印 200 行
void TestPerformance::textRulesPerLine()
{
    QList<Automation::Rule> rules;
    for (int i = 0; i < 10; ++i) {
        QJsonObject extract = i % 2 == 0
            ? QJsonObject{{"mode", "regex"}, {"pattern", QStringLiteral("T%1=([0-9.]+)").arg(i)}}
            : QJsonObject{{"mode", "after_keyword"}, {"keyword", QStringLiteral("K%1").arg(i)}};
        const QJsonObject json{{"id", QStringLiteral("r%1").arg(i)}, {"name", QStringLiteral("r%1").arg(i)},
                               {"extract", extract}, {"condition", QJsonObject{{"op", ">"}, {"expected", 1e9}}},
                               {"trigger", QJsonObject{{"mode", "every"}}}, {"startFlow", "f"}};
        Automation::Rule rule;
        QString error;
        QVERIFY2(Automation::Rule::fromJson(json, rule, &error), qPrintable(error));
        rules.append(rule);
    }
    Automation::RuleEngine engine;
    engine.setRules(rules);
    QStringList lines;
    for (int i = 0; i < 2000; ++i)
        lines << QStringLiteral("T%1=%2 K%3 %4 status ok").arg(i % 10).arg(i * 0.5).arg(i % 10).arg(i);
    QElapsedTimer clock;
    clock.start();
    for (const QString &line : lines)
        engine.feedLine(line);
    const double ms = clock.nsecsElapsed() / 1e6 / 10;  // 2000 行 = 10 秒的量，折成每秒
    qInfo().noquote() << QStringLiteral("规则：10 条 × 每秒 200 行 用了 %1 ms/秒").arg(ms, 0, 'f', 2);
    QVERIFY2(ms < 200, qPrintable(QString::number(ms)));
}

// 5 条通道数值规则(温度 > 80 这种)，每秒 5000 帧
void TestPerformance::channelRulesPerFrame()
{
    QList<Automation::Rule> rules;
    for (int i = 0; i < 5; ++i) {
        const QJsonObject json{{"id", QStringLiteral("c%1").arg(i)}, {"name", QStringLiteral("c%1").arg(i)},
                               {"extract", QJsonObject{{"mode", "channel"}, {"channel", QStringLiteral("CH%1").arg(i)}}},
                               {"condition", QJsonObject{{"op", ">"}, {"expected", 1e9}}},
                               {"trigger", QJsonObject{{"mode", "every"}}}, {"startFlow", "f"}};
        Automation::Rule rule;
        QString error;
        QVERIFY2(Automation::Rule::fromJson(json, rule, &error), qPrintable(error));
        rules.append(rule);
    }
    Automation::RuleEngine engine;
    engine.setRules(rules);
    engine.setChannelReader([](const QString &, qint64 frame) -> std::optional<double> { return double(frame % 100); });
    QElapsedTimer clock;
    clock.start();
    for (int batch = 0; batch < 50; ++batch)
        engine.feedFrames(batch * 100, 100);
    const double ms = clock.nsecsElapsed() / 1e6;
    qInfo().noquote() << QStringLiteral("通道数值规则：5 条 × 5000 帧 用了 %1 ms/秒").arg(ms, 0, 'f', 2);
    QVERIFY2(ms < 500, qPrintable(QString::number(ms)));
}

// 「持续生成」的 function 脚本很慢(一次几毫秒)：没有设备数据时补一秒的帧要算好几秒，
// 这段时间又欠下更多要补的，以前程序就一直卡死在补帧里。现在每次补帧最多花 10 ms，剩下的跳过
void TestPerformance::slowGenerateFunctionDoesNotFreeze()
{
    QCOMPARE(FunctionManager::idleBudgetMs(), FunctionManager::kDefaultIdleBudgetMs);
    ChannelStore store(20000);
    FunctionManager functions(&store);
    QVERIFY(addSingle(functions, "slow", "", Qt::red,
                      "function tick(ctx) { var s = 0; for (var i = 0; i < 20000; i++) s += Math.sin(i); return s; }"));
    const double start = functions.currentTime();
    QElapsedTimer clock;
    clock.start();
    functions.advanceIdleTo(start + 1.0);  // 欠了一秒(1000 帧)
    const qint64 ms = clock.elapsed();
    qInfo().noquote() << QStringLiteral("慢脚本补一秒的帧：用了 %1 ms，补了 %2 帧").arg(ms).arg(store.totalFrames());
    QVERIFY2(ms < 500, qPrintable(QString::number(ms)));
    QVERIFY(store.totalFrames() > 0);
    QVERIFY(store.totalFrames() < 1000);
}

// 卡顿提示的来源：function 花的时间按名字记进 PerfMonitor
void TestPerformance::busyTimeReported()
{
    PerfMonitor::take();
    ChannelStore store(2000);
    FunctionManager functions(&store);
    store.applyMeta({{QStringLiteral("A"), QStringLiteral("V")}});
    QVERIFY(addSingle(functions, "滤波", "V", Qt::red, "function tick(ctx) { return ctx.value('A') * 2; }", nullptr,
                      FunctionDefinition::RunMode::FollowInput));
    const QList<QList<float>> frames = makeFrames(200, 1);
    store.appendFrames(frames);
    functions.processFramesAt(frames, 0.1, 0);
    QCOMPARE(store.valueAt(1, 10), frames.at(10).at(0) * 2);
    const QList<PerfMonitor::Usage> usage = PerfMonitor::take();
    QVERIFY(!usage.isEmpty());
    QCOMPARE(usage.first().kind, PerfMonitor::Kind::Function);
    QCOMPARE(usage.first().name, QStringLiteral("滤波"));
    QVERIFY(usage.first().ms > 0);
    QVERIFY(PerfMonitor::take().isEmpty());  // 取过就清零
}

// 卡顿提示：两个波形图画同一组通道(名字一样)各算各的；波形图要连着 3 秒都超过才提示
// (缩放、纵轴变化、切模式时整张重画一两秒不算)；function 超过马上提示
void TestPerformance::busyJudgeWaitsForWaveform()
{
    PerfMonitor::take();
    int a = 0, b = 0;  // 两个波形图(只用地址区分)
    PerfMonitor::add(PerfMonitor::Kind::Waveform, QStringLiteral("A、B、C"), 200'000'000, &a);
    PerfMonitor::add(PerfMonitor::Kind::Waveform, QStringLiteral("A、B、C"), 150'000'000, &b);
    QList<PerfMonitor::Usage> usage = PerfMonitor::take();
    QCOMPARE(usage.size(), 2);  // 没有合成 350 ms 一项
    QCOMPARE(usage.first().ms, 200.0);
    PerfMonitor::BusyJudge judge;
    QCOMPARE(judge.pick(usage, 1.0), -1);  // 各自都没到 300 ms

    // 同一个图中途改了名(通道改名)：还是一项，名字用最后的
    PerfMonitor::add(PerfMonitor::Kind::Waveform, QStringLiteral("A"), 100'000'000, &a);
    PerfMonitor::add(PerfMonitor::Kind::Waveform, QStringLiteral("A相电流"), 300'000'000, &a);
    usage = PerfMonitor::take();
    QCOMPARE(usage.size(), 1);
    QCOMPARE(usage.first().name, QStringLiteral("A相电流"));

    // 只忙一两秒(缩放、切模式)：不提示；连着第 3 秒才提示
    auto busySecond = [&] {
        PerfMonitor::add(PerfMonitor::Kind::Waveform, QStringLiteral("A、B、C"), 600'000'000, &a);
        return judge.pick(PerfMonitor::take(), 1.0);
    };
    QCOMPARE(busySecond(), -1);
    QCOMPARE(busySecond(), -1);
    QCOMPARE(judge.pick({}, 1.0), -1);  // 中间闲了一秒：重新数
    QCOMPARE(busySecond(), -1);
    QCOMPARE(busySecond(), -1);
    QCOMPARE(busySecond(), 0);

    // function 超过马上提示
    PerfMonitor::add(PerfMonitor::Kind::Function, QStringLiteral("滤波"), 400'000'000);
    PerfMonitor::BusyJudge fresh;
    QCOMPARE(fresh.pick(PerfMonitor::take(), 1.0), 0);
}

QTEST_GUILESS_MAIN(TestPerformance)
#include "tst_performance.moc"
