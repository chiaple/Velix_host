#include "data/functiongraph.h"

#include <QCoreApplication>
#include <QJsonArray>

#include <cmath>
#include <limits>

namespace {
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kPi = 3.14159265358979323846;

QString tr(const char *text)
{
    return QCoreApplication::translate("FunctionGraph", text);
}

enum Source { SourceChannel, SourceSine, SourceSquare, SourceTriangle, SourceNoise, SourceConstant, SourceTime };
}  // namespace

// ---------- 值 ----------

bool FunctionOperands::parseNumber(const QString &text, double *number)
{
    bool ok = false;
    const double value = text.trimmed().toDouble(&ok);
    if (ok && number)
        *number = value;
    return ok;
}

int FunctionOperands::add(const QString &text, bool channelOnly)
{
    const QString trimmed = text.trimmed();
    Item item;
    double number = 0.0;
    if (trimmed.isEmpty()) {
        item.kind = Item::Constant;
    } else if (channelOnly) {
        item.kind = Item::Channel;
        item.name = trimmed;
    } else if (trimmed.startsWith(QLatin1Char('[')) && trimmed.endsWith(QLatin1Char(']')) && trimmed.size() > 2) {
        item.kind = Item::Channel;
        item.name = trimmed.mid(1, trimmed.size() - 2).trimmed();
    } else if (parseNumber(trimmed, &number)) {
        item.kind = Item::Constant;
        item.constant = number;
    } else if (trimmed.startsWith(QLatin1String("${")) && trimmed.endsWith(QLatin1Char('}')) && trimmed.size() > 3) {
        item.kind = Item::Variable;
        item.name = trimmed.mid(2, trimmed.size() - 3).trimmed();
    } else {
        item.kind = Item::Channel;
        item.name = trimmed;
    }
    m_items.push_back(item);
    m_values.push_back(item.kind == Item::Constant ? item.constant : 0.0);
    m_variableValues.push_back(kNaN);
    m_bound = m_variablesBound = false;
    return int(m_items.size()) - 1;
}

void FunctionOperands::clear()
{
    m_items.clear();
    m_values.clear();
    m_variableValues.clear();
    m_bound = m_variablesBound = false;
}

QStringList FunctionOperands::channels() const
{
    QStringList names;
    for (const Item &item : m_items) {
        if (item.kind == Item::Channel && !names.contains(item.name))
            names.append(item.name);
    }
    return names;
}

void FunctionOperands::load(const QHash<QString, int> &columns, const float *row, int rowSize,
                            const FunctionVariables *variables)
{
    if (!m_bound || !m_boundColumns.isSharedWith(columns)) {
        m_boundColumns = columns;  // 共享同一份数据：传进来的表改了会分离，下次就知道要重新查
        m_bound = true;
        for (Item &item : m_items) {
            if (item.kind == Item::Channel)
                item.column = columns.value(item.name, -1);
        }
    }
    static const FunctionVariables noVariables;
    const FunctionVariables &vars = variables ? *variables : noVariables;
    if (!m_variablesBound || !m_boundVariables.isSharedWith(vars)) {
        m_boundVariables = vars;
        m_variablesBound = true;
        for (size_t i = 0; i < m_items.size(); ++i) {
            if (m_items[i].kind != Item::Variable)
                continue;
            const QString text = vars.value(m_items[i].name).trimmed();
            double number = 0.0;
            m_variableValues[i] = !text.isEmpty() && parseNumber(text, &number) ? number : kNaN;
        }
    }
    for (size_t i = 0; i < m_items.size(); ++i) {
        const Item &item = m_items[i];
        if (item.kind == Item::Channel)
            m_values[i] = item.column >= 0 && item.column < rowSize && row ? double(row[item.column]) : 0.0;
        else if (item.kind == Item::Variable)
            m_values[i] = m_variableValues[i];
    }
}

// ---------- 运算表 ----------

const QList<FunctionGraph::Operation> &FunctionGraph::operations()
{
    static const QList<Operation> list = [] {
        const QString operand = tr("常数、通道名或 ${变量}");
        const QString window = tr("窗口点数");
        return QList<Operation>{
            {QStringLiteral("+"), tr("加"), 1, operand, {}, QStringLiteral("1"), {}},
            {QStringLiteral("-"), tr("减"), 1, operand, {}, QStringLiteral("1"), {}},
            {QStringLiteral("*"), tr("乘"), 1, operand, {}, QStringLiteral("1"), {}},
            {QStringLiteral("/"), tr("除"), 1, operand, {}, QStringLiteral("1"), {}},
            {QStringLiteral("pow"), tr("乘方"), 1, tr("指数"), {}, QStringLiteral("2"), {}},
            {QStringLiteral("min"), tr("取较小值"), 1, operand, {}, QStringLiteral("0"), {}},
            {QStringLiteral("max"), tr("取较大值"), 1, operand, {}, QStringLiteral("0"), {}},
            {QStringLiteral("abs"), tr("绝对值"), 0, {}, {}, {}, {}},
            {QStringLiteral("round"), tr("四舍五入"), 0, {}, {}, {}, {}},
            {QStringLiteral("floor"), tr("向下取整"), 0, {}, {}, {}, {}},
            {QStringLiteral("ceil"), tr("向上取整"), 0, {}, {}, {}, {}},
            {QStringLiteral("square"), tr("平方"), 0, {}, {}, {}, {}},
            {QStringLiteral("sqrt"), tr("开方"), 0, {}, {}, {}, {}},
            {QStringLiteral("clamp"), tr("限幅"), 2, tr("限幅下限"), tr("限幅上限"), QStringLiteral("0"), QStringLiteral("1")},
            {QStringLiteral("movingAverage"), tr("滑动平均"), 1, tr("窗口点数：2～1000"), {}, QStringLiteral("5"), {}},
            {QStringLiteral("rms"), tr("均方根"), 1, window, {}, QStringLiteral("100"), {}},
            {QStringLiteral("windowMax"), tr("窗口最大值"), 1, window, {}, QStringLiteral("100"), {}},
            {QStringLiteral("windowMin"), tr("窗口最小值"), 1, window, {}, QStringLiteral("100"), {}},
            {QStringLiteral("delay"), tr("延迟"), 1, tr("延迟点数"), {}, QStringLiteral("1"), {}},
            {QStringLiteral("lowPass"), tr("一阶低通"), 1, tr("平滑系数：0～1"), {}, QStringLiteral("0.2"), {}},
            {QStringLiteral("highPass"), tr("一阶高通"), 1, tr("平滑系数：0～1"), {}, QStringLiteral("0.2"), {}},
            {QStringLiteral("lowPassHz"), tr("低通滤波（截止频率）"), 1, tr("截止频率（Hz）"), {}, QStringLiteral("10"), {}},
            {QStringLiteral("highPassHz"), tr("高通滤波（截止频率）"), 1, tr("截止频率（Hz）"), {}, QStringLiteral("1"), {}},
            {QStringLiteral("kalman"), tr("卡尔曼滤波"), 2, tr("过程噪声 q"), tr("测量噪声 r"), QStringLiteral("0.001"), QStringLiteral("0.1")},
            {QStringLiteral("derivative"), tr("微分"), 0, {}, {}, {}, {}},
            {QStringLiteral("integral"), tr("积分"), 0, {}, {}, {}, {}},
            {QStringLiteral("accumulate"), tr("累加"), 0, {}, {}, {}, {}},
            {QStringLiteral("peakFrequency"), tr("主频（FFT）"), 1, window, {}, QStringLiteral("1024"), {}},
            {QStringLiteral("fftAmplitude"), tr("指定频率幅值（FFT）"), 2, window, tr("频率（Hz）"), QStringLiteral("1024"), QStringLiteral("50")},
        };
    }();
    return list;
}

const FunctionGraph::Operation *FunctionGraph::operation(const QString &key)
{
    for (const Operation &op : operations()) {
        if (op.key == key)
            return &op;
    }
    return nullptr;
}

// ---------- 编译 ----------

struct FunctionGraph::Step
{
    enum Op {
        Add, Sub, Mul, Div, Pow, Min, Max, Abs, Round, Floor, Ceil, Square, Sqrt, Clamp,
        State,      // 有状态的运算：m_states[state]，参数 a、b(没有时 -1)
        Condition,  // 当前值 compare a ? b : c
    };
    Op op = Add;
    int a = -1;
    int b = -1;
    int c = -1;
    int state = -1;
    int compare = 0;  // 0 >、1 >=、2 <、3 <=、4 ==、5 !=
};

FunctionGraph::FunctionGraph() = default;
FunctionGraph::~FunctionGraph() = default;

bool FunctionGraph::compile(const QJsonObject &graph, QString *error)
{
    m_operands.clear();
    m_steps.clear();
    m_states.clear();
    m_compiled = false;
    m_lastTime = -1.0;
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };

    static const QStringList sources{QStringLiteral("channel"), QStringLiteral("sine"),     QStringLiteral("square"),
                                     QStringLiteral("triangle"), QStringLiteral("noise"),  QStringLiteral("constant"),
                                     QStringLiteral("time")};
    const QString sourceKey = source(graph);
    m_source = int(sources.indexOf(sourceKey.isEmpty() ? QStringLiteral("constant") : sourceKey));
    if (m_source < 0)
        return fail(tr("不支持的信号源：%1").arg(sourceKey));
    m_amplitude = graph.value(QStringLiteral("amplitude")).toDouble(1.0);
    m_frequency = graph.value(QStringLiteral("frequency")).toDouble(1.0);
    m_phase = graph.value(QStringLiteral("phase")).toDouble(0.0);
    if (m_source == SourceChannel)
        m_sourceOperand = m_operands.add(graph.value(QStringLiteral("channel")).toString(), true);
    else if (m_source == SourceConstant)
        m_sourceOperand = m_operands.add(QString::number(graph.value(QStringLiteral("constant")).toDouble(), 'g', 17));
    else if (m_source == SourceNoise)
        m_states.push_back(std::make_unique<SignalState>(SignalState::Noise));

    const QJsonArray steps = graph.value(QStringLiteral("steps")).toArray();
    for (int i = 0; i < steps.size(); ++i) {
        const QJsonObject object = steps.at(i).toObject();
        const QString key = object.value(QStringLiteral("op")).toString();
        const QString v1 = object.value(QStringLiteral("value")).toString();
        const QString v2 = object.value(QStringLiteral("value2")).toString();
        if (!operation(key))
            return fail(tr("第 %1 步：不支持的运算「%2」").arg(i + 1).arg(key));
        Step step;
        auto window = [&](int fallback, int lowest, int highest, int *out) {
            double number = 0.0;
            if (!FunctionOperands::parseNumber(v1, &number)) {
                if (fallback <= 0)
                    return false;
                number = fallback;
            }
            const long n = std::lround(number);
            if (fallback > 0) {  // 滑动平均：跟以前一样超出范围时取边界
                *out = int(qBound(long(lowest), n, long(highest)));
                return true;
            }
            if (n < lowest || n > highest)
                return false;
            *out = int(n);
            return true;
        };
        auto stateful = [&](SignalState::Kind kind, int n = 0) {
            step.op = Step::State;
            step.state = int(m_states.size());
            m_states.push_back(std::make_unique<SignalState>(kind, n));
        };
        const auto windowError = [&](int highest) {
            return tr("第 %1 步：%2的点数须为 1～%3 的整数").arg(i + 1).arg(operation(key)->title).arg(highest);
        };
        if (key == QLatin1String("+")) step.op = Step::Add;
        else if (key == QLatin1String("-")) step.op = Step::Sub;
        else if (key == QLatin1String("*")) step.op = Step::Mul;
        else if (key == QLatin1String("/")) step.op = Step::Div;
        else if (key == QLatin1String("pow")) step.op = Step::Pow;
        else if (key == QLatin1String("min")) step.op = Step::Min;
        else if (key == QLatin1String("max")) step.op = Step::Max;
        else if (key == QLatin1String("abs")) step.op = Step::Abs;
        else if (key == QLatin1String("round")) step.op = Step::Round;
        else if (key == QLatin1String("floor")) step.op = Step::Floor;
        else if (key == QLatin1String("ceil")) step.op = Step::Ceil;
        else if (key == QLatin1String("square")) step.op = Step::Square;
        else if (key == QLatin1String("sqrt")) step.op = Step::Sqrt;
        else if (key == QLatin1String("clamp")) step.op = Step::Clamp;
        else if (key == QLatin1String("movingAverage")) {
            int n = 5;
            window(5, 2, 1000, &n);
            stateful(SignalState::Average, n);
        } else if (key == QLatin1String("lowPass")) stateful(SignalState::Smooth);
        else if (key == QLatin1String("highPass")) stateful(SignalState::SmoothHigh);
        else if (key == QLatin1String("lowPassHz")) stateful(SignalState::LowPass);
        else if (key == QLatin1String("highPassHz")) stateful(SignalState::HighPass);
        else if (key == QLatin1String("kalman")) stateful(SignalState::Kalman);
        else if (key == QLatin1String("derivative")) stateful(SignalState::Derivative);
        else if (key == QLatin1String("integral")) stateful(SignalState::Integral);
        else if (key == QLatin1String("accumulate")) stateful(SignalState::Accumulate);
        else {
            static const QHash<QString, SignalState::Kind> windowed{
                {QStringLiteral("rms"), SignalState::Rms},
                {QStringLiteral("windowMax"), SignalState::WindowMax},
                {QStringLiteral("windowMin"), SignalState::WindowMin},
                {QStringLiteral("delay"), SignalState::Delay},
                {QStringLiteral("peakFrequency"), SignalState::PeakFrequency},
                {QStringLiteral("fftAmplitude"), SignalState::FftAmplitude},
            };
            const SignalState::Kind kind = windowed.value(key);
            const bool fft = kind == SignalState::PeakFrequency || kind == SignalState::FftAmplitude;
            const int highest = fft ? SignalState::kMaxFftWindow : SignalState::kMaxWindow;
            int n = 0;
            if (!window(0, fft ? 8 : 1, highest, &n))
                return fail(windowError(highest));
            stateful(kind, n);
            if (kind == SignalState::FftAmplitude)
                step.a = m_operands.add(v2);  // 频率
            m_steps.push_back(step);
            continue;
        }
        const int arguments = operation(key)->arguments;
        if (arguments >= 1 && step.a < 0)
            step.a = m_operands.add(v1);
        if (arguments >= 2)
            step.b = m_operands.add(v2);
        m_steps.push_back(step);
    }

    const QJsonObject condition = graph.value(QStringLiteral("condition")).toObject();
    if (condition.value(QStringLiteral("enabled")).toBool()) {
        static const QStringList compares{QStringLiteral(">"), QStringLiteral(">="), QStringLiteral("<"),
                                          QStringLiteral("<="), QStringLiteral("=="), QStringLiteral("!=")};
        Step step;
        step.op = Step::Condition;
        step.compare = qMax(0, int(compares.indexOf(condition.value(QStringLiteral("op")).toString(QStringLiteral(">")))));
        step.a = m_operands.add(condition.value(QStringLiteral("value")).toString(QStringLiteral("0")));
        step.b = m_operands.add(condition.value(QStringLiteral("true")).toString(QStringLiteral("1")));
        step.c = m_operands.add(condition.value(QStringLiteral("false")).toString(QStringLiteral("0")));
        m_steps.push_back(step);
    }
    m_compiled = true;
    return true;
}

void FunctionGraph::reset()
{
    for (auto &state : m_states)
        state->reset();
    m_lastTime = -1.0;
}

// ---------- 计算 ----------

double FunctionGraph::evaluate(const QHash<QString, int> &columns, const float *row, int rowSize, double time,
                               double rate, const FunctionVariables *variables)
{
    if (!m_compiled)
        return kNaN;
    m_operands.load(columns, row, rowSize, variables);
    double dt = 0.0;
    if (rate > 0)
        dt = 1.0 / rate;
    else if (m_lastTime >= 0 && time > m_lastTime)
        dt = time - m_lastTime;
    m_lastTime = time;
    const double sampleRate = rate > 0 ? rate : (dt > 0 ? 1.0 / dt : 0.0);

    double v = 0.0;
    const double angle = 2.0 * kPi * m_frequency * time + m_phase;
    switch (m_source) {
    case SourceChannel:
    case SourceConstant: v = m_operands.value(m_sourceOperand); break;
    case SourceSine: v = m_amplitude * std::sin(angle); break;
    case SourceSquare: v = m_amplitude * (std::sin(angle) >= 0 ? 1.0 : -1.0); break;
    case SourceTriangle: v = m_amplitude * (2.0 / kPi) * std::asin(std::sin(angle)); break;
    case SourceNoise: v = m_states[0]->step(0.0, m_amplitude, kNaN, dt, sampleRate); break;
    case SourceTime: v = time; break;
    default: break;
    }

    for (const Step &step : m_steps) {
        const double a = step.a >= 0 ? m_operands.value(step.a) : kNaN;
        switch (step.op) {
        case Step::Add: v += a; break;
        case Step::Sub: v -= a; break;
        case Step::Mul: v *= a; break;
        case Step::Div: v /= a; break;
        case Step::Pow: v = std::pow(v, a); break;
        case Step::Min: v = std::fmin(v, a); break;
        case Step::Max: v = std::fmax(v, a); break;
        case Step::Abs: v = std::fabs(v); break;
        case Step::Round: v = std::floor(v + 0.5); break;
        case Step::Floor: v = std::floor(v); break;
        case Step::Ceil: v = std::ceil(v); break;
        case Step::Square: v = v * v; break;
        case Step::Sqrt: v = std::sqrt(v); break;
        case Step::Clamp: v = std::fmin(m_operands.value(step.b), std::fmax(a, v)); break;
        case Step::State: {
            const double b = step.b >= 0 ? m_operands.value(step.b) : kNaN;
            v = m_states[size_t(step.state)]->step(v, a, b, dt, sampleRate);
            break;
        }
        case Step::Condition: {
            bool yes = false;
            switch (step.compare) {
            case 0: yes = v > a; break;
            case 1: yes = v >= a; break;
            case 2: yes = v < a; break;
            case 3: yes = v <= a; break;
            case 4: yes = v == a; break;
            default: yes = v != a; break;
            }
            v = m_operands.value(yes ? step.b : step.c);
            break;
        }
        }
    }
    return v;
}
