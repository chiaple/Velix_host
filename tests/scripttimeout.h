#pragma once

// 测试里的脚本超时上限(看门狗)。
// 程序里是 100 ms；测试并行跑、机器忙时，JS 引擎第一次加载脚本就可能超过 100 ms，被误当成死循环，
// 测试偶尔失败(打包发布时也会)。所以测试开始时放宽到 2 秒(relaxScriptTimeout)，
// 专门测「死循环会被打断」的测试用 StrictScriptTimeout 临时设回 100 ms，测完恢复
#include "data/functionmanager.h"
#include "data/scriptwatchdog.h"

inline void relaxScriptTimeout()
{
    ScriptWatchdog::setTimeoutMs(2000);
    FunctionManager::setIdleBudgetMs(60000);  // 测试一次补上万帧，要一帧不差
}

struct StrictScriptTimeout
{
    StrictScriptTimeout() : m_saved(ScriptWatchdog::timeoutMs())
    {
        ScriptWatchdog::setTimeoutMs(ScriptWatchdog::kDefaultTimeoutMs);
    }
    ~StrictScriptTimeout() { ScriptWatchdog::setTimeoutMs(m_saved); }
    int m_saved;
};
