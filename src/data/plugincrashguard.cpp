#include "data/plugincrashguard.h"

#include <QDir>
#include <QFile>
#include <QSaveFile>

#include <atomic>
#include <cstring>

#ifdef Q_OS_WIN
#include <windows.h>
#elif !defined(Q_OS_WASM)
#include <dlfcn.h>
#include <execinfo.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#include <sys/ucontext.h>
#endif

namespace PluginCrashGuard {
namespace {

constexpr int kMaxModules = 64;
constexpr int kMaxPath = 2048;

// 登记过的插件：库的基址 + UTF-8 路径。崩溃处理里只读这张表
struct Module
{
    const void *base = nullptr;
    char path[kMaxPath] = {};
    int length = 0;
};
Module g_modules[kMaxModules];
std::atomic<int> g_moduleCount{0};

QString g_folder;
#ifdef Q_OS_WIN
wchar_t g_crashFile[kMaxPath] = {};
#else
char g_crashFile[kMaxPath] = {};
#endif

QString loadingMarker() { return QDir(g_folder).filePath(QStringLiteral("plugin-loading")); }
QString crashRecord() { return QDir(g_folder).filePath(QStringLiteral("plugin-crash")); }

// 地址所在的库的基址：崩溃处理里也用
const void *moduleBase(const void *address)
{
    if (!address)
        return nullptr;
#ifdef Q_OS_WIN
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<LPCWSTR>(address), &module))
        return nullptr;
    return module;
#elif defined(Q_OS_WASM)
    return nullptr;
#else
    Dl_info info;
    if (!dladdr(address, &info))
        return nullptr;
    return info.dli_fbase;
#endif
}

int findModule(const void *address)
{
    const void *base = moduleBase(address);
    if (!base)
        return -1;
    const int count = g_moduleCount.load();
    for (int i = 0; i < count; ++i) {
        if (g_modules[i].base == base)
            return i;
    }
    return -1;
}

// 崩溃处理里写记录：只用系统调用
void writeRecord(int index)
{
    const Module &module = g_modules[index];
#ifdef Q_OS_WIN
    if (!g_crashFile[0])
        return;
    HANDLE file = CreateFileW(g_crashFile, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return;
    DWORD written = 0;
    WriteFile(file, module.path, DWORD(module.length), &written, nullptr);
    CloseHandle(file);
#elif defined(Q_OS_WASM)
    Q_UNUSED(module);
#else
    if (!g_crashFile[0])
        return;
    const int fd = open(g_crashFile, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return;
    ssize_t ignored = write(fd, module.path, size_t(module.length));
    (void)ignored;
    close(fd);
#endif
}

// 出错的地址先看，再从里往外看调用栈：第一个落在插件里的就是它
bool recordCrash(const void *faultAddress, void *const *frames, int frameCount)
{
    int index = findModule(faultAddress);
    for (int i = 0; index < 0 && i < frameCount; ++i)
        index = findModule(frames[i]);
    if (index < 0)
        return false;
    writeRecord(index);
    return true;
}

#ifdef Q_OS_WIN
LPTOP_LEVEL_EXCEPTION_FILTER g_previousFilter = nullptr;

LONG WINAPI crashFilter(EXCEPTION_POINTERS *pointers)
{
    void *frames[64];
    const int count = CaptureStackBackTrace(0, 64, frames, nullptr);
    recordCrash(pointers && pointers->ExceptionRecord ? pointers->ExceptionRecord->ExceptionAddress : nullptr,
                frames, count);
    return g_previousFilter ? g_previousFilter(pointers) : EXCEPTION_CONTINUE_SEARCH;
}
#elif !defined(Q_OS_WASM)
constexpr int kSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP};
struct sigaction g_previous[sizeof(kSignals) / sizeof(kSignals[0])];
alignas(16) char g_altStack[64 * 1024];  // 栈溢出时崩溃处理也有栈可用

const void *faultPc(void *context)
{
    if (!context)
        return nullptr;
    auto *uc = static_cast<ucontext_t *>(context);
#if defined(Q_OS_MACOS) && defined(__aarch64__)
    return reinterpret_cast<const void *>(uc->uc_mcontext->__ss.__pc);
#elif defined(Q_OS_MACOS) && defined(__x86_64__)
    return reinterpret_cast<const void *>(uc->uc_mcontext->__ss.__rip);
#elif defined(Q_OS_LINUX) && defined(__x86_64__)
    return reinterpret_cast<const void *>(uc->uc_mcontext.gregs[REG_RIP]);
#elif defined(Q_OS_LINUX) && defined(__aarch64__)
    return reinterpret_cast<const void *>(uc->uc_mcontext.pc);
#else
    Q_UNUSED(uc);
    return nullptr;
#endif
}

void crashHandler(int sig, siginfo_t *info, void *context)
{
    void *frames[64];
    const int count = backtrace(frames, 64);
    recordCrash(faultPc(context), frames, count);
    // 换回原来的处理(没有就是系统默认)：出错的指令再执行一次，照常崩溃；
    // 用 kill / raise 发来的信号不会再来一次，自己再发一次
    for (size_t i = 0; i < sizeof(kSignals) / sizeof(kSignals[0]); ++i) {
        if (kSignals[i] == sig)
            sigaction(sig, &g_previous[i], nullptr);
    }
    if (!info || info->si_code <= 0)
        raise(sig);
}
#endif

void copyPath(const QString &path, Module &module)
{
    const QByteArray utf8 = QDir::toNativeSeparators(path).toUtf8().left(kMaxPath - 1);
    std::memcpy(module.path, utf8.constData(), size_t(utf8.size()));
    module.path[utf8.size()] = 0;
    module.length = int(utf8.size());
}

} // namespace

void install(const QString &folder)
{
    g_folder = folder;
    QDir().mkpath(folder);
    const QString record = QDir::toNativeSeparators(crashRecord());
#ifdef Q_OS_WIN
    const std::wstring wide = record.toStdWString();
    if (wide.size() < size_t(kMaxPath)) {
        std::memcpy(g_crashFile, wide.c_str(), (wide.size() + 1) * sizeof(wchar_t));
        g_previousFilter = SetUnhandledExceptionFilter(crashFilter);
    }
#elif defined(Q_OS_WASM)
    Q_UNUSED(record);
#else
    const QByteArray local = QFile::encodeName(record);
    if (local.size() >= kMaxPath)
        return;
    std::memcpy(g_crashFile, local.constData(), size_t(local.size() + 1));
    void *warmup[1];
    backtrace(warmup, 1);  // 第一次调用会加载 libgcc：别留到崩溃处理里
    stack_t stack{};
    stack.ss_sp = g_altStack;
    stack.ss_size = sizeof(g_altStack);
    sigaltstack(&stack, nullptr);
    for (size_t i = 0; i < sizeof(kSignals) / sizeof(kSignals[0]); ++i) {
        struct sigaction action{};
        action.sa_sigaction = crashHandler;
        action.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigemptyset(&action.sa_mask);
        sigaction(kSignals[i], &action, &g_previous[i]);
    }
#endif
}

void beginLoading(const QString &path)
{
    if (g_folder.isEmpty())
        return;
    QSaveFile file(loadingMarker());
    if (file.open(QIODevice::WriteOnly)) {
        file.write(QDir::toNativeSeparators(path).toUtf8());
        file.commit();
    }
}

void endLoading()
{
    if (!g_folder.isEmpty())
        QFile::remove(loadingMarker());
}

void registerModule(const QString &path, const void *address)
{
    const void *base = moduleBase(address);
    const int count = g_moduleCount.load();
    if (!base || count >= kMaxModules)
        return;
    for (int i = 0; i < count; ++i) {
        if (g_modules[i].base == base) {
            copyPath(path, g_modules[i]);
            return;
        }
    }
    copyPath(path, g_modules[count]);
    g_modules[count].base = base;
    g_moduleCount.store(count + 1);  // 先写好再增加计数：崩溃处理看到的都是完整的
}

Report takeReport()
{
    Report report;
    if (g_folder.isEmpty())
        return report;
    QFile crash(crashRecord());
    QFile loading(loadingMarker());
    if (crash.open(QIODevice::ReadOnly)) {
        report.path = QString::fromUtf8(crash.readAll()).trimmed();
        crash.close();
    } else if (loading.open(QIODevice::ReadOnly)) {
        report.path = QString::fromUtf8(loading.readAll()).trimmed();
        report.duringLoad = !report.path.isEmpty();
        loading.close();
    }
    crash.remove();
    loading.remove();
    return report;
}

QString moduleOf(const void *address)
{
    const int index = findModule(address);
    return index < 0 ? QString() : QString::fromUtf8(g_modules[index].path, g_modules[index].length);
}

} // namespace PluginCrashGuard
