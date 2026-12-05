#include "data/formula.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <deque>
#include <limits>
#include <random>

#include "analysis/spectrum.h"
#include "data/pluginregistry.h"

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kPi = 3.14159265358979323846;
constexpr int kMaxWindow = 1 << 20;   // 窗口点数上限(约一百万点)
constexpr int kMaxFftWindow = 65536;

std::atomic<bool> g_jitEnabled{true};

// 信号发生：解释器和 JIT 共用
double waveValue(int kind, const double *args, int count, double time)
{
    const double f = args[0];
    const double amplitude = count > 1 ? args[1] : 1.0;
    const double phase = count > 2 ? args[2] / 360.0 : 0.0;
    const double cycles = f * time + phase;
    const double p = cycles - std::floor(cycles);
    double value = 0.0;
    switch (kind) {
    case 0: value = std::sin(2.0 * kPi * cycles); break;
    case 1: value = p < 0.5 ? 1.0 : -1.0; break;
    case 2: value = p < 0.5 ? 4.0 * p - 1.0 : 3.0 - 4.0 * p; break;
    default: value = 2.0 * p - 1.0; break;
    }
    return amplitude * value;
}

double fmodFn(double a, double b) { return std::fmod(a, b); }
double powFn(double a, double b) { return std::pow(a, b); }

QString tr(const char *text)
{
    return QCoreApplication::translate("FormulaProgram", text);
}

// ---------- 词法 ----------

struct Token
{
    enum Kind { Number, Name, Channel, String, Op, End, Newline };
    Kind kind = End;
    QString text;
    double number = 0.0;
    int line = 1;
};

bool tokenize(const QString &source, std::vector<Token> *tokens, QString *error, int *errorLine)
{
    int line = 1;
    int depth = 0;  // 括号层数
    const int n = int(source.size());
    auto fail = [&](const QString &message) {
        *error = message;
        *errorLine = line;
        return false;
    };
    for (int i = 0; i < n;) {
        const QChar c = source.at(i);
        if (c == QLatin1Char('\n') || c == QLatin1Char(';')) {
            // 括号里、或者行尾是运算符(没写完)时换行不算一条结束
            const bool continued = !tokens->empty() && tokens->back().kind == Token::Op && tokens->back().text != QLatin1String(")");
            if (c == QLatin1Char(';') || (depth == 0 && !continued))
                tokens->push_back({Token::Newline, {}, 0.0, line});
            if (c == QLatin1Char('\n'))
                ++line;
            ++i;
            continue;
        }
        if (c.isSpace()) {
            ++i;
            continue;
        }
        if (c == QLatin1Char('#')) {
            while (i < n && source.at(i) != QLatin1Char('\n'))
                ++i;
            continue;
        }
        if (c.isDigit() || (c == QLatin1Char('.') && i + 1 < n && source.at(i + 1).isDigit())) {
            int j = i;
            double value = 0.0;
            bool ok = false;
            if (c == QLatin1Char('0') && i + 1 < n && (source.at(i + 1) == QLatin1Char('x') || source.at(i + 1) == QLatin1Char('X'))) {
                j = i + 2;
                while (j < n && std::isxdigit(source.at(j).toLatin1()))
                    ++j;
                value = double(source.mid(i + 2, j - i - 2).toULongLong(&ok, 16));
            } else {
                while (j < n && (source.at(j).isDigit() || source.at(j) == QLatin1Char('.')))
                    ++j;
                if (j < n && (source.at(j) == QLatin1Char('e') || source.at(j) == QLatin1Char('E'))) {
                    int k = j + 1;
                    if (k < n && (source.at(k) == QLatin1Char('+') || source.at(k) == QLatin1Char('-')))
                        ++k;
                    if (k < n && source.at(k).isDigit()) {
                        j = k;
                        while (j < n && source.at(j).isDigit())
                            ++j;
                    }
                }
                value = source.mid(i, j - i).toDouble(&ok);
            }
            if (!ok)
                return fail(tr("数字「%1」格式不正确").arg(source.mid(i, j - i)));
            tokens->push_back({Token::Number, source.mid(i, j - i), value, line});
            i = j;
            continue;
        }
        if (c.isLetter() || c == QLatin1Char('_')) {
            int j = i + 1;
            while (j < n && (source.at(j).isLetterOrNumber() || source.at(j) == QLatin1Char('_')))
                ++j;
            tokens->push_back({Token::Name, source.mid(i, j - i), 0.0, line});
            i = j;
            continue;
        }
        if (c == QLatin1Char('[')) {
            const int close = source.indexOf(QLatin1Char(']'), i + 1);
            const int newline = source.indexOf(QLatin1Char('\n'), i + 1);
            if (close < 0 || (newline >= 0 && newline < close))
                return fail(tr("通道名缺少右方括号 ]"));
            const QString name = source.mid(i + 1, close - i - 1).trimmed();
            if (name.isEmpty())
                return fail(tr("方括号里没有写通道名"));
            tokens->push_back({Token::Channel, name, 0.0, line});
            i = close + 1;
            continue;
        }
        if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
            int j = i + 1;
            QString text;
            while (j < n && source.at(j) != c && source.at(j) != QLatin1Char('\n')) {
                if (source.at(j) == QLatin1Char('\\') && j + 1 < n) {
                    ++j;
                }
                text += source.at(j);
                ++j;
            }
            if (j >= n || source.at(j) != c)
                return fail(tr("文字缺少结束引号"));
            tokens->push_back({Token::String, text, 0.0, line});
            i = j + 1;
            continue;
        }
        static const QStringList twoChar = {QStringLiteral("<="), QStringLiteral(">="), QStringLiteral("=="),
                                            QStringLiteral("!="), QStringLiteral("&&"), QStringLiteral("||")};
        const QString two = source.mid(i, 2);
        if (twoChar.contains(two)) {
            tokens->push_back({Token::Op, two, 0.0, line});
            i += 2;
            continue;
        }
        static const QString single = QStringLiteral("+-*/%^<>!?:,()=");
        if (single.contains(c)) {
            if (c == QLatin1Char('('))
                ++depth;
            else if (c == QLatin1Char(')'))
                depth = qMax(0, depth - 1);
            tokens->push_back({Token::Op, QString(c), 0.0, line});
            ++i;
            continue;
        }
        return fail(tr("无法识别的字符「%1」").arg(c));
    }
    tokens->push_back({Token::Newline, {}, 0.0, line});
    tokens->push_back({Token::End, {}, 0.0, line});
    return true;
}

// ---------- 语法树 ----------

struct Node
{
    enum Kind { Number, Name, Channel, String, Unary, Binary, Ternary, Call };
    Kind kind = Number;
    double number = 0.0;
    QString text;  // 名字 / 通道 / 文字 / 运算符 / 函数名
    std::vector<std::unique_ptr<Node>> children;
    int line = 1;
};
using NodePtr = std::unique_ptr<Node>;

class Parser
{
public:
    Parser(const std::vector<Token> &tokens, QString *error, int *line)
        : m_tokens(tokens), m_error(error), m_line(line)
    {
    }

    const Token &peek(int ahead = 0) const { return m_tokens[qMin(m_pos + ahead, int(m_tokens.size()) - 1)]; }
    bool isOp(const QString &op, int ahead = 0) const
    {
        const Token &t = peek(ahead);
        return t.kind == Token::Op && t.text == op;
    }
    const Token &next() { return m_tokens[m_pos < int(m_tokens.size()) - 1 ? m_pos++ : m_pos]; }
    bool failed() const { return !m_error->isEmpty(); }
    NodePtr fail(const QString &message, int line)
    {
        if (m_error->isEmpty()) {
            *m_error = message;
            *m_line = line;
        }
        return nullptr;
    }
    int position() const { return m_pos; }
    void setPosition(int pos) { m_pos = pos; }

    NodePtr expression() { return ternary(); }

private:
    NodePtr make(Node::Kind kind, const QString &text, int line)
    {
        auto node = std::make_unique<Node>();
        node->kind = kind;
        node->text = text;
        node->line = line;
        return node;
    }

    NodePtr ternary()
    {
        NodePtr condition = binary(0);
        if (!condition || !isOp(QStringLiteral("?")))
            return condition;
        const int line = next().line;
        NodePtr a = ternary();
        if (!a)
            return nullptr;
        if (!isOp(QStringLiteral(":")))
            return fail(tr("条件表达式缺少「:」"), peek().line);
        next();
        NodePtr b = ternary();
        if (!b)
            return nullptr;
        NodePtr node = make(Node::Ternary, {}, line);
        node->children.push_back(std::move(condition));
        node->children.push_back(std::move(a));
        node->children.push_back(std::move(b));
        return node;
    }

    // 优先级从低到高
    static int level(const QString &op)
    {
        if (op == QLatin1String("||")) return 1;
        if (op == QLatin1String("&&")) return 2;
        if (op == QLatin1String("==") || op == QLatin1String("!=")) return 3;
        if (op == QLatin1String("<") || op == QLatin1String("<=") || op == QLatin1String(">") || op == QLatin1String(">="))
            return 4;
        if (op == QLatin1String("+") || op == QLatin1String("-")) return 5;
        if (op == QLatin1String("*") || op == QLatin1String("/") || op == QLatin1String("%")) return 6;
        return 0;
    }

    NodePtr binary(int minLevel)
    {
        NodePtr left = unary();
        while (left) {
            const Token &t = peek();
            const int lv = t.kind == Token::Op ? level(t.text) : 0;
            if (lv == 0 || lv <= minLevel)
                break;
            const Token op = next();
            NodePtr right = binary(lv);
            if (!right)
                return nullptr;
            NodePtr node = make(Node::Binary, op.text, op.line);
            node->children.push_back(std::move(left));
            node->children.push_back(std::move(right));
            left = std::move(node);
        }
        return left;
    }

    NodePtr unary()
    {
        if (isOp(QStringLiteral("-")) || isOp(QStringLiteral("+")) || isOp(QStringLiteral("!"))) {
            const Token op = next();
            NodePtr operand = unary();
            if (!operand)
                return nullptr;
            if (op.text == QLatin1String("+"))
                return operand;
            NodePtr node = make(Node::Unary, op.text, op.line);
            node->children.push_back(std::move(operand));
            return node;
        }
        return power();
    }

    NodePtr power()
    {
        NodePtr base = primary();
        if (!base || !isOp(QStringLiteral("^")))
            return base;
        const int line = next().line;
        NodePtr exponent = unary();  // 右结合：2^3^2 = 2^9；-2^2 = -4
        if (!exponent)
            return nullptr;
        NodePtr node = make(Node::Binary, QStringLiteral("^"), line);
        node->children.push_back(std::move(base));
        node->children.push_back(std::move(exponent));
        return node;
    }

    NodePtr primary()
    {
        const Token &t = peek();
        switch (t.kind) {
        case Token::Number: {
            NodePtr node = make(Node::Number, t.text, t.line);
            node->number = t.number;
            next();
            return node;
        }
        case Token::String: {
            NodePtr node = make(Node::String, t.text, t.line);
            next();
            return node;
        }
        case Token::Channel: {
            NodePtr node = make(Node::Channel, t.text, t.line);
            next();
            return node;
        }
        case Token::Name: {
            const Token name = next();
            if (!isOp(QStringLiteral("(")))
                return make(Node::Name, name.text, name.line);
            next();
            NodePtr call = make(Node::Call, name.text, name.line);
            if (!isOp(QStringLiteral(")"))) {
                while (true) {
                    NodePtr arg = expression();
                    if (!arg)
                        return nullptr;
                    call->children.push_back(std::move(arg));
                    if (isOp(QStringLiteral(","))) {
                        next();
                        continue;
                    }
                    break;
                }
            }
            if (!isOp(QStringLiteral(")")))
                return fail(tr("函数 %1 缺少右括号").arg(name.text), peek().line);
            next();
            return call;
        }
        case Token::Op:
            if (t.text == QLatin1String("(")) {
                next();
                NodePtr inner = expression();
                if (!inner)
                    return nullptr;
                if (!isOp(QStringLiteral(")")))
                    return fail(tr("缺少右括号"), peek().line);
                next();
                return inner;
            }
            return fail(tr("此处不应出现「%1」").arg(t.text), t.line);
        case Token::Newline:
        case Token::End:
            break;
        }
        return fail(tr("公式不完整"), t.line);
    }

    const std::vector<Token> &m_tokens;
    int m_pos = 0;
    QString *m_error;
    int *m_line;
};

// ---------- 函数表 ----------

using Fn1 = double (*)(double);
using Fn2 = double (*)(double, double);

double sgn(double x) { return x > 0 ? 1.0 : (x < 0 ? -1.0 : x); }
double deg(double x) { return x * 180.0 / kPi; }
double rad(double x) { return x * kPi / 180.0; }
double fround(double x) { return std::round(x); }

const QHash<QString, Fn1> &math1()
{
    static const QHash<QString, Fn1> table = {
        {QStringLiteral("abs"), static_cast<Fn1>(std::fabs)},   {QStringLiteral("sqrt"), static_cast<Fn1>(std::sqrt)},
        {QStringLiteral("exp"), static_cast<Fn1>(std::exp)},    {QStringLiteral("ln"), static_cast<Fn1>(std::log)},
        {QStringLiteral("log10"), static_cast<Fn1>(std::log10)}, {QStringLiteral("log2"), static_cast<Fn1>(std::log2)},
        {QStringLiteral("sin"), static_cast<Fn1>(std::sin)},    {QStringLiteral("cos"), static_cast<Fn1>(std::cos)},
        {QStringLiteral("tan"), static_cast<Fn1>(std::tan)},    {QStringLiteral("asin"), static_cast<Fn1>(std::asin)},
        {QStringLiteral("acos"), static_cast<Fn1>(std::acos)},  {QStringLiteral("atan"), static_cast<Fn1>(std::atan)},
        {QStringLiteral("round"), fround},                      {QStringLiteral("floor"), static_cast<Fn1>(std::floor)},
        {QStringLiteral("ceil"), static_cast<Fn1>(std::ceil)},  {QStringLiteral("trunc"), static_cast<Fn1>(std::trunc)},
        {QStringLiteral("sign"), sgn},                          {QStringLiteral("deg"), deg},
        {QStringLiteral("rad"), rad},
    };
    return table;
}

const QHash<QString, Fn2> &math2()
{
    static const QHash<QString, Fn2> table = {
        {QStringLiteral("atan2"), static_cast<Fn2>(std::atan2)},
        {QStringLiteral("pow"), static_cast<Fn2>(std::pow)},
        {QStringLiteral("hypot"), static_cast<Fn2>(std::hypot)},
        {QStringLiteral("mod"), static_cast<Fn2>(std::fmod)},
    };
    return table;
}

}  // namespace

// ---------- 指令和状态 ----------

struct FormulaProgram::Instruction
{
    enum Op {
        Const, Channel, Local, Store, Time, Frame, Rate, Var,
        Neg, Not, Add, Sub, Mul, Div, Mod, Pow, Lt, Le, Gt, Ge, Eq, Ne, And, Or,
        Select, Math1, Math2, Min, Max, Clamp,
        Wave,      // a：0 正弦 1 方波 2 三角波 3 锯齿波；b：参数个数
        Stateful,  // a：状态编号；b：参数个数
        PluginRun, PluginResult,  // a：插件编号；b：输入个数 / 第几个结果
    };
    Op op = Const;
    int a = 0;
    int b = 0;
    double value = 0.0;
    Fn1 f1 = nullptr;
    Fn2 f2 = nullptr;
};

struct FormulaProgram::State
{
    enum Kind { Lowpass, Highpass, Smooth, SmoothHigh, Avg, Rms, WindowMax, WindowMin, Delay, Diff, Integral, Sum, Kalman, PeakFreq, FftAmp, Noise };
    Kind kind = Lowpass;
    int n = 0;
    std::vector<double> buffer;
    int pos = 0;
    int count = 0;
    int sinceExact = 0;
    double sum = 0.0;
    double y = 0.0;
    double prev = 0.0;
    double p = 1.0;
    bool started = false;
    qint64 index = 0;
    std::deque<std::pair<qint64, double>> extreme;
    std::mt19937 rng{12345u};
    int sinceFft = 0;
    Spectrum::Result spectrum;
    std::vector<float> samples;  // 算频谱时按时间顺序排好的窗口
    double peak = kNaN;

    void reset()
    {
        std::fill(buffer.begin(), buffer.end(), 0.0);
        pos = count = sinceExact = sinceFft = 0;
        sum = y = prev = 0.0;
        p = 1.0;
        started = false;
        index = 0;
        extreme.clear();
        rng.seed(12345u);
        spectrum = {};
        peak = kNaN;
    }

    // 窗口：放进一个点
    void push(double x)
    {
        buffer[pos] = x;
        pos = (pos + 1) % n;
        count = qMin(count + 1, n);
    }

    double step(const double *args, int argc, double dt, double sampleRate)
    {
        const double x = argc > 0 ? args[0] : 0.0;
        if (kind != Noise && std::isnan(x))  // 没有值的帧不进状态，输出沿用
            return current();
        switch (kind) {
        case Lowpass: {
            const double fc = args[1];
            if (!started) {
                y = x;
                started = true;
            } else if (dt > 0 && fc > 0) {
                const double rc = 1.0 / (2.0 * kPi * fc);
                y += dt / (rc + dt) * (x - y);
            }
            return y;
        }
        case Highpass: {
            const double fc = args[1];
            if (!started) {
                y = 0.0;
                prev = x;
                started = true;
                return y;
            }
            if (dt > 0 && fc > 0) {
                const double rc = 1.0 / (2.0 * kPi * fc);
                y = rc / (rc + dt) * (y + x - prev);
            }
            prev = x;
            return y;
        }
        case Smooth: {  // 按系数平滑：y += a(x - y)，a 越小越平滑
            const double a = qBound(0.0, args[1], 1.0);
            if (!started) {
                y = x;
                started = true;
            } else if (!std::isnan(a)) {
                y += a * (x - y);
            }
            return y;
        }
        case SmoothHigh: {  // 按系数高通：y = a(y + x - 上一个 x)
            const double a = qBound(0.0, args[1], 1.0);
            if (!started) {
                started = true;
                y = 0.0;
            } else if (!std::isnan(a)) {
                y = a * (y + x - prev);
            }
            prev = x;
            return y;
        }
        case Avg:
        case Rms: {
            const double v = kind == Rms ? x * x : x;
            if (count == n)
                sum -= buffer[pos];
            push(v);
            sum += v;
            if (++sinceExact >= n) {  // 每满一圈重新求和，累加误差不会越积越大
                sinceExact = 0;
                sum = 0.0;
                for (int i = 0; i < count; ++i)
                    sum += buffer[i];
            }
            started = true;
            return current();
        }
        case WindowMax:
        case WindowMin: {
            while (!extreme.empty() && (kind == WindowMax ? extreme.back().second <= x : extreme.back().second >= x))
                extreme.pop_back();
            extreme.emplace_back(index, x);
            while (extreme.front().first <= index - n)
                extreme.pop_front();
            ++index;
            started = true;
            return extreme.front().second;
        }
        case Delay: {
            const double out = count == n ? buffer[pos] : (count > 0 ? buffer[0] : x);
            push(x);
            started = true;
            y = out;
            return out;
        }
        case Diff: {
            if (!started) {
                started = true;
                prev = x;
                y = 0.0;
                return y;
            }
            if (dt > 0)
                y = (x - prev) / dt;
            prev = x;
            return y;
        }
        case Integral: {
            if (!started) {
                started = true;
                prev = x;
                y = 0.0;
                return y;
            }
            y += (x + prev) * 0.5 * dt;
            prev = x;
            return y;
        }
        case Sum:
            started = true;
            y += x;
            return y;
        case Kalman: {
            const double q = argc > 1 ? args[1] : 1e-3;
            const double r = argc > 2 ? args[2] : 0.1;
            if (!started) {
                started = true;
                y = x;
                p = 1.0;
                return y;
            }
            p += q;
            const double k = (p + r) != 0.0 ? p / (p + r) : 0.0;
            y += k * (x - y);
            p *= 1.0 - k;
            return y;
        }
        case PeakFreq:
        case FftAmp: {
            push(x);
            started = true;
            const int hop = qMax(1, n / 8);  // 每进来 1/8 窗口重算一次频谱，中间沿用
            if (count == n && (++sinceFft >= hop || spectrum.sampleCount == 0)) {
                sinceFft = 0;
                samples.resize(static_cast<size_t>(n));
                for (int i = 0; i < n; ++i)
                    samples[static_cast<size_t>(i)] = float(buffer[(pos + i) % n]);
                spectrum = Spectrum::compute(samples, sampleRate);
                const Spectrum::Peak found = Spectrum::findPeak(spectrum);
                peak = found.amplitude > 0 ? found.frequency : kNaN;
            }
            if (kind == PeakFreq)
                return peak;
            if (spectrum.sampleCount == 0 || spectrum.binHz <= 0 || spectrum.amplitude.empty())
                return kNaN;
            const double f = argc > 1 ? args[1] : 0.0;
            const long bin = std::lround(f / spectrum.binHz);
            return bin >= 0 && bin < long(spectrum.amplitude.size()) ? double(spectrum.amplitude[size_t(bin)]) : kNaN;
        }
        case Noise: {
            const double amplitude = argc > 0 ? args[0] : 1.0;
            std::uniform_real_distribution<double> uniform(-1.0, 1.0);
            return amplitude * uniform(rng);
        }
        }
        return kNaN;
    }

    // 收到没有值的帧时输出什么：上一次的结果(还没开始时没有值)
    double current() const
    {
        if (!started)
            return kNaN;
        switch (kind) {
        case Avg:
            return count > 0 ? sum / count : kNaN;
        case Rms:
            return count > 0 ? std::sqrt(qMax(0.0, sum) / count) : kNaN;
        case WindowMax:
        case WindowMin:
            return extreme.empty() ? kNaN : extreme.front().second;
        case PeakFreq:
            return peak;
        case FftAmp:
            return kNaN;
        default:
            return y;
        }
    }
};

struct FormulaProgram::Plugin
{
    std::unique_ptr<VelixProcessor> processor;
    QList<double> inputs;
    QList<double> results;
};

// ---------- 编译 ----------

namespace {

struct StatefulSpec
{
    FormulaProgram::State::Kind kind;
    int minArgs;
    int maxArgs;
    int windowArg;  // 第几个参数是窗口点数(必须写数字，不进栈)；-1 = 没有
};

const QHash<QString, StatefulSpec> &statefulTable()
{
    using K = FormulaProgram::State;
    static const QHash<QString, StatefulSpec> table = {
        {QStringLiteral("lowpass"), {K::Lowpass, 2, 2, -1}},
        {QStringLiteral("highpass"), {K::Highpass, 2, 2, -1}},
        {QStringLiteral("smooth"), {K::Smooth, 2, 2, -1}},
        {QStringLiteral("smoothhp"), {K::SmoothHigh, 2, 2, -1}},
        {QStringLiteral("avg"), {K::Avg, 2, 2, 1}},
        {QStringLiteral("rms"), {K::Rms, 2, 2, 1}},
        {QStringLiteral("wmax"), {K::WindowMax, 2, 2, 1}},
        {QStringLiteral("wmin"), {K::WindowMin, 2, 2, 1}},
        {QStringLiteral("delay"), {K::Delay, 2, 2, 1}},
        {QStringLiteral("diff"), {K::Diff, 1, 1, -1}},
        {QStringLiteral("integral"), {K::Integral, 1, 1, -1}},
        {QStringLiteral("sum"), {K::Sum, 1, 1, -1}},
        {QStringLiteral("kalman"), {K::Kalman, 1, 3, -1}},
        {QStringLiteral("peakfreq"), {K::PeakFreq, 2, 2, 1}},
        {QStringLiteral("fftamp"), {K::FftAmp, 3, 3, 1}},
        {QStringLiteral("noise"), {K::Noise, 0, 1, -1}},
    };
    return table;
}

const QHash<QString, int> &waveTable()
{
    static const QHash<QString, int> table = {
        {QStringLiteral("sine"), 0}, {QStringLiteral("square"), 1},
        {QStringLiteral("triangle"), 2}, {QStringLiteral("sawtooth"), 3},
    };
    return table;
}

class Compiler
{
public:
    using Instruction = FormulaProgram::Instruction;

    std::vector<Instruction> code;
    QHash<QString, int> locals;       // 名字 → 中间量编号(赋过值以后才算)
    QStringList channels;
    QStringList variables;
    std::vector<std::unique_ptr<FormulaProgram::State>> states;
    std::vector<std::unique_ptr<FormulaProgram::Plugin>> plugins;
    int depth = 0;
    int maxDepth = 0;
    QString error;
    int errorLine = 0;

    bool fail(const QString &message, int line)
    {
        if (error.isEmpty()) {
            error = message;
            errorLine = line;
        }
        return false;
    }

    void add(Instruction in, int stackChange)
    {
        code.push_back(in);
        depth += stackChange;
        maxDepth = qMax(maxDepth, depth);
    }

    int localSlot(const QString &name)
    {
        auto it = locals.find(name);
        if (it != locals.end())
            return it.value();
        const int slot = int(locals.size());
        locals.insert(name, slot);
        return slot;
    }

    void pushChannel(const QString &name)
    {
        int index = int(channels.indexOf(name));
        if (index < 0) {
            index = int(channels.size());
            channels.append(name);
        }
        Instruction in;
        in.op = Instruction::Channel;
        in.a = index;
        add(in, 1);
    }

    bool expression(const Node &node)
    {
        Instruction in;
        switch (node.kind) {
        case Node::Number:
            in.op = Instruction::Const;
            in.value = node.number;
            add(in, 1);
            return true;
        case Node::String:
            return fail(tr("文字只能用在 var() 和 plugin() 的参数里"), node.line);
        case Node::Channel:
            pushChannel(node.text);
            return true;
        case Node::Name: {
            if (locals.contains(node.text)) {
                in.op = Instruction::Local;
                in.a = locals.value(node.text);
                add(in, 1);
                return true;
            }
            if (node.text == QLatin1String("pi") || node.text == QLatin1String("e")) {
                in.op = Instruction::Const;
                in.value = node.text == QLatin1String("pi") ? kPi : std::exp(1.0);
                add(in, 1);
                return true;
            }
            if (node.text == QLatin1String("t") || node.text == QLatin1String("frame") || node.text == QLatin1String("rate")) {
                in.op = node.text == QLatin1String("t") ? Instruction::Time
                      : node.text == QLatin1String("frame") ? Instruction::Frame : Instruction::Rate;
                add(in, 1);
                return true;
            }
            pushChannel(node.text);
            return true;
        }
        case Node::Unary:
            if (!expression(*node.children[0]))
                return false;
            in.op = node.text == QLatin1String("-") ? Instruction::Neg : Instruction::Not;
            add(in, 0);
            return true;
        case Node::Binary: {
            if (!expression(*node.children[0]) || !expression(*node.children[1]))
                return false;
            static const QHash<QString, Instruction::Op> ops = {
                {QStringLiteral("+"), Instruction::Add}, {QStringLiteral("-"), Instruction::Sub},
                {QStringLiteral("*"), Instruction::Mul}, {QStringLiteral("/"), Instruction::Div},
                {QStringLiteral("%"), Instruction::Mod}, {QStringLiteral("^"), Instruction::Pow},
                {QStringLiteral("<"), Instruction::Lt},  {QStringLiteral("<="), Instruction::Le},
                {QStringLiteral(">"), Instruction::Gt},  {QStringLiteral(">="), Instruction::Ge},
                {QStringLiteral("=="), Instruction::Eq}, {QStringLiteral("!="), Instruction::Ne},
                {QStringLiteral("&&"), Instruction::And}, {QStringLiteral("||"), Instruction::Or},
            };
            in.op = ops.value(node.text);
            add(in, -1);
            return true;
        }
        case Node::Ternary:
            // 三个都算(没有跳转，滤波这类函数在两个分支里都照常更新状态)
            for (const NodePtr &child : node.children) {
                if (!expression(*child))
                    return false;
            }
            in.op = Instruction::Select;
            add(in, -2);
            return true;
        case Node::Call:
            return call(node);
        }
        return false;
    }

    bool arguments(const Node &node, int skip = -1)
    {
        for (int i = 0; i < int(node.children.size()); ++i) {
            if (i != skip && !expression(*node.children[size_t(i)]))
                return false;
        }
        return true;
    }

    bool call(const Node &node)
    {
        const QString &name = node.text;
        const int argc = int(node.children.size());
        Instruction in;
        auto argCount = [&](int min, int max) {
            if (argc >= min && argc <= max)
                return true;
            if (min == max)
                return fail(tr("函数 %1 需要 %2 个参数").arg(name).arg(min), node.line);
            return fail(tr("函数 %1 需要 %2 ~ %3 个参数").arg(name).arg(min).arg(max), node.line);
        };
        if (auto f = math1().value(name, nullptr)) {
            if (!argCount(1, 1) || !arguments(node))
                return false;
            in.op = Instruction::Math1;
            in.f1 = f;
            add(in, 0);
            return true;
        }
        if (auto f = math2().value(name, nullptr)) {
            if (!argCount(2, 2) || !arguments(node))
                return false;
            in.op = Instruction::Math2;
            in.f2 = f;
            add(in, -1);
            return true;
        }
        if (name == QLatin1String("min") || name == QLatin1String("max")) {
            if (!argCount(2, 64) || !arguments(node))
                return false;
            in.op = name == QLatin1String("min") ? Instruction::Min : Instruction::Max;
            in.b = argc;
            add(in, 1 - argc);
            return true;
        }
        if (name == QLatin1String("clamp")) {
            if (!argCount(3, 3) || !arguments(node))
                return false;
            in.op = Instruction::Clamp;
            add(in, -2);
            return true;
        }
        if (name == QLatin1String("if")) {
            if (!argCount(3, 3) || !arguments(node))
                return false;
            in.op = Instruction::Select;
            add(in, -2);
            return true;
        }
        if (name == QLatin1String("var")) {
            if (!argCount(1, 1))
                return false;
            if (node.children[0]->kind != Node::String)
                return fail(tr("var() 的参数要写变量名，例如 var(\"阈值\")"), node.line);
            const QString variable = node.children[0]->text;
            int index = int(variables.indexOf(variable));
            if (index < 0) {
                index = int(variables.size());
                variables.append(variable);
            }
            in.op = Instruction::Var;
            in.a = index;
            add(in, 1);
            return true;
        }
        if (waveTable().contains(name)) {
            if (!argCount(1, 3) || !arguments(node))
                return false;
            in.op = Instruction::Wave;
            in.a = waveTable().value(name);
            in.b = argc;
            add(in, 1 - argc);
            return true;
        }
        if (statefulTable().contains(name)) {
            const StatefulSpec spec = statefulTable().value(name);
            if (!argCount(spec.minArgs, spec.maxArgs))
                return false;
            auto state = std::make_unique<FormulaProgram::State>();
            state->kind = spec.kind;
            if (spec.windowArg >= 0) {
                const Node &window = *node.children[size_t(spec.windowArg)];
                const bool fft = spec.kind == FormulaProgram::State::PeakFreq || spec.kind == FormulaProgram::State::FftAmp;
                const int limit = fft ? kMaxFftWindow : kMaxWindow;
                if (window.kind != Node::Number || window.number != std::floor(window.number)
                    || window.number < (fft ? 8 : 1) || window.number > limit)
                    return fail(tr("函数 %1 的点数要写成 %2 ~ %3 之间的整数").arg(name).arg(fft ? 8 : 1).arg(limit),
                                node.line);
                state->n = int(window.number);
                state->buffer.assign(size_t(state->n), 0.0);
            }
            if (!arguments(node, spec.windowArg))
                return false;
            const int pushed = argc - (spec.windowArg >= 0 ? 1 : 0);
            in.op = Instruction::Stateful;
            in.a = int(states.size());
            in.b = pushed;
            states.push_back(std::move(state));
            add(in, 1 - pushed);
            return true;
        }
        if (name == QLatin1String("plugin"))
            return fail(tr("plugin() 只能单独写在等号右边，例如 x, v = plugin(\"类型\", 输入)"), node.line);
        return fail(tr("没有函数 %1").arg(name), node.line);
    }

    // x, v = plugin("类型", '{参数}', 输入…)
    bool pluginCall(const Node &node, const QStringList &targets)
    {
        if (node.children.empty() || node.children[0]->kind != Node::String)
            return fail(tr("plugin() 的第一个参数要写插件类型，例如 plugin(\"kalman2\", x)"), node.line);
        const QString type = node.children[0]->text;
        const VelixProcessorPlugin *factory = PluginRegistry::processor(type);
        if (!factory)
            return fail(tr("未安装信号处理插件「%1」").arg(type), node.line);
        int first = 1;
        QJsonObject params;
        if (node.children.size() > 1 && node.children[1]->kind == Node::String) {
            QJsonParseError parseError;
            const QJsonDocument document = QJsonDocument::fromJson(node.children[1]->text.toUtf8(), &parseError);
            if (parseError.error != QJsonParseError::NoError || !document.isObject())
                return fail(tr("plugin() 的参数要写成 JSON 对象，例如 '{\"q\": 0.01}'"), node.line);
            params = document.object();
            first = 2;
        }
        auto plugin = std::make_unique<FormulaProgram::Plugin>();
        plugin->processor.reset(factory->create(params));
        if (!plugin->processor)
            return fail(tr("信号处理插件「%1」创建失败(参数不正确)").arg(type), node.line);
        const int inputs = int(node.children.size()) - first;
        for (int i = first; i < int(node.children.size()); ++i) {
            if (!expression(*node.children[size_t(i)]))
                return false;
        }
        plugin->inputs = QList<double>(inputs, 0.0);
        const int index = int(plugins.size());
        plugins.push_back(std::move(plugin));
        Instruction run;
        run.op = Instruction::PluginRun;
        run.a = index;
        run.b = inputs;
        add(run, -inputs);
        for (int k = 0; k < targets.size(); ++k) {
            Instruction result;
            result.op = Instruction::PluginResult;
            result.a = index;
            result.b = k;
            add(result, 1);
            store(targets.at(k));
        }
        return true;
    }

    void store(const QString &target)
    {
        Instruction in;
        in.op = Instruction::Store;
        in.a = localSlot(target);
        add(in, -1);
    }
};

}  // namespace

FormulaProgram::FormulaProgram() = default;
FormulaProgram::~FormulaProgram() = default;

bool FormulaProgram::compile(const QString &source, const QStringList &outputKeys, QString *error, int *line)
{
    m_code.clear();
    m_jit.clear();  // 机器码里记着状态、插件的地址：先扔掉
    m_states.clear();
    m_plugins.clear();
    m_outputs.clear();
    m_channelNames.clear();
    m_variableNames.clear();
    m_bound = false;
    m_variablesBound = false;
    m_lastTime = -1.0;

    QString message;
    int errorLine = 0;
    auto finish = [&](bool ok) {
        if (!ok) {
            m_code.clear();
            m_states.clear();
            m_plugins.clear();
            m_outputs.clear();
            if (error)
                *error = errorLine > 0 ? tr("第 %1 行：%2").arg(errorLine).arg(message) : message;
            if (line)
                *line = errorLine;
        } else {
            if (error)
                error->clear();
            if (line)
                *line = 0;
        }
        return ok;
    };

    std::vector<Token> tokens;
    if (!tokenize(source, &tokens, &message, &errorLine))
        return finish(false);

    Compiler compiler;
    Parser parser(tokens, &message, &errorLine);
    QStringList assigned;
    struct Bare
    {
        size_t codeEnd;
        int line;
        bool justName;  // 只写了一个名字(比如最后一行写 value)
    };
    std::vector<Bare> bare;  // 没写等号的公式(只有一路输出时当作那一路)
    while (parser.peek().kind != Token::End) {
        if (parser.peek().kind == Token::Newline) {
            parser.next();
            continue;
        }
        const int statementLine = parser.peek().line;
        // 看是不是「名字(, 名字)* =」开头
        QStringList targets;
        const int start = parser.position();
        while (parser.peek().kind == Token::Name) {
            targets.append(parser.next().text);
            if (parser.isOp(QStringLiteral(","))) {
                parser.next();
                continue;
            }
            break;
        }
        const bool isAssignment = !targets.isEmpty() && parser.isOp(QStringLiteral("="));
        if (isAssignment) {
            parser.next();
        } else {
            targets.clear();
            parser.setPosition(start);
        }
        NodePtr node = parser.expression();
        if (!node)
            return finish(false);
        if (parser.peek().kind != Token::Newline) {
            message = parser.peek().kind == Token::Op && parser.peek().text == QLatin1String("=")
                          ? tr("等号左边只能写名字")
                          : tr("此处不应出现「%1」").arg(parser.peek().text);
            errorLine = parser.peek().line;
            return finish(false);
        }
        const bool isPlugin = node->kind == Node::Call && node->text == QLatin1String("plugin");
        if (isPlugin) {
            if (targets.isEmpty()) {
                message = tr("plugin() 的结果要赋给名字，例如 x, v = plugin(\"类型\", 输入)");
                errorLine = statementLine;
                return finish(false);
            }
            if (!compiler.pluginCall(*node, targets)) {
                message = compiler.error;
                errorLine = compiler.errorLine;
                return finish(false);
            }
        } else {
            if (targets.size() > 1) {
                message = tr("只有 plugin() 能同时赋给多个名字");
                errorLine = statementLine;
                return finish(false);
            }
            if (!compiler.expression(*node)) {
                message = compiler.error;
                errorLine = compiler.errorLine;
                return finish(false);
            }
            if (targets.isEmpty())
                bare.push_back({compiler.code.size(), statementLine, node->kind == Node::Name});
            else
                compiler.store(targets.first());
        }
        assigned += targets;
    }

    // 没写等号的公式：只有一路输出、且这一路没赋过值时，最后一行就是它。
    // 赋过值的，最后一行只写一个名字也行(图形编辑器生成的：value = …，最后一行 value)
    if (!bare.empty()) {
        const bool usable = outputKeys.size() == 1 && bare.size() == 1
                            && bare.front().codeEnd == compiler.code.size()
                            && (!assigned.contains(outputKeys.first()) || bare.front().justName);
        if (!usable) {
            message = outputKeys.size() == 1 ? tr("此行没有赋值，请写成「%1 = 公式」").arg(outputKeys.first())
                                             : tr("此行没有赋值，多路输出时每行要写成「输出名 = 公式」");
            errorLine = bare.front().line;
            return finish(false);
        }
        compiler.store(outputKeys.first());
        assigned.append(outputKeys.first());
    }

    for (const QString &key : outputKeys) {
        if (!compiler.locals.contains(key)) {
            message = tr("输出「%1」没有赋值").arg(key);
            errorLine = 0;
            return finish(false);
        }
        m_outputs.push_back(compiler.locals.value(key));
    }
    if (outputKeys.isEmpty()) {
        message = tr("至少需要一路输出");
        return finish(false);
    }

    m_code = std::move(compiler.code);
    m_states = std::move(compiler.states);
    m_plugins = std::move(compiler.plugins);
    m_channelNames = compiler.channels;
    m_variableNames = compiler.variables;
    m_stack.assign(size_t(qMax(1, compiler.maxDepth)), 0.0);
    m_locals.assign(size_t(compiler.locals.size()), kNaN);
    m_channelColumns.assign(size_t(m_channelNames.size()), -1);
    m_channelValues.assign(size_t(m_channelNames.size()), 0.0);
    m_variableValues.assign(size_t(m_variableNames.size()), kNaN);
    buildJit();
    return finish(true);
}

namespace {
// JIT 调用的外部实现(有状态函数、插件、信号发生)。data 指向状态 / 插件
double jitWave(const FormulaJit::Op *op, const double *args, const FormulaJit::Context *context)
{
    return waveValue(op->a, args, op->b, context->time);
}

double jitStateful(const FormulaJit::Op *op, const double *args, const FormulaJit::Context *context)
{
    return static_cast<FormulaProgram::State *>(op->data)->step(args, op->b, context->dt, context->rate);
}

double jitPluginRun(const FormulaJit::Op *op, const double *args, const FormulaJit::Context *)
{
    auto *plugin = static_cast<FormulaProgram::Plugin *>(op->data);
    for (int i = 0; i < op->b; ++i)
        plugin->inputs[i] = args[i];
    plugin->results = plugin->processor->process(plugin->inputs);
    return 0.0;
}

double jitPluginResult(const FormulaJit::Op *op, const double *, const FormulaJit::Context *)
{
    const auto *plugin = static_cast<const FormulaProgram::Plugin *>(op->data);
    return op->a < plugin->results.size() ? plugin->results.at(op->a) : kNaN;
}
} // namespace

void FormulaProgram::setJitEnabled(bool enabled)
{
    g_jitEnabled = enabled;
}

bool FormulaProgram::jitEnabled()
{
    return g_jitEnabled;
}

void FormulaProgram::buildJit()
{
    m_jit.clear();
    if (!g_jitEnabled || !FormulaJit::Program::available())
        return;
    using J = FormulaJit::Op;
    std::vector<J> ops;
    ops.reserve(m_code.size());
    for (const Instruction &in : m_code) {
        J op;
        op.a = in.a;
        op.b = in.b;
        op.value = in.value;
        switch (in.op) {
        case Instruction::Const: op.kind = J::Const; break;
        case Instruction::Channel: op.kind = J::Channel; break;
        case Instruction::Local: op.kind = J::Local; break;
        case Instruction::Store: op.kind = J::Store; break;
        case Instruction::Time: op.kind = J::Time; break;
        case Instruction::Frame: op.kind = J::Frame; break;
        case Instruction::Rate: op.kind = J::Rate; break;
        case Instruction::Var: op.kind = J::Var; break;
        case Instruction::Neg: op.kind = J::Neg; break;
        case Instruction::Not: op.kind = J::Not; break;
        case Instruction::Add: op.kind = J::Add; break;
        case Instruction::Sub: op.kind = J::Sub; break;
        case Instruction::Mul: op.kind = J::Mul; break;
        case Instruction::Div: op.kind = J::Div; break;
        case Instruction::Mod: op.kind = J::Call2; op.f2 = fmodFn; break;
        case Instruction::Pow: op.kind = J::Call2; op.f2 = powFn; break;
        case Instruction::Lt: op.kind = J::Lt; break;
        case Instruction::Le: op.kind = J::Le; break;
        case Instruction::Gt: op.kind = J::Gt; break;
        case Instruction::Ge: op.kind = J::Ge; break;
        case Instruction::Eq: op.kind = J::Eq; break;
        case Instruction::Ne: op.kind = J::Ne; break;
        case Instruction::And: op.kind = J::And; break;
        case Instruction::Or: op.kind = J::Or; break;
        case Instruction::Select: op.kind = J::Select; break;
        case Instruction::Math1: op.kind = J::Call1; op.f1 = in.f1; break;
        case Instruction::Math2: op.kind = J::Call2; op.f2 = in.f2; break;
        case Instruction::Min: op.kind = J::Min; break;
        case Instruction::Max: op.kind = J::Max; break;
        case Instruction::Clamp: op.kind = J::Clamp; break;
        case Instruction::Wave: op.kind = J::Object; op.object = jitWave; break;
        case Instruction::Stateful:
            op.kind = J::Object;
            op.object = jitStateful;
            op.data = m_states[size_t(in.a)].get();
            break;
        case Instruction::PluginRun:
            op.kind = J::Object;
            op.object = jitPluginRun;
            op.data = m_plugins[size_t(in.a)].get();
            op.pushes = false;
            break;
        case Instruction::PluginResult:
            op.kind = J::Object;
            op.object = jitPluginResult;
            op.data = m_plugins[size_t(in.a)].get();
            op.a = in.b;  // 第几个结果
            op.b = 0;
            break;
        }
        ops.push_back(op);
    }
    if (!m_jit.compile(ops))
        return;  // 翻译不了：解释执行
    m_scratch.assign(size_t(m_jit.scratchSize()), 0.0);
}

void FormulaProgram::bindChannels(const QHash<QString, int> &columns)
{
    if (m_bound && m_boundColumns.isSharedWith(columns))
        return;
    m_boundColumns = columns;  // 共享同一份数据：传进来的表改了会分离，下次就知道要重新查
    m_bound = true;
    for (int i = 0; i < m_channelNames.size(); ++i)
        m_channelColumns[size_t(i)] = columns.value(m_channelNames.at(i), -1);
}

void FormulaProgram::bindVariables(const FunctionVariables *variables)
{
    if (m_variableNames.isEmpty())
        return;
    static const FunctionVariables empty;
    const FunctionVariables &source = variables ? *variables : empty;
    if (m_variablesBound && m_boundVariables.isSharedWith(source))
        return;
    m_boundVariables = source;
    m_variablesBound = true;
    for (int i = 0; i < m_variableNames.size(); ++i) {
        const QString text = source.value(m_variableNames.at(i)).trimmed();
        bool ok = false;
        const double number = text.toDouble(&ok);
        m_variableValues[size_t(i)] = ok && !text.isEmpty() ? number : kNaN;
    }
}

void FormulaProgram::evaluate(const QHash<QString, int> &columns, const float *row, int rowSize, double time,
                              double rate, qint64 frame, const FunctionVariables *variables, double *out)
{
    if (m_outputs.empty())
        return;
    bindChannels(columns);
    bindVariables(variables);
    double dt = 0.0;
    if (rate > 0)
        dt = 1.0 / rate;
    else if (m_lastTime >= 0 && time > m_lastTime)
        dt = time - m_lastTime;
    m_lastTime = time;
    const double sampleRate = rate > 0 ? rate : (dt > 0 ? 1.0 / dt : 0.0);
    for (size_t i = 0; i < m_channelValues.size(); ++i) {
        const int column = m_channelColumns[i];
        m_channelValues[i] = column >= 0 && column < rowSize ? double(row[column]) : 0.0;
    }

    if (m_jit.isValid()) {
        FormulaJit::Context context;
        context.channels = m_channelValues.data();
        context.locals = m_locals.data();
        context.vars = m_variableValues.data();
        context.scratch = m_scratch.data();
        context.time = time;
        context.frame = double(frame);
        context.rate = sampleRate;
        context.dt = dt;
        m_jit.run(&context);
        for (size_t i = 0; i < m_outputs.size(); ++i)
            out[i] = m_locals[size_t(m_outputs[i])];
        return;
    }

    double *stack = m_stack.data();
    int top = 0;  // 下一个空位
    for (const Instruction &in : m_code) {
        switch (in.op) {
        case Instruction::Const: stack[top++] = in.value; break;
        case Instruction::Channel: stack[top++] = m_channelValues[size_t(in.a)]; break;
        case Instruction::Local: stack[top++] = m_locals[size_t(in.a)]; break;
        case Instruction::Store: m_locals[size_t(in.a)] = stack[--top]; break;
        case Instruction::Time: stack[top++] = time; break;
        case Instruction::Frame: stack[top++] = double(frame); break;
        case Instruction::Rate: stack[top++] = sampleRate; break;
        case Instruction::Var: stack[top++] = m_variableValues[size_t(in.a)]; break;
        case Instruction::Neg: stack[top - 1] = -stack[top - 1]; break;
        case Instruction::Not: stack[top - 1] = stack[top - 1] == 0.0 ? 1.0 : 0.0; break;
#define VX_BIN(OP, EXPR) case Instruction::OP: { const double b = stack[--top]; double &a = stack[top - 1]; a = (EXPR); break; }
        VX_BIN(Add, a + b)
        VX_BIN(Sub, a - b)
        VX_BIN(Mul, a * b)
        VX_BIN(Div, a / b)
        VX_BIN(Mod, fmodFn(a, b))
        VX_BIN(Pow, powFn(a, b))
        VX_BIN(Lt, a < b ? 1.0 : 0.0)
        VX_BIN(Le, a <= b ? 1.0 : 0.0)
        VX_BIN(Gt, a > b ? 1.0 : 0.0)
        VX_BIN(Ge, a >= b ? 1.0 : 0.0)
        VX_BIN(Eq, a == b ? 1.0 : 0.0)
        VX_BIN(Ne, a != b ? 1.0 : 0.0)
        VX_BIN(And, (a != 0.0 && b != 0.0) ? 1.0 : 0.0)
        VX_BIN(Or, (a != 0.0 || b != 0.0) ? 1.0 : 0.0)
#undef VX_BIN
        case Instruction::Select: {
            const double b = stack[--top];
            const double a = stack[--top];
            double &c = stack[top - 1];
            c = c != 0.0 ? a : b;
            break;
        }
        case Instruction::Math1: stack[top - 1] = in.f1(stack[top - 1]); break;
        case Instruction::Math2: {
            const double b = stack[--top];
            stack[top - 1] = in.f2(stack[top - 1], b);
            break;
        }
        case Instruction::Min:
        case Instruction::Max: {
            top -= in.b;
            double value = stack[top];
            for (int i = 1; i < in.b; ++i)
                value = in.op == Instruction::Min ? std::fmin(value, stack[top + i]) : std::fmax(value, stack[top + i]);
            stack[top++] = value;
            break;
        }
        case Instruction::Clamp: {
            const double hi = stack[--top];
            const double lo = stack[--top];
            double &x = stack[top - 1];
            x = x < lo ? lo : (x > hi ? hi : x);
            break;
        }
        case Instruction::Wave: {
            top -= in.b;
            stack[top] = waveValue(in.a, stack + top, in.b, time);
            ++top;
            break;
        }
        case Instruction::Stateful: {
            top -= in.b;
            stack[top] = m_states[size_t(in.a)]->step(stack + top, in.b, dt, sampleRate);
            ++top;
            break;
        }
        case Instruction::PluginRun: {
            top -= in.b;
            Plugin &plugin = *m_plugins[size_t(in.a)];
            for (int i = 0; i < in.b; ++i)
                plugin.inputs[i] = stack[top + i];
            plugin.results = plugin.processor->process(plugin.inputs);
            break;
        }
        case Instruction::PluginResult: {
            const Plugin &plugin = *m_plugins[size_t(in.a)];
            stack[top++] = in.b < plugin.results.size() ? plugin.results.at(in.b) : kNaN;
            break;
        }
        }
    }
    for (size_t i = 0; i < m_outputs.size(); ++i)
        out[i] = m_locals[size_t(m_outputs[i])];
}

void FormulaProgram::reset()
{
    for (auto &state : m_states)
        state->reset();
    for (auto &plugin : m_plugins)
        plugin->processor->reset();
    std::fill(m_locals.begin(), m_locals.end(), kNaN);
    m_lastTime = -1.0;
}

QStringList FormulaProgram::referencedChannels(const QString &source)
{
    std::vector<Token> tokens;
    QString error;
    int line = 0;
    if (!tokenize(source, &tokens, &error, &line))
        return {};
    static const QStringList constants = {QStringLiteral("pi"), QStringLiteral("e"), QStringLiteral("t"),
                                          QStringLiteral("frame"), QStringLiteral("rate")};
    QStringList assigned;
    QStringList names;
    bool lineStart = true;
    for (size_t i = 0; i < tokens.size(); ++i) {
        const Token &t = tokens[i];
        if (t.kind == Token::Newline) {
            lineStart = true;
            continue;
        }
        if (lineStart) {
            // 「a, b =」开头：左边是赋值的名字
            size_t j = i;
            QStringList targets;
            while (j < tokens.size() && tokens[j].kind == Token::Name) {
                targets.append(tokens[j].text);
                ++j;
                if (j < tokens.size() && tokens[j].kind == Token::Op && tokens[j].text == QLatin1String(","))
                    ++j;
                else
                    break;
            }
            lineStart = false;
            if (!targets.isEmpty() && j < tokens.size() && tokens[j].kind == Token::Op && tokens[j].text == QLatin1String("=")) {
                // 右边先用(右边用到同名的仍是通道)，所以先记下，扫完这一行再算赋过值
                size_t end = j + 1;
                while (end < tokens.size() && tokens[end].kind != Token::Newline)
                    ++end;
                for (size_t k = j + 1; k < end; ++k) {
                    const Token &r = tokens[k];
                    const bool isCall = k + 1 < tokens.size() && tokens[k + 1].kind == Token::Op
                                        && tokens[k + 1].text == QLatin1String("(");
                    if ((r.kind == Token::Channel || (r.kind == Token::Name && !isCall && !constants.contains(r.text)
                                                      && !assigned.contains(r.text)))
                        && !names.contains(r.text))
                        names.append(r.text);
                }
                assigned += targets;
                i = end - 1;
                continue;
            }
        }
        const bool isCall = i + 1 < tokens.size() && tokens[i + 1].kind == Token::Op && tokens[i + 1].text == QLatin1String("(");
        if ((t.kind == Token::Channel
             || (t.kind == Token::Name && !isCall && !constants.contains(t.text) && !assigned.contains(t.text)))
            && !names.contains(t.text))
            names.append(t.text);
    }
    return names;
}

int FormulaProgram::errorLine(const QString &error)
{
    static const QRegularExpression pattern(QStringLiteral("第 (\\d+) 行"));
    const auto match = pattern.match(error);
    return match.hasMatch() ? match.captured(1).toInt() : 0;
}

QList<FormulaProgram::FunctionInfo> FormulaProgram::functionHelp()
{
    const QString math = tr("数学"), filter = tr("滤波"), window = tr("窗口统计"), spectrum = tr("频谱"),
                  wave = tr("信号发生"), other = tr("其他");
    return {
        {QStringLiteral("abs"), QStringLiteral("abs(x)"), tr("绝对值"), math},
        {QStringLiteral("sqrt"), QStringLiteral("sqrt(x)"), tr("平方根"), math},
        {QStringLiteral("pow"), QStringLiteral("pow(x, y)"), tr("x 的 y 次方，也可写成 x ^ y"), math},
        {QStringLiteral("exp"), QStringLiteral("exp(x)"), tr("e 的 x 次方"), math},
        {QStringLiteral("ln"), QStringLiteral("ln(x)"), tr("自然对数；另有 log10(x)、log2(x)"), math},
        {QStringLiteral("sin"), QStringLiteral("sin(x)"), tr("三角函数(弧度)；另有 cos、tan、asin、acos、atan"), math},
        {QStringLiteral("atan2"), QStringLiteral("atan2(y, x)"), tr("y / x 的反正切，结果在 -π ~ π"), math},
        {QStringLiteral("hypot"), QStringLiteral("hypot(x, y)"), tr("sqrt(x² + y²)"), math},
        {QStringLiteral("deg"), QStringLiteral("deg(x)"), tr("弧度转角度；rad(x) 角度转弧度"), math},
        {QStringLiteral("round"), QStringLiteral("round(x)"), tr("四舍五入；另有 floor、ceil、trunc"), math},
        {QStringLiteral("sign"), QStringLiteral("sign(x)"), tr("正数为 1，负数为 -1，0 为 0"), math},
        {QStringLiteral("mod"), QStringLiteral("mod(x, y)"), tr("x 除以 y 的余数，也可写成 x % y"), math},
        {QStringLiteral("min"), QStringLiteral("min(a, b, …)"), tr("最小值；max(a, b, …) 最大值"), math},
        {QStringLiteral("clamp"), QStringLiteral("clamp(x, 下限, 上限)"), tr("限幅"), math},
        {QStringLiteral("lowpass"), QStringLiteral("lowpass(x, 截止频率)"), tr("一阶低通滤波，截止频率单位 Hz"), filter},
        {QStringLiteral("highpass"), QStringLiteral("highpass(x, 截止频率)"), tr("一阶高通滤波，截止频率单位 Hz"), filter},
        {QStringLiteral("smooth"), QStringLiteral("smooth(x, 系数)"), tr("按系数平滑(一阶低通)：系数 0 ~ 1，越小越平滑"), filter},
        {QStringLiteral("smoothhp"), QStringLiteral("smoothhp(x, 系数)"), tr("按系数的一阶高通：系数 0 ~ 1，越接近 1 保留的低频越多"), filter},
        {QStringLiteral("kalman"), QStringLiteral("kalman(x, q, r)"), tr("一维卡尔曼滤波：q 过程噪声，r 测量噪声(默认 0.001、0.1)"), filter},
        {QStringLiteral("diff"), QStringLiteral("diff(x)"), tr("变化率(每秒)"), filter},
        {QStringLiteral("integral"), QStringLiteral("integral(x)"), tr("对时间积分(梯形法)"), filter},
        {QStringLiteral("sum"), QStringLiteral("sum(x)"), tr("从开始到现在的累加和；sum(1) 即已计算的帧数"), window},
        {QStringLiteral("avg"), QStringLiteral("avg(x, 点数)"), tr("最近若干点的平均值"), window},
        {QStringLiteral("rms"), QStringLiteral("rms(x, 点数)"), tr("最近若干点的有效值"), window},
        {QStringLiteral("wmax"), QStringLiteral("wmax(x, 点数)"), tr("最近若干点的最大值；wmin(x, 点数) 最小值"), window},
        {QStringLiteral("delay"), QStringLiteral("delay(x, 点数)"), tr("延迟若干点后的值"), window},
        {QStringLiteral("peakfreq"), QStringLiteral("peakfreq(x, 点数)"), tr("最近若干点的主频(Hz，FFT)"), spectrum},
        {QStringLiteral("fftamp"), QStringLiteral("fftamp(x, 点数, 频率)"), tr("最近若干点中某一频率的幅值(FFT)"), spectrum},
        {QStringLiteral("sine"), QStringLiteral("sine(频率, 幅值, 相位)"), tr("正弦波(相位单位：度；幅值、相位可省略)"), wave},
        {QStringLiteral("square"), QStringLiteral("square(频率, 幅值, 相位)"), tr("方波"), wave},
        {QStringLiteral("triangle"), QStringLiteral("triangle(频率, 幅值, 相位)"), tr("三角波"), wave},
        {QStringLiteral("sawtooth"), QStringLiteral("sawtooth(频率, 幅值, 相位)"), tr("锯齿波"), wave},
        {QStringLiteral("noise"), QStringLiteral("noise(幅值)"), tr("均匀分布的随机噪声"), wave},
        {QStringLiteral("if"), QStringLiteral("if(条件, 值1, 值2)"), tr("条件成立取值1，否则取值2；也可写成 条件 ? 值1 : 值2"), other},
        {QStringLiteral("var"), QStringLiteral("var(\"变量名\")"), tr("自动化变量的值(不是数字时没有值)"), other},
        {QStringLiteral("plugin"), QStringLiteral("a, b = plugin(\"类型\", '{参数}', 输入…)"), tr("调用 C++ 信号处理插件，结果依次赋给左边"), other},
    };
}
