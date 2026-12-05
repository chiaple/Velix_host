#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>

#include "automation/bytepattern.h"
#include "automation/check.h"
#include "automation/condition.h"
#include "automation/extractor.h"

class QTimer;

namespace Automation {

// 一条规则：设备每发来一行，就按"提取 → 判断"检查一遍，满足触发条件就启动指定的流程。
// 比如"看到 INV Flash CRC 这一行(只触发一次) → 启动 DeviceUpgrade 流程"
struct Rule
{
    // 什么时候触发
    enum class Trigger {
        Every,        // 每次满足都触发
        Count,        // 累计满足 n 次触发一次(然后重新数)
        Consecutive,  // 连续 n 次满足才触发一次(中间有一次不满足就从头数)
        Rising,       // 从不满足变成满足时触发一次(连续 n 次满足才算满足，防毛刺)；一直满足不再触发，
                      // 不满足了以后再满足才又触发。超温报警这类：刚超温处理一次，降回去再超温再处理
    };

    // 看什么来判断(不写是 line)
    enum class Source {
        Line,        // 设备发来的一行(或通道数值)：extract + condition，原来就有的
        Bytes,       // 收到一串字节(设备回二进制)：bytes 写法跟等待步骤按字节等一样(见 BytePattern)
        Timer,       // 定时：连着设备时每隔 intervalMs 触发一次(定期读参数、心跳)
        Disconnect,  // 设备断开时触发一次(记一笔、响一声；这时发不出东西)
    };

    QString id;    // 唯一编号，规则的计数状态按它记
    QString name;  // 给人看的名字
    bool enabled = true;
    Source source = Source::Line;
    QString bytes;       // Bytes：等哪些字节
    int intervalMs = 0;  // Timer：间隔
    Extract extract;
    Condition condition;
    // 组合条件(source 为 line)：上面这个之外再加的条件，anyCheck 为 true 时任一满足即可，否则全部满足。
    // 要么都看文字行，要么都看通道数值(两种的判断时机不同：每来一行 / 每来一帧)
    std::vector<Check> moreChecks;
    bool anyCheck = false;
    Trigger trigger = Trigger::Every;
    int n = 1;           // Count / Consecutive 的次数
    bool once = false;   // 触发过一次就不再触发，直到重新连接或手动复位
    int delayMs = 0;     // 触发后等多久再启动流程(设备还在打印时，等它打完)
    QString startFlow;   // 触发后启动哪个流程

    // 配置写法：
    // {"id": "upgrade", "name": "...", "enabled": true,
    //  "extract": {...}, "condition": {...}, "and" / "or": [{"extract": {...}, "condition": {...}}, ...](可选),
    //  "trigger": {"mode": "every" | "count" | "consecutive" | "rising" | "once", "n": 3, "once": true, "delayMs": 300},
    //  "startFlow": "DeviceUpgrade"}
    // "mode": "once" 是 every + once 的简写。
    // 别的来源："source": "bytes", "bytes": "79 | 1F"；"source": "timer", "intervalMs": 60000；"source": "disconnect"
    // (这几种不写 extract / condition)
    static bool fromJson(const QJsonObject &json, Rule &out, QString *error);
    QJsonObject toJson() const;
};

// 规则引擎：主窗口把设备发来的每一行交给 feedLine()，满足条件的规则发 triggered 信号。
//
// "连续"怎么算：只看提取得到字段的那些行。设备中间夹着别的输出(提取不到这个字段的行)
// 不打断计数；提取到了但条件不满足才算断开。
//
// 需求 4.3"避免设备重复输出相同数据时重复启动烧录"：
//   - 流程正在运行时(setBusy(true))，规则只记一条 suppressed，不触发，也不计数
//   - 需要的话给规则加 once，触发一次后就停用
class RuleEngine : public QObject
{
    Q_OBJECT

public:
    explicit RuleEngine(QObject *parent = nullptr);

    void setRules(const QList<Rule> &rules);  // 换规则时计数全部清零
    void updateRules(const QList<Rule> &rules);  // 只更新变量代入后的条件，保留同 ID 规则的触发状态
    const QList<Rule> &rules() const { return m_rules; }

    // 有流程在跑时设为 true，规则不再启动新流程
    void setBusy(bool busy) { m_busy = busy; }
    bool isBusy() const { return m_busy; }

    // 计数清零，once 规则重新可以触发。重新连接设备时调用
    void reset();

    void feedLine(const QString &line);
    // 设备发来的原始字节：按字节触发的规则拿它匹配(分几次收到也能拼上)
    void feedBytes(const QByteArray &data);
    // 设备断开了：按断开触发的规则触发一次
    void feedDisconnect();
    // 定时规则只在连着设备时走(没连着时触发了流程也发不出东西)。主窗口连上 / 断开时调
    void setTimersActive(bool active);
    // 通道数值规则(取值方式是 channel)不看文字行，而是每来一帧数据检查一遍：
    // 主窗口在一批帧(设备帧和 function 输出都写好)之后调 feedFrames。
    // 某一帧这个通道没有有效值(NaN、通道还没有)跟这条规则无关：不算满足，也不打断"连续"
    void setChannelReader(const ChannelReader &reader) { m_channelReader = reader; }
    void feedFrames(qint64 firstFrame, int count);
    bool hasChannelRules() const;

signals:
    // line：触发的那一行(通道数值规则是「温度 = 85」)；value：按规则的取值方式取到的值(通道数值规则是那个数)。
    // 主窗口把这两个交给流程，流程里写 ${TRIGGER_LINE}、${TRIGGER_VALUE}
    void triggered(const QString &ruleId, const QString &flowId, const QString &line, const QString &value);
    // 满足了但没触发(有流程在跑)，运行日志里写一条，方便知道为什么没反应
    void suppressed(const QString &ruleId, const QString &reason);
    // 提取到了值，但比较不了(比如按数值比却不是数字)：多半是提取方式写错了，不说的话只会默默地不触发
    void cannotEvaluate(const QString &ruleId, const QString &reason);

private:
    // 每条规则的计数状态，按规则编号存
    struct State
    {
        int matches = 0;  // Count：累计满足了几次；Consecutive、Rising：连续满足了几次
        bool active = false;  // Rising：现在算"满足着"(已经为这次满足触发过了)，不满足以后才再触发
        bool fired = false;  // once 规则触发过了
    };

    // 预处理过的通道数值规则：启动时解析好数值目标，热路径直接按 double 比较，不反复转字符串
    struct PreparedCheck
    {
        Check check;
        bool numeric = false;
        std::optional<double> expectedNumber;
    };
    struct PreparedChannelRule
    {
        Rule rule;
        bool numeric = false;
        std::optional<double> expectedNumber;
        std::vector<PreparedCheck> group;  // 组合条件：全部条件(含第一个)；单个条件时为空，走上面的快路径
    };

    // 一条规则拿到一个值以后：判断、计数、触发。context 写进 triggered 和日志(那一行，或者「温度 = 85」)
    // context 用到时才拼(通道数值规则每帧都要判断，绝大多数帧不触发，不用每帧拼「温度 = 85」)
    using ContextText = std::function<QString()>;
    void apply(const Rule &rule, const std::optional<QString> &value, const ContextText &context);
    // 组合条件的文字行规则：每个条件各取各的值，一个都没取到的行跟这条规则无关
    void applyGroup(const Rule &rule, const QString &line);
    // 组合条件的通道规则：这一帧所有通道都没有有效值时跟这条规则无关
    void applyChannelGroup(const PreparedChannelRule &item, qint64 frame);
    // 已经判断好满不满足(按字节、定时、断开)，后面计数、触发跟 apply 一样
    void fire(const Rule &rule, bool matched, const QString &value, const ContextText &context);
    // 通道数值热路径：只有真正触发时才格式化数值字符串
    void fireNumeric(const Rule &rule, bool matched, double number);
    void rebuildSources();  // 换了规则：按字节的写法重新解析，定时器重新建，通道规则预处理
    void applyRising(const Rule &rule, State &state, bool matched, const QString &value, const ContextText &context);

    ChannelReader m_channelReader;
    QList<Rule> m_rules;
    QList<PreparedChannelRule> m_channelRules;
    QHash<QString, State> m_states;  // QHash：按键查值的表，跟 Python 的 dict 一样
    bool m_busy = false;
    QHash<QString, BytePattern> m_patterns;     // 按字节触发的规则：解析好的写法
    QHash<QString, QByteArray> m_byteBuffers;   // 还没对上的字节
    QHash<QString, QTimer *> m_timers;          // 定时规则的定时器
    bool m_timersActive = false;
};

} // namespace Automation
