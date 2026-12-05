#include <QElapsedTimer>
#include <QJsonArray>
#include <QtTest>

#include <cmath>

#include "data/functiongraph.h"
#include "data/functionscript.h"
#include "data/pluginregistry.h"

namespace {

// 测试用的信号处理插件：输出 [a + b, a - b]，参数 gain 乘在结果上
class SumDiffProcessor : public VelixProcessor
{
public:
    explicit SumDiffProcessor(double gain) : m_gain(gain) {}
    QList<double> process(const QList<double> &inputs) override
    {
        const double a = inputs.value(0), b = inputs.value(1);
        return {(a + b) * m_gain, (a - b) * m_gain};
    }

private:
    double m_gain;
};

class SumDiffPlugin : public VelixProcessorPlugin
{
public:
    QString type() const override { return QStringLiteral("sumdiff"); }
    QString name() const override { return QStringLiteral("和差"); }
    VelixProcessor *create(const QJsonObject &params) const override
    {
        return new SumDiffProcessor(params.value(QStringLiteral("gain")).toDouble(1.0));
    }
};

QJsonObject step(const QString &op, const QString &value = {}, const QString &value2 = {})
{
    return {{QStringLiteral("op"), op}, {QStringLiteral("value"), value}, {QStringLiteral("value2"), value2}};
}

QJsonObject channelGraph(const QString &channel, const QJsonArray &steps = {})
{
    return {{QStringLiteral("source"), QStringLiteral("channel")}, {QStringLiteral("channel"), channel},
            {QStringLiteral("steps"), steps}};
}

QJsonObject constantGraph(double value, const QJsonArray &steps = {})
{
    return {{QStringLiteral("source"), QStringLiteral("constant")}, {QStringLiteral("constant"), value},
            {QStringLiteral("steps"), steps}};
}

// 编译图形，用给的通道值算一帧
double eval1(const QJsonObject &graph, const QHash<QString, double> &inputs = {}, double time = 0.0,
             const FunctionVariables *variables = nullptr)
{
    FunctionGraph program;
    QString error;
    if (!program.compile(graph, &error)) {
        qWarning().noquote() << error;
        return std::nan("");
    }
    QHash<QString, int> columns;
    QList<float> row;
    for (auto it = inputs.cbegin(); it != inputs.cend(); ++it) {
        columns.insert(it.key(), int(row.size()));
        row.append(float(it.value()));
    }
    return program.evaluate(columns, row.constData(), int(row.size()), time, 1000.0, variables);
}

// 一路输入 x，逐帧算，返回每帧输出
QList<double> run(const QJsonObject &graph, const QList<double> &xs, double rate = 1000.0)
{
    FunctionGraph program;
    QString error;
    if (!program.compile(graph, &error)) {
        qWarning().noquote() << error;
        return {};
    }
    const QHash<QString, int> columns{{QStringLiteral("x"), 0}};
    QList<double> out;
    for (int i = 0; i < xs.size(); ++i) {
        const float x = float(xs.at(i));
        out.append(program.evaluate(columns, &x, 1, i / rate, rate, nullptr));
    }
    return out;
}

QString compileError(const QJsonObject &graph)
{
    FunctionGraph program;
    QString error;
    program.compile(graph, &error);
    return error;
}

}  // namespace

class TestFunctionGraph : public QObject
{
    Q_OBJECT

private slots:
    void arithmetic();
    void sources();
    void operandsAndVariables();
    void condition();
    void filters();
    void windows();
    void spectrum();
    void errors();
    void everyOperationCompiles();
    void processorPlugin();
    void definitionsMigrate();
    void speed();
};

void TestFunctionGraph::arithmetic()
{
    QCOMPARE(eval1(constantGraph(2, {step("+", "3"), step("*", "4"), step("-", "1"), step("/", "2")})), 9.5);
    QCOMPARE(eval1(constantGraph(3, {step("pow", "2"), step("sqrt")})), 3.0);
    QCOMPARE(eval1(constantGraph(-2.6, {step("abs"), step("round")})), 3.0);
    QCOMPARE(eval1(constantGraph(2.5, {step("round")})), 3.0);  // 跟以前一样：floor(x + 0.5)
    QCOMPARE(eval1(constantGraph(-2.5, {step("floor")})), -3.0);
    QCOMPARE(eval1(constantGraph(-2.5, {step("ceil")})), -2.0);
    QCOMPARE(eval1(constantGraph(3, {step("square")})), 9.0);
    QCOMPARE(eval1(constantGraph(12, {step("clamp", "0", "10")})), 10.0);
    QCOMPARE(eval1(constantGraph(-5, {step("clamp", "0", "10")})), 0.0);
    QCOMPARE(eval1(constantGraph(5, {step("min", "3")})), 3.0);
    QCOMPARE(eval1(constantGraph(5, {step("max", "7")})), 7.0);
}

void TestFunctionGraph::sources()
{
    const QJsonObject sine{{"source", "sine"}, {"amplitude", 2.0}, {"frequency", 1.0}, {"phase", 0.0}};
    QVERIFY(std::abs(eval1(sine, {}, 0.25) - 2.0) < 1e-9);
    const QJsonObject square{{"source", "square"}, {"amplitude", 1.0}, {"frequency", 1.0}, {"phase", 0.0}};
    QCOMPARE(eval1(square, {}, 0.25), 1.0);
    QCOMPARE(eval1(square, {}, 0.75), -1.0);
    const QJsonObject triangle{{"source", "triangle"}, {"amplitude", 1.0}, {"frequency", 1.0}, {"phase", 0.0}};
    QVERIFY(std::abs(eval1(triangle, {}, 0.25) - 1.0) < 1e-9);
    QCOMPARE(eval1(QJsonObject{{"source", "time"}}, {}, 1.5), 1.5);
    const double n = eval1(QJsonObject{{"source", "noise"}, {"amplitude", 3.0}});
    QVERIFY(n >= -3.0 && n <= 3.0);
    QCOMPARE(eval1(channelGraph("Ia", {step("*", "2")}), {{"Ia", 1.5}}), 3.0);
    QCOMPARE(eval1(channelGraph("母线 电压"), {{"母线 电压", 24.0}}), 24.0);
    QCOMPARE(eval1(channelGraph("没有的通道", {step("+", "1")})), 1.0);  // 没有的通道取 0
    QCOMPARE(eval1(channelGraph(QString(), {step("+", "1")})), 1.0);     // 还没选通道：0
}

void TestFunctionGraph::operandsAndVariables()
{
    // 步骤的值可以是另一个通道：功率 = U × I
    QCOMPARE(eval1(channelGraph("U", {step("*", "I")}), {{"U", 24.0}, {"I", 2.0}}), 48.0);
    // 纯数字的通道名(Modbus 地址)：信号源里的一定是通道；步骤里写成 [40001]，不写方括号是常数
    QCOMPARE(eval1(channelGraph("40001", {step("+", "[40002]")}), {{"40001", 3.0}, {"40002", 4.0}}), 7.0);
    QCOMPARE(eval1(channelGraph("40001", {step("+", "40002")}), {{"40001", 3.0}, {"40002", 4.0}}), 40005.0);
    // ${变量}：读自动化变量；不是数时没有值
    FunctionVariables vars{{QStringLiteral("增益"), QStringLiteral("3")}, {QStringLiteral("名称"), QStringLiteral("电机")}};
    QCOMPARE(eval1(channelGraph("x", {step("*", "${增益}")}), {{"x", 2.0}}, 0.0, &vars), 6.0);
    QVERIFY(std::isnan(eval1(channelGraph("x", {step("*", "${名称}")}), {{"x", 2.0}}, 0.0, &vars)));
    QVERIFY(std::isnan(eval1(channelGraph("x", {step("*", "${没有}")}), {{"x", 2.0}}, 0.0, &vars)));

    // 变量改了：下一帧用新值
    FunctionGraph program;
    QVERIFY(program.compile(channelGraph("x", {step("*", "${增益}")})));
    const QHash<QString, int> columns{{QStringLiteral("x"), 0}};
    const float x = 2.0f;
    QCOMPARE(program.evaluate(columns, &x, 1, 0, 1000, &vars), 6.0);
    vars.insert(QStringLiteral("增益"), QStringLiteral("10"));
    QCOMPARE(program.evaluate(columns, &x, 1, 0, 1000, &vars), 20.0);
    QCOMPARE(program.referencedChannels(), QStringList{QStringLiteral("x")});

    // 同一个通道表改了内容：重新查
    QHash<QString, int> table{{QStringLiteral("a"), 0}, {QStringLiteral("b"), 1}};
    FunctionGraph rebind;
    QVERIFY(rebind.compile(channelGraph("b", {step("*", "10")})));
    const float row[2] = {1.0f, 2.0f};
    QCOMPARE(rebind.evaluate(table, row, 2, 0, 1000, nullptr), 20.0);
    table.insert(QStringLiteral("b"), 0);
    QCOMPARE(rebind.evaluate(table, row, 2, 0, 1000, nullptr), 10.0);
}

void TestFunctionGraph::condition()
{
    QJsonObject graph = channelGraph("x");
    graph.insert("condition", QJsonObject{{"enabled", true}, {"op", ">"}, {"value", "${阈值}"}, {"true", "1"}, {"false", "y"}});
    const FunctionVariables vars{{QStringLiteral("阈值"), QStringLiteral("3")}};
    QCOMPARE(eval1(graph, {{"x", 5.0}, {"y", 9.0}}, 0, &vars), 1.0);
    QCOMPARE(eval1(graph, {{"x", 2.0}, {"y", 9.0}}, 0, &vars), 9.0);
    graph.insert("condition", QJsonObject{{"enabled", false}, {"op", ">"}, {"value", "0"}, {"true", "1"}, {"false", "0"}});
    QCOMPARE(eval1(graph, {{"x", 5.0}}), 5.0);
}

void TestFunctionGraph::filters()
{
    QList<double> ones(2000, 1.0);
    ones[0] = 0.0;
    // 低通 10 Hz、1 kHz 采样：两秒后收敛到 1
    QVERIFY(std::abs(run(channelGraph("x", {step("lowPassHz", "10")}), ones).last() - 1.0) < 1e-6);
    // 高通：直流最后归零
    QVERIFY(std::abs(run(channelGraph("x", {step("highPassHz", "10")}), ones).last()) < 1e-6);
    // 微分：斜率 1/秒的斜坡
    QList<double> ramp;
    for (int i = 0; i < 100; ++i)
        ramp.append(i / 1000.0);
    QVERIFY(std::abs(run(channelGraph("x", {step("derivative")}), ramp).last() - 1.0) < 1e-3);  // 输入按 float 存，有舍入
    // 积分：1 积 0.999 秒
    QVERIFY(std::abs(run(channelGraph("x", {step("integral")}), QList<double>(1000, 1.0)).last() - 0.999) < 1e-9);
    // 累加：常数 1 每帧加一，就是计数
    QCOMPARE(run(constantGraph(1, {step("accumulate")}), QList<double>(5, 0.0)).last(), 5.0);
    // 卡尔曼收敛
    QVERIFY(std::abs(run(channelGraph("x", {step("kalman", "0.0001", "1")}), QList<double>(500, 3.0)).last() - 3.0) < 1e-6);
    // 按系数平滑(以前的「一阶低通 / 高通」)
    const QList<double> smooth = run(channelGraph("x", {step("lowPass", "0.5")}), {0, 2, 2});
    QCOMPARE(smooth, (QList<double>{0, 1, 1.5}));
    const QList<double> smoothHigh = run(channelGraph("x", {step("highPass", "0.5")}), {0, 2, 2});
    QCOMPARE(smoothHigh, (QList<double>{0, 1, 0.5}));
    // 没有值的帧不进状态，输出沿用
    const QList<double> withGap = run(channelGraph("x", {step("lowPass", "0.5")}), {0, 2, std::nan(""), 2});
    QCOMPARE(withGap.at(2), 1.0);
    QCOMPARE(withGap.at(3), 1.5);
}

void TestFunctionGraph::windows()
{
    const QList<double> xs{1, 2, 3, 4, 5};
    QCOMPARE(run(channelGraph("x", {step("movingAverage", "2")}), xs), (QList<double>{1, 1.5, 2.5, 3.5, 4.5}));
    QCOMPARE(run(channelGraph("x", {step("windowMax", "3")}), {1, 5, 2, 1, 0}), (QList<double>{1, 5, 5, 5, 2}));
    QCOMPARE(run(channelGraph("x", {step("windowMin", "3")}), {5, 1, 2, 3, 4}), (QList<double>{5, 1, 1, 1, 2}));
    QCOMPARE(run(channelGraph("x", {step("delay", "2")}), xs), (QList<double>{1, 1, 1, 2, 3}));
    const QList<double> rms = run(channelGraph("x", {step("rms", "2")}), {3, 4});
    QVERIFY(std::abs(rms.last() - std::sqrt(12.5)) < 1e-12);
    // 滑动平均的点数跟以前一样：超出 2～1000 取边界、不是数时 5
    QCOMPARE(run(channelGraph("x", {step("movingAverage", "1")}), {1, 3}).last(), 2.0);
    QCOMPARE(run(channelGraph("x", {step("movingAverage", "abc")}), {1, 2, 3, 4, 5, 6}).last(), 4.0);
}

void TestFunctionGraph::spectrum()
{
    QList<double> xs;
    for (int i = 0; i < 2048; ++i)
        xs.append(std::sin(2 * M_PI * 50.0 * i / 1000.0));
    const double peak = run(channelGraph("x", {step("peakFrequency", "1024")}), xs).last();
    QVERIFY2(std::abs(peak - 50.0) < 1.5, qPrintable(QString::number(peak)));
    const double amplitude = run(channelGraph("x", {step("fftAmplitude", "1024", "50")}), xs).last();
    QVERIFY2(amplitude > 0.5, qPrintable(QString::number(amplitude)));
}

void TestFunctionGraph::errors()
{
    QVERIFY(compileError(constantGraph(1, {step("没有")})).contains(QStringLiteral("不支持的运算")));
    QVERIFY(compileError(constantGraph(1, {step("rms", "n")})).contains(QStringLiteral("点数")));
    QVERIFY(compileError(constantGraph(1, {step("peakFrequency", "999999")})).contains(QStringLiteral("65536")));
    QVERIFY(compileError(QJsonObject{{"source", "外星信号"}}).contains(QStringLiteral("信号源")));
    QVERIFY(compileError(channelGraph("x", {step("+", "1")})).isEmpty());
}

void TestFunctionGraph::everyOperationCompiles()
{
    // 运算表里的每一项用默认值都能编译、算出数(界面、AI 都按这张表)
    for (const FunctionGraph::Operation &op : FunctionGraph::operations()) {
        const QJsonObject graph = channelGraph("x", {step(op.key, op.default1, op.default2)});
        QVERIFY2(compileError(graph).isEmpty(), qPrintable(op.key + compileError(graph)));
        QVERIFY(FunctionGraph::operation(op.key) == &op);
        run(graph, QList<double>(20, 1.0));
    }
}

void TestFunctionGraph::processorPlugin()
{
    static SumDiffPlugin plugin;
    if (!PluginRegistry::processor(plugin.type()))
        PluginRegistry::registerProcessor(&plugin);
    FunctionDefinition def;
    def.name = QStringLiteral("和差");
    def.kind = FunctionDefinition::Kind::Plugin;
    def.pluginType = QStringLiteral("sumdiff");
    def.pluginParams = QJsonObject{{QStringLiteral("gain"), 2}};
    def.pluginInputs = {QStringLiteral("a"), QStringLiteral("${b}")};
    def.outputs = {{FunctionDefinition::outputKey(0), QStringLiteral("和"), {}, {}},
                   {FunctionDefinition::outputKey(1), QStringLiteral("差"), {}, {}}};
    FunctionScript script;
    QString error;
    QVERIFY2(script.compile(def, &error), qPrintable(error));
    QCOMPARE(FunctionScript::referencedChannels(def), QStringList{QStringLiteral("a")});
    const QHash<QString, int> columns{{QStringLiteral("a"), 0}};
    const QList<float> row{5.0f};
    const FunctionVariables vars{{QStringLiteral("b"), QStringLiteral("3")}};
    QList<float> outputs(2, 0.0f);
    QVERIFY(script.run(0, 0.0, 1000.0, &columns, &row, &vars, [&](int output, float value) { outputs[output] = value; }));
    QCOMPARE(outputs, (QList<float>{16.0f, 4.0f}));

    // 保存再读回来一样
    FunctionDefinition loaded;
    QVERIFY(FunctionDefinition::fromJson(def.toJson(), &loaded));
    QVERIFY(loaded.kind == FunctionDefinition::Kind::Plugin);
    QCOMPARE(loaded.pluginType, def.pluginType);
    QCOMPARE(loaded.pluginParams, def.pluginParams);
    QCOMPARE(loaded.pluginInputs, def.pluginInputs);
    QCOMPARE(loaded.outputs.size(), 2);

    def.pluginType = QStringLiteral("没装的");
    QVERIFY(!script.compile(def, &error));
    QVERIFY(error.contains(QStringLiteral("未安装")));
}

void TestFunctionGraph::definitionsMigrate()
{
    // 以前图形编辑器生成的公式(带图形和哈希两行注释)：转成内置运算，图形原样
    const QJsonObject graph = channelGraph("CH1", {step("*", "2")});
    const QByteArray graphJson = QJsonDocument(graph).toJson(QJsonDocument::Compact).toBase64();
    const QString body = QStringLiteral("value = [CH1]\nvalue = value * 2\nvalue\n");
    const QString code = QStringLiteral("# velix-graph: %1\n# velix-graph-hash: %2\n%3")
                             .arg(QString::fromLatin1(graphJson),
                                  QString::fromLatin1(QCryptographicHash::hash(body.toUtf8(), QCryptographicHash::Sha256).toHex()),
                                  body);
    QJsonObject old{{"id", "f"}, {"name", "两倍"}, {"code", code}, {"language", "formula"},
                    {"outputs", QJsonArray{QJsonObject{{"key", "value"}, {"name", "两倍"}}}}};
    FunctionDefinition def;
    QVERIFY(FunctionDefinition::fromJson(old, &def));
    QVERIFY(def.kind == FunctionDefinition::Kind::Graph);
    QCOMPARE(def.graph, graph);
    QVERIFY(def.runMode == FunctionDefinition::RunMode::FollowInput);

    // 手写的公式：停用，原代码留着；保存再读回来还是停用、代码不丢
    old.insert("code", QStringLiteral("Ialpha = (2 * A - B - C) / 3"));
    QVERIFY(FunctionDefinition::fromJson(old, &def));
    QVERIFY(def.kind == FunctionDefinition::Kind::Retired);
    FunctionScript script;
    QString error;
    QVERIFY(!script.compile(def, &error));
    QVERIFY(error.contains(QStringLiteral("已停用")));
    FunctionDefinition again;
    QVERIFY(FunctionDefinition::fromJson(def.toJson(), &again));
    QVERIFY(again.kind == FunctionDefinition::Kind::Retired);
    QCOMPARE(again.code, old.value("code").toString());

    // 手写的 JavaScript(没有 language)：一样停用
    old.remove("language");
    old.insert("code", QStringLiteral("function tick(ctx) { return 1; }"));
    QVERIFY(FunctionDefinition::fromJson(old, &def));
    QVERIFY(def.kind == FunctionDefinition::Kind::Retired);
}

void TestFunctionGraph::speed()
{
    // 典型负载：3 个 function(两个四则运算 + 一个低通)，一秒 5000 帧 × 8 通道
    FunctionGraph sum, filter, power;
    QVERIFY(sum.compile(channelGraph("CH0", {step("+", "CH1")})));
    QVERIFY(filter.compile(channelGraph("CH2", {step("lowPassHz", "50")})));
    QVERIFY(power.compile(channelGraph("CH3", {step("*", "CH4")})));
    QHash<QString, int> columns;
    for (int c = 0; c < 8; ++c)
        columns.insert(QStringLiteral("CH%1").arg(c), c);
    float row[8];
    double total = 0.0;
    QElapsedTimer clock;
    clock.start();
    const int frames = 500000;  // 100 秒的数据
    for (int i = 0; i < frames; ++i) {
        for (int c = 0; c < 8; ++c)
            row[c] = float(i % (c + 7));
        const double time = i / 5000.0;
        total += sum.evaluate(columns, row, 8, time, 5000.0, nullptr);
        total += filter.evaluate(columns, row, 8, time, 5000.0, nullptr);
        total += power.evaluate(columns, row, 8, time, 5000.0, nullptr);
    }
    const double ns = double(clock.nsecsElapsed()) / (frames * 3.0);
    qInfo().noquote() << QStringLiteral("内置运算：每次 %1 ns(总和 %2)").arg(ns, 0, 'f', 1).arg(total, 0, 'g', 6);
    QVERIFY2(ns < 2000, qPrintable(QString::number(ns)));
}

QTEST_GUILESS_MAIN(TestFunctionGraph)
#include "tst_functiongraph.moc"
