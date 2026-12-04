#pragma once

#include <QString>

// 插件崩溃检测：插件跟程序在同一个进程里，插件出错整个程序就崩了。这里记下是哪个插件，
// 下次启动时提示用户停用它。
//
// - 加载时崩溃(插件的初始化代码出错)：加载前写一个「正在加载」的标记文件，加载完删掉；
//   下次启动时标记还在，就是加载这个插件时崩的
// - 运行时崩溃：装一个崩溃处理(macOS / Linux 是信号处理，Windows 是未处理异常过滤)，
//   崩溃时看出错的地址和调用栈落在哪个插件的库里，落在插件里就把插件路径写进崩溃记录文件。
//   跟插件无关的崩溃不记。写完照常让程序崩溃(系统的崩溃报告不受影响)
//
// 崩溃处理里只做查表、写文件这类简单的事：路径都提前转好存在静态数组里
namespace PluginCrashGuard {

// 记录文件放在 folder 里，同时装上崩溃处理。只调一次
void install(const QString &folder);

// 加载插件前后各调一次
void beginLoading(const QString &path);
void endLoading();

// 插件加载好以后登记：address 是插件库里的任意一个地址(比如插件导出的函数)，用来认出这个库
void registerModule(const QString &path, const void *address);

struct Report
{
    QString path;             // 崩溃的插件；空 = 上次没有因为插件崩溃
    bool duringLoad = false;  // 加载这个插件时崩溃的
};

// 读出上次的崩溃记录并删掉(只报一次)
Report takeReport();

// 地址落在哪个登记过的插件里(测试用)；不在插件里返回空
QString moduleOf(const void *address);

} // namespace PluginCrashGuard
