#ifndef VELIX_STATIC_SYNC_H
#define VELIX_STATIC_SYNC_H

// C99 下位机示例。把字段换成板子的参数，源码和串口文本使用 UTF-8。
// 1. 上电后调用 velix_static_snapshot()，把返回的字节写到串口。
// 2. 接收端按 LF 分行，调用 velix_static_query()。未识别的行交给原有命令处理。
// 3. 状态变化时调用 velix_static_changes()，只发变化项。发送成功后再更新旧状态。
// 所有发送都放在完整波形帧之间。使用 DMA 时，缓冲区需保留到发送完成。
#include <stddef.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    int mode;
    unsigned fault;
    int target_rpm;
} VelixStaticState;

// 替换为设备的固定代号。同一次应答先发设备代号，再发当前值。
static inline size_t velix_static_snapshot(char *out, size_t capacity, const VelixStaticState *state)
{
    const int n = snprintf(out, capacity,
                           "#ID demo-v1\r\n#VAL 模式=%d,故障码=%u,目标转速[rpm]=%d\r\n",
                           state->mode, state->fault, state->target_rpm);
    return n > 0 && (size_t)n < capacity ? (size_t)n : 0;
}

// line 不要求以 NUL 结尾。允许调用方保留 CRLF 或 LF。返回 0 时不要发送缓冲区内容。
static inline size_t velix_static_query(const char *line, size_t length,
                                        char *out, size_t capacity, const VelixStaticState *state)
{
    if (length && line[length - 1] == '\n')
        --length;
    if (length && line[length - 1] == '\r')
        --length;
    // 默认 ?INFO，同时兼容旧版上位机的 #GETVAL。
    if (!(length == 5 && memcmp(line, "?INFO", 5) == 0)
        && !(length == 7 && memcmp(line, "#GETVAL", 7) == 0))
        return 0;
    return velix_static_snapshot(out, capacity, state);
}

static inline size_t velix_static_changes(char *out, size_t capacity,
                                          const VelixStaticState *old_state, const VelixStaticState *state)
{
    char mode[48] = "", fault[48] = "", rpm[64] = "";
    if (old_state->mode != state->mode)
        snprintf(mode, sizeof mode, "#VAL 模式=%d\r\n", state->mode);
    if (old_state->fault != state->fault)
        snprintf(fault, sizeof fault, "#VAL 故障码=%u\r\n", state->fault);
    if (old_state->target_rpm != state->target_rpm)
        snprintf(rpm, sizeof rpm, "#VAL 目标转速[rpm]=%d\r\n", state->target_rpm);
    const int n = snprintf(out, capacity, "%s%s%s", mode, fault, rpm);
    return n > 0 && (size_t)n < capacity ? (size_t)n : 0;
}
#endif
