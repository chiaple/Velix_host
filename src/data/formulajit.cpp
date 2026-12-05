#include "data/formulajit.h"

#if !defined(VELIX_NO_JIT)
#include <asmjit/core.h>
#endif

#if defined(VELIX_NO_JIT)
// 网页版：不生成机器码
#elif ASMJIT_TARGET_ARCH_X86 == 64 && !defined(ASMJIT_NO_X86)
#include <asmjit/x86.h>
#define VX_JIT_X86 1
#elif ASMJIT_TARGET_ARCH_ARM == 64 && !defined(ASMJIT_NO_AARCH64)
#include <asmjit/a64.h>
#define VX_JIT_A64 1
#endif

#include <cmath>
#include <cstddef>
#include <cstring>
#include <mutex>

namespace FormulaJit {

namespace {

constexpr int kMaxTable = 4000;  // 常量表、指针表最多这么多项(ARM64 的立即数偏移够用)

#if defined(VX_JIT_X86) || defined(VX_JIT_A64)

using namespace asmjit;

std::mutex &runtimeMutex()
{
    static std::mutex mutex;
    return mutex;
}

JitRuntime &runtime()
{
    static JitRuntime rt;
    return rt;
}

#if defined(VX_JIT_X86)
using Compiler = x86::Compiler;
using Gp = x86::Gp;
using Vec = x86::Vec;

// 各架构不一样的几样：读写内存、四则运算、比较、选择
struct Emit
{
    Compiler &cc;

    Vec vec() { return cc.new_xmm_sd(); }
    Gp gp() { return cc.new_gp_ptr(); }
    void loadPtr(const Gp &dst, const Gp &base, int offset) { cc.mov(dst, x86::qword_ptr(base, offset)); }
    void load(const Vec &dst, const Gp &base, int offset) { cc.movsd(dst, x86::qword_ptr(base, offset)); }
    void store(const Gp &base, int offset, const Vec &src) { cc.movsd(x86::qword_ptr(base, offset), src); }
    void copy(const Vec &dst, const Vec &src) { cc.movapd(dst, src); }

    void arith(Op::Kind kind, const Vec &dst, const Vec &a, const Vec &b)
    {
        copy(dst, a);
        switch (kind) {
        case Op::Add: cc.addsd(dst, b); break;
        case Op::Sub: cc.subsd(dst, b); break;
        case Op::Mul: cc.mulsd(dst, b); break;
        default: cc.divsd(dst, b); break;
        }
    }
    void neg(const Vec &dst, const Vec &a, const Vec &minusOne)
    {
        copy(dst, a);
        cc.mulsd(dst, minusOne);  // 跟 -x 一样：0 变 -0，NaN 还是 NaN
    }
    // 结果 1 / 0。cmpsd 的谓词：0 相等(有 NaN 为假)、1 小于、2 小于等于、3 有 NaN、4 不等(有 NaN 为真)
    void compare(Op::Kind kind, const Vec &dst, const Vec &a, const Vec &b, const Vec &one)
    {
        switch (kind) {
        case Op::Lt: copy(dst, a); cc.cmpsd(dst, b, Imm(1)); break;
        case Op::Le: copy(dst, a); cc.cmpsd(dst, b, Imm(2)); break;
        case Op::Gt: copy(dst, b); cc.cmpsd(dst, a, Imm(1)); break;
        case Op::Ge: copy(dst, b); cc.cmpsd(dst, a, Imm(2)); break;
        case Op::Eq: copy(dst, a); cc.cmpsd(dst, b, Imm(0)); break;
        default: copy(dst, a); cc.cmpsd(dst, b, Imm(4)); break;
        }
        cc.andpd(dst, one);
    }
    // dst = mask 全 1 ? a : b
    void blend(const Vec &dst, const Vec &mask, const Vec &a, const Vec &b)
    {
        const Vec t = vec();
        const Vec m = vec();
        copy(t, mask);
        copy(m, mask);
        cc.andpd(t, a);
        cc.andnpd(m, b);
        cc.orpd(t, m);
        copy(dst, t);
    }
    // dst = cond != 0 ? a : b(NaN 算真，跟解释器一样)
    void select(const Vec &dst, const Vec &cond, const Vec &a, const Vec &b, const Vec &zero)
    {
        const Vec mask = vec();
        copy(mask, cond);
        cc.cmpsd(mask, zero, Imm(4));
        blend(dst, mask, a, b);
    }
    // std::fmin / std::fmax：有一个是 NaN 时取另一个。minsd 遇到 NaN 取第二个，b 是 NaN 时改成 a
    void minmax(bool isMin, const Vec &dst, const Vec &a, const Vec &b)
    {
        const Vec r = vec();
        copy(r, a);
        if (isMin)
            cc.minsd(r, b);
        else
            cc.maxsd(r, b);
        const Vec bNaN = vec();
        copy(bNaN, b);
        cc.cmpsd(bNaN, b, Imm(3));
        blend(dst, bNaN, a, r);
    }
};

#else  // VX_JIT_A64
using Compiler = a64::Compiler;
using Gp = a64::Gp;
using Vec = a64::Vec;

struct Emit
{
    Compiler &cc;

    Vec vec() { return cc.new_vec_d(); }
    Gp gp() { return cc.new_gp_ptr(); }
    void loadPtr(const Gp &dst, const Gp &base, int offset) { cc.ldr(dst, a64::ptr(base, offset)); }
    void load(const Vec &dst, const Gp &base, int offset) { cc.ldr(dst, a64::ptr(base, offset)); }
    void store(const Gp &base, int offset, const Vec &src) { cc.str(src, a64::ptr(base, offset)); }
    void copy(const Vec &dst, const Vec &src) { cc.fmov(dst, src); }

    void arith(Op::Kind kind, const Vec &dst, const Vec &a, const Vec &b)
    {
        switch (kind) {
        case Op::Add: cc.fadd(dst, a, b); break;
        case Op::Sub: cc.fsub(dst, a, b); break;
        case Op::Mul: cc.fmul(dst, a, b); break;
        default: cc.fdiv(dst, a, b); break;
        }
    }
    void neg(const Vec &dst, const Vec &a, const Vec &) { cc.fneg(dst, a); }
    // fcmp 遇到 NaN 时 NZCV = 0011：MI、LS、GT、GE、EQ 为假，NE 为真，跟 C++ 的比较一样
    void compare(Op::Kind kind, const Vec &dst, const Vec &a, const Vec &b, const Vec &one)
    {
        const Vec zero = vec();
        cc.fsub(zero, one, one);
        cc.fcmp(a, b);
        arm::CondCode cond = arm::CondCode::kNE;
        switch (kind) {
        case Op::Lt: cond = arm::CondCode::kMI; break;
        case Op::Le: cond = arm::CondCode::kLS; break;
        case Op::Gt: cond = arm::CondCode::kGT; break;
        case Op::Ge: cond = arm::CondCode::kGE; break;
        case Op::Eq: cond = arm::CondCode::kEQ; break;
        default: break;
        }
        cc.fcsel(dst, one, zero, cond);
    }
    void select(const Vec &dst, const Vec &cond, const Vec &a, const Vec &b, const Vec &zero)
    {
        cc.fcmp(cond, zero);
        cc.fcsel(dst, a, b, arm::CondCode::kNE);
    }
    // fminnm / fmaxnm 跟 std::fmin / std::fmax 一样忽略 NaN
    void minmax(bool isMin, const Vec &dst, const Vec &a, const Vec &b)
    {
        if (isMin)
            cc.fminnm(dst, a, b);
        else
            cc.fmaxnm(dst, a, b);
    }
};
#endif

int offsetOf(std::size_t offset) { return int(offset); }

class Translator
{
public:
    Translator(Compiler &cc, std::vector<double> *consts, std::vector<std::uintptr_t> *pointers)
        : m_cc(cc), m_emit{cc}, m_consts(consts), m_pointers(pointers)
    {
    }

    bool run(const std::vector<Op> &ops, int *scratchSize, std::string *error)
    {
        FuncNode *func = m_cc.add_func(FuncSignature::build<void, Context *>());
        m_context = m_emit.gp();
        func->set_arg(0, m_context);
        m_channels = m_emit.gp();
        m_locals = m_emit.gp();
        m_vars = m_emit.gp();
        m_scratch = m_emit.gp();
        m_constTable = m_emit.gp();
        m_pointerTable = m_emit.gp();
        m_emit.loadPtr(m_channels, m_context, offsetOf(offsetof(Context, channels)));
        m_emit.loadPtr(m_locals, m_context, offsetOf(offsetof(Context, locals)));
        m_emit.loadPtr(m_vars, m_context, offsetOf(offsetof(Context, vars)));
        m_emit.loadPtr(m_scratch, m_context, offsetOf(offsetof(Context, scratch)));
        m_emit.loadPtr(m_constTable, m_context, offsetOf(offsetof(Context, consts)));
        m_emit.loadPtr(m_pointerTable, m_context, offsetOf(offsetof(Context, pointers)));
        m_zero = constant(0.0);
        m_one = constant(1.0);
        m_minusOne = constant(-1.0);

        int scratch = 1;
        for (const Op &op : ops) {
            if (!step(op, &scratch)) {
                if (error)
                    *error = "unsupported instruction";
                return false;
            }
            if (int(m_consts->size()) > kMaxTable || int(m_pointers->size()) > kMaxTable) {
                if (error)
                    *error = "too many constants";
                return false;
            }
        }
        m_cc.ret();
        m_cc.end_func();
        *scratchSize = scratch;
        return true;
    }

private:
    Vec pop()
    {
        const Vec v = m_stack.back();
        m_stack.pop_back();
        return v;
    }
    Vec constant(double value)
    {
        int index = -1;
        for (int i = 0; i < int(m_consts->size()); ++i) {
            if (std::memcmp(&(*m_consts)[std::size_t(i)], &value, sizeof value) == 0) {
                index = i;
                break;
            }
        }
        if (index < 0) {
            index = int(m_consts->size());
            m_consts->push_back(value);
        }
        const Vec v = m_emit.vec();
        m_emit.load(v, m_constTable, index * 8);
        return v;
    }
    Gp pointer(std::uintptr_t value)
    {
        int index = -1;
        for (int i = 0; i < int(m_pointers->size()); ++i) {
            if ((*m_pointers)[std::size_t(i)] == value) {
                index = i;
                break;
            }
        }
        if (index < 0) {
            index = int(m_pointers->size());
            m_pointers->push_back(value);
        }
        const Gp g = m_emit.gp();
        m_emit.loadPtr(g, m_pointerTable, index * 8);
        return g;
    }
    Vec contextValue(std::size_t offset)
    {
        const Vec v = m_emit.vec();
        m_emit.load(v, m_context, offsetOf(offset));
        return v;
    }
    // 弹出 count 个参数写进 scratch(按入栈顺序)
    void spillArgs(int count, int *scratch)
    {
        if (count > *scratch)
            *scratch = count;
        for (int i = count - 1; i >= 0; --i)
            m_emit.store(m_scratch, i * 8, pop());
    }
    // 下标太大时 ARM64 的立即数偏移放不下(这么大的公式不会出现，出现了就退回解释器)
    static bool indexOk(int index) { return index >= 0 && index < kMaxTable; }

    bool step(const Op &op, int *scratch)
    {
        switch (op.kind) {
        case Op::Const: m_stack.push_back(constant(op.value)); return true;
        case Op::Channel:
        case Op::Local:
        case Op::Var: {
            if (!indexOk(op.a))
                return false;
            const Gp &base = op.kind == Op::Channel ? m_channels : (op.kind == Op::Local ? m_locals : m_vars);
            const Vec v = m_emit.vec();
            m_emit.load(v, base, op.a * 8);
            m_stack.push_back(v);
            return true;
        }
        case Op::Store:
            if (!indexOk(op.a) || m_stack.empty())
                return false;
            m_emit.store(m_locals, op.a * 8, pop());
            return true;
        case Op::Time: m_stack.push_back(contextValue(offsetof(Context, time))); return true;
        case Op::Frame: m_stack.push_back(contextValue(offsetof(Context, frame))); return true;
        case Op::Rate: m_stack.push_back(contextValue(offsetof(Context, rate))); return true;
        case Op::Neg: {
            const Vec a = pop();
            const Vec r = m_emit.vec();
            m_emit.neg(r, a, m_minusOne);
            m_stack.push_back(r);
            return true;
        }
        case Op::Not: {
            const Vec a = pop();
            const Vec r = m_emit.vec();
            m_emit.select(r, a, m_zero, m_one, m_zero);
            m_stack.push_back(r);
            return true;
        }
        case Op::Add:
        case Op::Sub:
        case Op::Mul:
        case Op::Div: {
            const Vec b = pop();
            const Vec a = pop();
            const Vec r = m_emit.vec();
            m_emit.arith(op.kind, r, a, b);
            m_stack.push_back(r);
            return true;
        }
        case Op::Lt:
        case Op::Le:
        case Op::Gt:
        case Op::Ge:
        case Op::Eq:
        case Op::Ne: {
            const Vec b = pop();
            const Vec a = pop();
            const Vec r = m_emit.vec();
            m_emit.compare(op.kind, r, a, b, m_one);
            m_stack.push_back(r);
            return true;
        }
        case Op::And:
        case Op::Or: {
            const Vec b = pop();
            const Vec a = pop();
            const Vec bTrue = m_emit.vec();
            m_emit.select(bTrue, b, m_one, m_zero, m_zero);
            const Vec r = m_emit.vec();
            if (op.kind == Op::And)
                m_emit.select(r, a, bTrue, m_zero, m_zero);  // a && b
            else
                m_emit.select(r, a, m_one, bTrue, m_zero);   // a || b
            m_stack.push_back(r);
            return true;
        }
        case Op::Select: {
            const Vec b = pop();
            const Vec a = pop();
            const Vec c = pop();
            const Vec r = m_emit.vec();
            m_emit.select(r, c, a, b, m_zero);
            m_stack.push_back(r);
            return true;
        }
        case Op::Min:
        case Op::Max: {
            if (op.b < 1 || int(m_stack.size()) < op.b)
                return false;
            std::vector<Vec> args(std::size_t(op.b));
            for (int i = op.b - 1; i >= 0; --i)
                args[std::size_t(i)] = pop();
            Vec value = args[0];
            for (int i = 1; i < op.b; ++i) {
                const Vec r = m_emit.vec();
                m_emit.minmax(op.kind == Op::Min, r, value, args[std::size_t(i)]);
                value = r;
            }
            m_stack.push_back(value);
            return true;
        }
        case Op::Clamp: {
            // x < lo ? lo : (x > hi ? hi : x)
            const Vec hi = pop();
            const Vec lo = pop();
            const Vec x = pop();
            const Vec gt = m_emit.vec();
            m_emit.compare(Op::Gt, gt, x, hi, m_one);
            const Vec upper = m_emit.vec();
            m_emit.select(upper, gt, hi, x, m_zero);
            const Vec lt = m_emit.vec();
            m_emit.compare(Op::Lt, lt, x, lo, m_one);
            const Vec r = m_emit.vec();
            m_emit.select(r, lt, lo, upper, m_zero);
            m_stack.push_back(r);
            return true;
        }
        case Op::Call1: {
            if (!op.f1 || m_stack.empty())
                return false;
            const Vec x = pop();
            const Vec r = m_emit.vec();
            InvokeNode *invoke = nullptr;
            m_cc.invoke(Out(invoke), pointer(reinterpret_cast<std::uintptr_t>(op.f1)),
                        FuncSignature::build<double, double>());
            invoke->set_arg(0, x);
            invoke->set_ret(0, r);
            m_stack.push_back(r);
            return true;
        }
        case Op::Call2: {
            if (!op.f2 || m_stack.size() < 2)
                return false;
            const Vec b = pop();
            const Vec a = pop();
            const Vec r = m_emit.vec();
            InvokeNode *invoke = nullptr;
            m_cc.invoke(Out(invoke), pointer(reinterpret_cast<std::uintptr_t>(op.f2)),
                        FuncSignature::build<double, double, double>());
            invoke->set_arg(0, a);
            invoke->set_arg(1, b);
            invoke->set_ret(0, r);
            m_stack.push_back(r);
            return true;
        }
        case Op::Object: {
            if (!op.object || op.b < 0 || int(m_stack.size()) < op.b)
                return false;
            spillArgs(op.b, scratch);
            const Vec r = m_emit.vec();
            const Gp self = pointer(reinterpret_cast<std::uintptr_t>(&op));
            InvokeNode *invoke = nullptr;
            m_cc.invoke(Out(invoke), pointer(reinterpret_cast<std::uintptr_t>(op.object)),
                        FuncSignature::build<double, const Op *, const double *, const Context *>());
            invoke->set_arg(0, self);
            invoke->set_arg(1, m_scratch);
            invoke->set_arg(2, m_context);
            invoke->set_ret(0, r);
            if (op.pushes)
                m_stack.push_back(r);
            return true;
        }
        }
        return false;
    }

    Compiler &m_cc;
    Emit m_emit;
    std::vector<double> *m_consts;
    std::vector<std::uintptr_t> *m_pointers;
    std::vector<Vec> m_stack;
    Gp m_context, m_channels, m_locals, m_vars, m_scratch, m_constTable, m_pointerTable;
    Vec m_zero, m_one, m_minusOne;
};

// 错误不抛异常：记下第一个错误，compile 最后看
class ErrorCollector : public ErrorHandler
{
public:
    void handle_error(Error error, const char *message, BaseEmitter *) override
    {
        if (failed)
            return;
        failed = true;
        text = message ? message : "";
        code = error;
    }
    bool failed = false;
    std::string text;
    Error code = Error::kOk;
};

#endif

} // namespace

Program::~Program()
{
    clear();
}

void Program::clear()
{
#if defined(VX_JIT_X86) || defined(VX_JIT_A64)
    if (m_function) {
        const std::lock_guard<std::mutex> lock(runtimeMutex());
        runtime().release(m_function);
    }
#endif
    m_function = nullptr;
    m_ops.clear();
    m_consts.clear();
    m_pointers.clear();
    m_scratchSize = 1;
}

bool Program::compile(const std::vector<Op> &ops, std::string *error)
{
    clear();
#if defined(VX_JIT_X86) || defined(VX_JIT_A64)
    m_ops = ops;  // Object 指令把这份里的地址交给被调用的函数，所以先存好再翻译
    const std::lock_guard<std::mutex> lock(runtimeMutex());
    JitRuntime &rt = runtime();
    CodeHolder code;
    ErrorCollector errors;
    if (code.init(rt.environment(), rt.cpu_features()) != Error::kOk) {
        if (error)
            *error = "code init failed";
        m_ops.clear();
        return false;
    }
    code.set_error_handler(&errors);
    Compiler cc(&code);
    Translator translator(cc, &m_consts, &m_pointers);
    int scratch = 1;
    std::string translateError;
    if (!translator.run(m_ops, &scratch, &translateError) || errors.failed || cc.finalize() != Error::kOk
        || errors.failed) {
        if (error)
            *error = errors.failed ? errors.text : translateError;
        m_ops.clear();
        m_consts.clear();
        m_pointers.clear();
        return false;
    }
    Function function = nullptr;
    if (rt.add(&function, &code) != Error::kOk || !function) {
        if (error)
            *error = "cannot allocate executable memory";
        m_ops.clear();
        m_consts.clear();
        m_pointers.clear();
        return false;
    }
    if (m_consts.empty())
        m_consts.push_back(0.0);
    if (m_pointers.empty())
        m_pointers.push_back(0);
    m_function = function;
    m_scratchSize = scratch;
    return true;
#else
    (void)ops;
    if (error)
        *error = "JIT is not supported on this platform";
    return false;
#endif
}

bool Program::available()
{
#if defined(VX_JIT_X86) || defined(VX_JIT_A64)
    static const bool ok = [] {
        Program probe;
        Op one;
        one.kind = Op::Const;
        one.value = 1.0;
        Op store;
        store.kind = Op::Store;
        if (!probe.compile({one, store}))
            return false;
        double local = 0.0;
        double scratch = 0.0;
        Context context;
        context.locals = &local;
        context.scratch = &scratch;
        probe.run(&context);
        return local == 1.0;
    }();
    return ok;
#else
    return false;
#endif
}

} // namespace FormulaJit
