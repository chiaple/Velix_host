#pragma once

#include <cstdint>
#include <string>
#include <vector>

// 公式的 JIT(2026-12-05)：FormulaProgram 编译好的字节码再翻译成本机机器码(x86-64 / ARM64，asmjit)，
// 每帧直接执行，不再逐条解释。只依赖 asmjit 和标准库(方便单独交叉编译到 ARM64 验证)。
// 翻译不了(不支持的平台、系统不允许生成可执行内存、指令太多)时 compile 返回 false，调用方继续用字节码解释器，
// 两边算出来的结果一样(tst_formula 逐条核对)
namespace FormulaJit {

// 生成的函数每帧拿到的东西
struct Context
{
    const double *channels = nullptr;  // 用到的通道这一帧的值(按 FormulaProgram 的通道编号)
    double *locals = nullptr;          // 中间量 / 输出(跨帧保留)
    const double *vars = nullptr;      // 自动化变量
    double *scratch = nullptr;         // 调用函数时放参数(至少 Program::scratchSize() 个)
    const double *consts = nullptr;    // 由 Program::run 填
    const std::uintptr_t *pointers = nullptr;  // 由 Program::run 填：要调用的函数、对象
    double time = 0.0;
    double frame = 0.0;
    double rate = 0.0;
    double dt = 0.0;
};

struct Op;
// 调用外部实现(信号发生、滤波等有状态函数、插件)：args 是这条指令弹出的参数(按顺序)
using ObjectFn = double (*)(const Op *op, const double *args, const Context *context);

struct Op
{
    enum Kind {
        Const, Channel, Local, Store, Time, Frame, Rate, Var,
        Neg, Not, Add, Sub, Mul, Div, Lt, Le, Gt, Ge, Eq, Ne, And, Or,
        Select,  // c ? a : b(栈上依次是 c、a、b)
        Call1,   // f1(x)
        Call2,   // f2(a, b)
        Min, Max,  // b 个参数，跟 std::fmin / std::fmax 一样忽略 NaN
        Clamp,     // x、下限、上限
        Object,    // object(this, 弹出的 b 个参数, context)；pushes 为 true 时结果压栈
    };
    Kind kind = Const;
    int a = 0;
    int b = 0;
    double value = 0.0;
    double (*f1)(double) = nullptr;
    double (*f2)(double, double) = nullptr;
    ObjectFn object = nullptr;
    void *data = nullptr;  // 给 object 用(状态、插件)
    bool pushes = true;
};

class Program
{
public:
    Program() = default;
    ~Program();
    Program(const Program &) = delete;
    Program &operator=(const Program &) = delete;

    // ops 会复制一份留着(Object 调用时把这份的地址传过去)
    bool compile(const std::vector<Op> &ops, std::string *error = nullptr);
    void clear();
    bool isValid() const { return m_function != nullptr; }
    int scratchSize() const { return m_scratchSize; }
    const std::vector<Op> &ops() const { return m_ops; }

    void run(Context *context) const
    {
        context->consts = m_consts.data();
        context->pointers = m_pointers.data();
        m_function(context);
    }

    // 这台机器能不能用 JIT(编进了对应的后端、能申请可执行内存)
    static bool available();

private:
    using Function = void (*)(Context *);
    Function m_function = nullptr;
    std::vector<Op> m_ops;
    std::vector<double> m_consts;
    std::vector<std::uintptr_t> m_pointers;
    int m_scratchSize = 1;
};

} // namespace FormulaJit
