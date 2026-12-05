#include <QElapsedTimer>
#include <QtTest>

#include <cmath>

#include "data/formula.h"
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

// 编译一个只有一路输出 y 的公式，用给的通道值算一帧
double eval1(const QString &source, const QHash<QString, double> &inputs = {}, double time = 0.0)
{
    FormulaProgram program;
    QString error;
    if (!program.compile(source, {QStringLiteral("y")}, &error)) {
        qWarning().noquote() << error;
        return std::nan("");
    }
    QHash<QString, int> columns;
    QList<float> row;
    for (auto it = inputs.cbegin(); it != inputs.cend(); ++it) {
        columns.insert(it.key(), int(row.size()));
        row.append(float(it.value()));
    }
    double out = 0.0;
    program.evaluate(columns, row.constData(), int(row.size()), time, 1000.0, 0, nullptr, &out);
    return out;
}

QString compileError(const QString &source, const QStringList &outputs = {QStringLiteral("y")}, int *line = nullptr)
{
    FormulaProgram program;
    QString error;
    program.compile(source, outputs, &error, line);
    return error;
}

}  // namespace

class TestFormula : public QObject
{
    Q_OBJECT

private slots:
    void arithmetic();
    void channelsAndLocals();
    void errors();
    void filters();
    void windows();
    void spectrum();
    void waves();
    void variables();
    void rebindWhenColumnsChange();
    void referencedChannels();
    void processorPlugin();
    void jitMatchesInterpreter();
    void speed();
};

void TestFormula::arithmetic()
{
    QCOMPARE(eval1(QStringLiteral("1 + 2 * 3")), 7.0);
    QCOMPARE(eval1(QStringLiteral("(1 + 2) * 3")), 9.0);
    QCOMPARE(eval1(QStringLiteral("-2 ^ 2")), -4.0);
    QCOMPARE(eval1(QStringLiteral("2 ^ 3 ^ 2")), 512.0);
    QCOMPARE(eval1(QStringLiteral("7 % 4")), 3.0);
    QCOMPARE(eval1(QStringLiteral("0x10 + 1e2 + .5")), 116.5);
    QCOMPARE(eval1(QStringLiteral("3 > 2 && 1 == 1")), 1.0);
    QCOMPARE(eval1(QStringLiteral("!(3 > 2) || 0")), 0.0);
    QCOMPARE(eval1(QStringLiteral("2 > 1 ? 10 : 20")), 10.0);
    QCOMPARE(eval1(QStringLiteral("if(0, 10, 20)")), 20.0);
    QCOMPARE(eval1(QStringLiteral("max(1, 5, 3) + min(4, -2)")), 3.0);
    QCOMPARE(eval1(QStringLiteral("clamp(12, 0, 10)")), 10.0);
    QCOMPARE(eval1(QStringLiteral("hypot(3, 4)")), 5.0);
    QCOMPARE(eval1(QStringLiteral("round(deg(pi))")), 180.0);
    QCOMPARE(eval1(QStringLiteral("y = 1 +\n  (2 *\n 3)  # 行尾是运算符、括号里可以换行")), 7.0);
    QVERIFY(!compileError(QStringLiteral("y = 1\n+ 2")).isEmpty());  // 换行后再写运算符不算接着上一行
    QCOMPARE(eval1(QStringLiteral("y = 2\ny = y * 3\ny")), 6.0);  // 赋过值的，最后一行可以只写名字(图形编辑器生成的格式)
    QVERIFY(!compileError(QStringLiteral("y = 2\ny * 3")).isEmpty());   // 赋过值又写公式：不清楚要哪个，报错
}

void TestFormula::channelsAndLocals()
{
    QCOMPARE(eval1(QStringLiteral("Ia * 2"), {{QStringLiteral("Ia"), 1.5}}), 3.0);
    QCOMPARE(eval1(QStringLiteral("[母线 电压] * [母线 电流]"),
                   {{QStringLiteral("母线 电压"), 24.0}, {QStringLiteral("母线 电流"), 2.0}}),
             48.0);
    QCOMPARE(eval1(QStringLiteral("电压 + 1"), {{QStringLiteral("电压"), 2.0}}), 3.0);  // 中文名不用方括号
    QCOMPARE(eval1(QStringLiteral("没有的通道 + 1")), 1.0);                                // 没有的通道取 0

    // 多路输出 + 中间量；中间量跟通道同名时，赋值以后用中间量
    FormulaProgram program;
    QString error;
    QVERIFY2(program.compile(QStringLiteral("k = 2 / sqrt(3)\n"
                                            "Ialpha = Ia\n"
                                            "Ibeta = (Ia + 2 * Ib) / sqrt(3)\n"
                                            "Ia = Ia * 10; scaled = Ia * k"),
                             {QStringLiteral("Ialpha"), QStringLiteral("Ibeta"), QStringLiteral("scaled")}, &error),
             qPrintable(error));
    const QHash<QString, int> columns{{QStringLiteral("Ia"), 0}, {QStringLiteral("Ib"), 1}};
    const float row[] = {1.0f, 2.0f};
    double out[3] = {};
    program.evaluate(columns, row, 2, 0.0, 1000.0, 0, nullptr, out);
    QCOMPARE(out[0], 1.0);
    QVERIFY(std::abs(out[1] - 5.0 / std::sqrt(3.0)) < 1e-9);
    QVERIFY(std::abs(out[2] - 10.0 * 2.0 / std::sqrt(3.0)) < 1e-9);
    QCOMPARE(program.referencedChannels(), (QStringList{QStringLiteral("Ia"), QStringLiteral("Ib")}));
}

void TestFormula::errors()
{
    int line = 0;
    QVERIFY(compileError(QStringLiteral("y = 1\ny = foo(2)"), {QStringLiteral("y")}, &line).contains(QStringLiteral("没有函数 foo")));
    QCOMPARE(line, 2);
    QVERIFY(compileError(QStringLiteral("y = (1 + 2")).contains(QStringLiteral("右括号")));
    QVERIFY(compileError(QStringLiteral("a = 1"), {QStringLiteral("a"), QStringLiteral("b")}).contains(QStringLiteral("输出「b」没有赋值")));
    QVERIFY(compileError(QStringLiteral("1 + 2"), {QStringLiteral("a"), QStringLiteral("b")}).contains(QStringLiteral("此行没有赋值")));
    QVERIFY(compileError(QStringLiteral("y = avg(x, n)")).contains(QStringLiteral("点数")));
    QVERIFY(compileError(QStringLiteral("y = sqrt(1, 2)")).contains(QStringLiteral("1 个参数")));
    QVERIFY(compileError(QStringLiteral("y = 1 $ 2")).contains(QStringLiteral("无法识别")));
    QVERIFY(compileError(QStringLiteral("a, b = 1")).contains(QStringLiteral("plugin")));
    QVERIFY(compileError(QStringLiteral("y = 1 + plugin(\"sumdiff\", 1)")).contains(QStringLiteral("plugin")));
    QVERIFY(compileError(QStringLiteral("y = plugin(\"没有这个\", 1)")).contains(QStringLiteral("未安装")));
    QVERIFY(compileError(QStringLiteral("y = var(x)")).contains(QStringLiteral("var")));
    QCOMPARE(FormulaProgram::errorLine(compileError(QStringLiteral("\n\ny = 1 +"))), 3);
    QVERIFY(compileError(QStringLiteral("y = 1 + 2")).isEmpty());
}

void TestFormula::filters()
{
    FormulaProgram program;
    QString error;
    QVERIFY2(program.compile(QStringLiteral("lp = lowpass(x, 10)\nd = diff(x)\ni = integral(x)\nk = kalman(x, 0.0001, 1)\n"
                                            "hp = highpass(x, 10)"),
                             {QStringLiteral("lp"), QStringLiteral("d"), QStringLiteral("i"), QStringLiteral("k"),
                              QStringLiteral("hp")},
                             &error),
             qPrintable(error));
    const QHash<QString, int> columns{{QStringLiteral("x"), 0}};
    double out[5] = {};
    // 阶跃：第一帧 0，之后一直是 1，采样率 1000 Hz
    for (int i = 0; i < 1000; ++i) {
        const float x = i == 0 ? 0.0f : 1.0f;
        program.evaluate(columns, &x, 1, i / 1000.0, 1000.0, i, nullptr, out);
        if (i == 1) {
            QVERIFY(std::abs(out[1] - 1000.0) < 1e-6);  // 一帧里从 0 跳到 1：变化率 1000 /s
            QVERIFY(out[0] > 0.0 && out[0] < 0.1);       // 10 Hz 低通刚开始跟上
            QVERIFY(out[4] > 0.9);                       // 高通：跳变直接通过
        }
    }
    QVERIFY(std::abs(out[0] - 1.0) < 1e-3);   // 低通稳定到 1
    QCOMPARE(out[1], 0.0);                     // 不变了：变化率 0
    QVERIFY(std::abs(out[2] - 0.9985) < 1e-3);  // 积分约 1 秒 × 1
    QVERIFY(out[3] > 0.5 && out[3] <= 1.0);   // 卡尔曼往 1 收敛
    QVERIFY(std::abs(out[4]) < 1e-3);          // 高通：直流衰减掉

    // 按系数平滑 / 高通(图形编辑器的「一阶低通」「一阶高通」)
    FormulaProgram smooth;
    QVERIFY(smooth.compile(QStringLiteral("a = smooth(x, 0.5)\nb = smoothhp(x, 0.5)"), {QStringLiteral("a"), QStringLiteral("b")}));
    double s[2] = {};
    const float steps[] = {0.0f, 1.0f, 1.0f};
    QList<double> lows, highs;
    for (int i = 0; i < 3; ++i) {
        smooth.evaluate(columns, &steps[i], 1, i / 10.0, 10.0, i, nullptr, s);
        lows.append(s[0]);
        highs.append(s[1]);
    }
    QCOMPARE(lows, (QList<double>{0.0, 0.5, 0.75}));
    QCOMPARE(highs, (QList<double>{0.0, 0.5, 0.25}));

    // 没有值的帧不进状态，输出沿用
    const float nan = std::nanf("");
    program.evaluate(columns, &nan, 1, 1.0, 1000.0, 1000, nullptr, out);
    QVERIFY(std::abs(out[0] - 1.0) < 1e-3);
    program.reset();
    const float two = 2.0f;
    program.evaluate(columns, &two, 1, 0.0, 1000.0, 0, nullptr, out);
    QCOMPARE(out[0], 2.0);  // 重置后从头开始：第一帧就是输入
}

void TestFormula::windows()
{
    FormulaProgram program;
    QString error;
    QVERIFY2(program.compile(QStringLiteral("a = avg(x, 4)\nr = rms(x, 4)\nhi = wmax(x, 3)\nlo = wmin(x, 3)\nd = delay(x, 2)"),
                             {QStringLiteral("a"), QStringLiteral("r"), QStringLiteral("hi"), QStringLiteral("lo"),
                              QStringLiteral("d")},
                             &error),
             qPrintable(error));
    const QHash<QString, int> columns{{QStringLiteral("x"), 0}};
    const float values[] = {1, 5, 2, 8, 3, 3};
    double out[5] = {};
    QList<double> delayed;
    for (int i = 0; i < 6; ++i) {
        program.evaluate(columns, &values[i], 1, i / 100.0, 100.0, i, nullptr, out);
        delayed.append(out[4]);
    }
    QCOMPARE(out[0], (2.0 + 8 + 3 + 3) / 4);
    QVERIFY(std::abs(out[1] - std::sqrt((4.0 + 64 + 9 + 9) / 4)) < 1e-9);
    QCOMPARE(out[2], 8.0);  // 最近 3 个：8 3 3
    QCOMPARE(out[3], 3.0);
    QCOMPARE(delayed, (QList<double>{1, 1, 1, 5, 2, 8}));  // 前两帧还不够，取最早的值
    QCOMPARE(eval1(QStringLiteral("sum(2) + sum(3)")), 5.0);  // 两处各有一份状态
}

void TestFormula::spectrum()
{
    FormulaProgram program;
    QString error;
    QVERIFY2(program.compile(QStringLiteral("f = peakfreq(x, 1024)\namp = fftamp(x, 1024, 50)"),
                             {QStringLiteral("f"), QStringLiteral("amp")}, &error),
             qPrintable(error));
    const QHash<QString, int> columns{{QStringLiteral("x"), 0}};
    double out[2] = {};
    for (int i = 0; i < 2048; ++i) {
        const float x = float(2.0 * std::sin(2.0 * M_PI * 50.0 * i / 1000.0));
        program.evaluate(columns, &x, 1, i / 1000.0, 1000.0, i, nullptr, out);
        if (i == 100)
            QVERIFY(std::isnan(out[0]));  // 点数不够还没有值
    }
    QVERIFY2(std::abs(out[0] - 50.0) < 0.5, qPrintable(QString::number(out[0])));
    QVERIFY2(std::abs(out[1] - 2.0) < 0.3, qPrintable(QString::number(out[1])));
}

void TestFormula::waves()
{
    QVERIFY(std::abs(eval1(QStringLiteral("sine(1)"), {}, 0.25) - 1.0) < 1e-9);
    QVERIFY(std::abs(eval1(QStringLiteral("sine(1, 2, 90)"), {}, 0.0) - 2.0) < 1e-9);
    QCOMPARE(eval1(QStringLiteral("square(1)"), {}, 0.25), 1.0);
    QCOMPARE(eval1(QStringLiteral("square(1)"), {}, 0.75), -1.0);
    QCOMPARE(eval1(QStringLiteral("triangle(1, 2)"), {}, 0.25), 0.0);
    QCOMPARE(eval1(QStringLiteral("sawtooth(1)"), {}, 0.5), 0.0);
    QCOMPARE(eval1(QStringLiteral("t * 2"), {}, 1.5), 3.0);
    const double n = eval1(QStringLiteral("noise(3)"));
    QVERIFY(n >= -3.0 && n <= 3.0);
}

void TestFormula::variables()
{
    FormulaProgram program;
    QVERIFY(program.compile(QStringLiteral("y = x > var(\"阈值\") ? 1 : 0\nz = var(\"名称\")"),
                            {QStringLiteral("y"), QStringLiteral("z")}));
    const QHash<QString, int> columns{{QStringLiteral("x"), 0}};
    const float x = 5.0f;
    double out[2] = {};
    FunctionVariables vars{{QStringLiteral("阈值"), QStringLiteral("3")}, {QStringLiteral("名称"), QStringLiteral("电机")}};
    program.evaluate(columns, &x, 1, 0.0, 100.0, 0, &vars, out);
    QCOMPARE(out[0], 1.0);
    QVERIFY(std::isnan(out[1]));  // 不是数字：没有值
    vars.insert(QStringLiteral("阈值"), QStringLiteral("10"));  // 改了变量：下一帧用新值
    program.evaluate(columns, &x, 1, 0.01, 100.0, 1, &vars, out);
    QCOMPARE(out[0], 0.0);
}

void TestFormula::rebindWhenColumnsChange()
{
    FormulaProgram program;
    QVERIFY(program.compile(QStringLiteral("b * 10"), {QStringLiteral("y")}));
    QHash<QString, int> columns{{QStringLiteral("a"), 0}, {QStringLiteral("b"), 1}};
    const float row[] = {1.0f, 2.0f};
    double out = 0.0;
    program.evaluate(columns, row, 2, 0.0, 100.0, 0, nullptr, &out);
    QCOMPARE(out, 20.0);
    columns.insert(QStringLiteral("b"), 0);  // 同一个表改了内容
    program.evaluate(columns, row, 2, 0.01, 100.0, 1, nullptr, &out);
    QCOMPARE(out, 10.0);
}

void TestFormula::referencedChannels()
{
    QCOMPARE(FormulaProgram::referencedChannels(QStringLiteral("k = 2\nIa = Ia * k + [母线 电压]\ny = Ia + sqrt(Ib) + t")),
             (QStringList{QStringLiteral("Ia"), QStringLiteral("母线 电压"), QStringLiteral("Ib")}));
}

void TestFormula::processorPlugin()
{
    static SumDiffPlugin plugin;
    PluginRegistry::registerProcessor(&plugin);
    FormulaProgram program;
    QString error;
    QVERIFY2(program.compile(QStringLiteral("s, d = plugin(\"sumdiff\", '{\"gain\": 2}', a, b)\ny = s + 1"),
                             {QStringLiteral("d"), QStringLiteral("y")}, &error),
             qPrintable(error));
    const QHash<QString, int> columns{{QStringLiteral("a"), 0}, {QStringLiteral("b"), 1}};
    const float row[] = {5.0f, 3.0f};
    double out[2] = {};
    program.evaluate(columns, row, 2, 0.0, 100.0, 0, nullptr, out);
    QCOMPARE(out[0], 4.0);   // (5 - 3) × 2
    QCOMPARE(out[1], 17.0);  // (5 + 3) × 2 + 1
    QVERIFY(compileError(QStringLiteral("y = plugin(\"sumdiff\", '{坏的', a)")).contains(QStringLiteral("JSON")));
    PluginRegistry::clear();
}

// JIT 和字节码解释器逐帧对比：结果要一模一样(NaN 对 NaN、-0 对 -0)
void TestFormula::jitMatchesInterpreter()
{
    if (!FormulaJit::Program::available())
        QSKIP("这台机器不支持 JIT");
    static SumDiffPlugin plugin;
    PluginRegistry::registerProcessor(&plugin);
    const QStringList sources{
        QStringLiteral("a + b * c - a / c"),
        QStringLiteral("-a ^ 2 + a % 3 + b ^ 0.5"),
        QStringLiteral("a < b ? a : b"),
        QStringLiteral("(a <= b) + (a > c) * 2 + (a >= c) * 4 + (a == b) * 8 + (a != b) * 16"),
        QStringLiteral("!a + (a && b) * 2 + (a || c) * 4"),
        QStringLiteral("max(a, b, c) - min(a, c) + max(b, 1)"),
        QStringLiteral("clamp(a, -1, b)"),
        QStringLiteral("sqrt(abs(a)) + sin(b) + atan2(a, c) + hypot(a, b) + floor(c) + round(a)"),
        QStringLiteral("if(a > 0, b, c) + (b ? 1 : 2)"),
        QStringLiteral("k = 2\nm = a * k\nm + k"),
        QStringLiteral("lp = lowpass(a, 50)\nlp + diff(b) + integral(c) + kalman(a, 0.01, 1)"),
        QStringLiteral("avg(a, 5) + rms(b, 4) + wmax(c, 3) + delay(a, 2) + sum(1)"),
        QStringLiteral("sine(5) + square(2, 3) + triangle(1) + sawtooth(4, 1, 30) + t * 2"),
        QStringLiteral("y = a > var(\"阈值\") ? var(\"增益\") * a : 0\ny"),
        QStringLiteral("s, d = plugin(\"sumdiff\", '{\"gain\": 2}', a, b)\ny = s * d + 1"),
        QStringLiteral("x1 = a + 1\nx2 = x1 * b\nx3 = x2 - c\nx4 = x3 / (a + 2)\nx5 = x4 * x4\n"
                       "x6 = (x1 + x2) * (x3 + x4) * (x5 + a) * (b + c) * (a + b + c) * (x1 - x5)\ny = x6 + x1"),
    };
    const QHash<QString, int> columns{{QStringLiteral("a"), 0}, {QStringLiteral("b"), 1}, {QStringLiteral("c"), 2}};
    const FunctionVariables vars{{QStringLiteral("阈值"), QStringLiteral("0.5")}, {QStringLiteral("增益"), QStringLiteral("3")}};
    const float specials[] = {0.0f, -0.0f, 1.0f, -2.5f, std::nanf(""), INFINITY, -INFINITY, 3.0f, 1e-6f};
    for (const QString &source : sources) {
        FormulaProgram jit, interp;
        QString error;
        FormulaProgram::setJitEnabled(false);
        QVERIFY2(interp.compile(source, {QStringLiteral("y")}, &error), qPrintable(source + QLatin1Char('\n') + error));
        FormulaProgram::setJitEnabled(true);
        QVERIFY2(jit.compile(source, {QStringLiteral("y")}, &error), qPrintable(error));
        QVERIFY2(jit.usesJit(), qPrintable(source));
        QVERIFY(!interp.usesJit());
        for (int i = 0; i < 400; ++i) {
            float row[3];
            for (int c = 0; c < 3; ++c)
                row[c] = (i + c) % 7 == 0 ? specials[(i / 7 + c) % 9] : float(std::sin(i * 0.37 + c) * (c + 1));
            const double time = i / 1000.0;
            double x = 0.0, y = 0.0;
            jit.evaluate(columns, row, 3, time, 1000.0, i, &vars, &x);
            interp.evaluate(columns, row, 3, time, 1000.0, i, &vars, &y);
            const bool same = (std::isnan(x) && std::isnan(y)) || (x == y && std::signbit(x) == std::signbit(y));
            QVERIFY2(same, qPrintable(QStringLiteral("%1\n第 %2 帧：JIT %3，解释器 %4").arg(source).arg(i).arg(x, 0, 'g', 17).arg(y, 0, 'g', 17)));
        }
    }
}

void TestFormula::speed()
{
    // 典型负载：3 个公式(两个四则运算 + 一个低通)，一秒 5000 帧 × 8 通道；JIT 和解释器各跑一遍
    QHash<QString, int> columns;
    for (int c = 0; c < 8; ++c)
        columns.insert(QStringLiteral("CH%1").arg(c), c);
    const auto measure = [&](bool useJit) {
        FormulaProgram::setJitEnabled(useJit);
        FormulaProgram sum, filter, power, heavy;
        heavy.compile(QStringLiteral("x1 = CH0 + 1\nx2 = x1 * CH1\nx3 = x2 - CH2\nx4 = x3 / (CH0 + 2)\nx5 = x4 * x4\n"
                                     "y = (x1 + x2) * (x3 + x4) * (x5 + CH0) * (CH1 + CH2) * max(x1, x5, CH3) + clamp(CH4, 0, 3)"),
                      {QStringLiteral("y")});
        sum.compile(QStringLiteral("CH0 + CH1"), {QStringLiteral("y")});
        filter.compile(QStringLiteral("lowpass(CH2, 50)"), {QStringLiteral("y")});
        power.compile(QStringLiteral("CH3 * CH4"), {QStringLiteral("y")});
        float row[8];
        double out = 0.0, total = 0.0;
        QElapsedTimer clock;
        clock.start();
        const int frames = 500000;  // 100 秒的数据
        for (int i = 0; i < frames; ++i) {
            for (int c = 0; c < 8; ++c)
                row[c] = float(i % (c + 7));
            const double time = i / 5000.0;
            sum.evaluate(columns, row, 8, time, 5000.0, i, nullptr, &out);
            total += out;
            filter.evaluate(columns, row, 8, time, 5000.0, i, nullptr, &out);
            total += out;
            power.evaluate(columns, row, 8, time, 5000.0, i, nullptr, &out);
            total += out;
        }
        const double ns = double(clock.nsecsElapsed()) / (frames * 3.0);
        clock.restart();
        for (int i = 0; i < frames; ++i) {
            for (int c = 0; c < 8; ++c)
                row[c] = float(i % (c + 7));
            heavy.evaluate(columns, row, 8, i / 5000.0, 5000.0, i, nullptr, &out);
            total += out;
        }
        const double heavyNs = double(clock.nsecsElapsed()) / frames;
        qInfo().noquote() << QStringLiteral("公式(%1)：简单公式每次 %2 ns，20 步运算的公式每次 %3 ns(总和 %4)")
                                 .arg(useJit && sum.usesJit() ? QStringLiteral("JIT") : QStringLiteral("解释器"))
                                 .arg(ns, 0, 'f', 1).arg(heavyNs, 0, 'f', 1).arg(total, 0, 'g', 6);
        return std::make_pair(ns, total);
    };
    const auto interp = measure(false);
    const auto jit = measure(true);
    FormulaProgram::setJitEnabled(true);
    QCOMPARE(jit.second, interp.second);
    QVERIFY2(interp.first < 2000, qPrintable(QString::number(interp.first)));
    QVERIFY2(jit.first < 2000, qPrintable(QString::number(jit.first)));
}

QTEST_GUILESS_MAIN(TestFormula)
#include "tst_formula.moc"
