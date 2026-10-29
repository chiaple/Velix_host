#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>

#include <vector>

#include "automation/condition.h"
#include "automation/extractor.h"
#include "comm/filetransfer.h"
#include "data/commandstore.h"
#include "data/filestore.h"

namespace Automation {

// 流程里的一步。不同类型用到不同的字段，没用到的保持默认值。
// 跟单片机里"一个 struct 装下所有类型的消息，用 type 区分"是一个做法
struct Step
{
    enum class Type {
        Send,    // 发送：引用指令台里的指令(command)，或者直接写内容(data)
        Wait,    // 等一行满足条件的数据，带超时和重试
        Delay,   // 延时
        If,      // 条件分支：拿"最近等到的那一行"判断，满足走 then，不满足走 else
        Log,     // 写一条运行日志
        Return,  // 结束当前流程，返回成功或失败
        Call,    // 调用子流程，拿到它的结果再决定往下走还是一起失败
        Transfer,  // 传输文件区里的一个文件(XMODEM / YMODEM / 原样发送)，传完再往下走
        Sound,     // 放提示音(比如流程完成了提醒一下)，不等声音放完就往下走
    };

    Type type = Type::Log;
    QString id;  // 可选，日志里显示，方便认出是哪一步

    // Send
    QString command;  // 指令台里指令的编号；写了这个就不看下面三项
    Command inlineCommand;  // 直接写在步骤里的内容(复用指令的格式：文本 / 十六进制、行尾)

    // Wait、If
    Extract extract;
    Condition condition;
    // Wait
    int timeoutMs = 1000;
    int retries = 0;            // 超时后再等几次
    bool resendOnRetry = false;  // 重试前把上一次发送的内容再发一遍
    bool continueOnTimeout = false;  // 次数用完：false 流程失败，true 记一笔接着往下走

    // Delay
    int ms = 0;

    // If：两个分支里可以再放任意步骤(包括 if、call)。
    // 用 std::vector 而不是 QList：Step 里面装 Step 的列表，这时 Step 还没定义完，
    // C++17 起 std::vector 明确允许这样用
    std::vector<Step> thenSteps;
    std::vector<Step> elseSteps;

    // Log、Return
    QString message;
    // Return
    bool success = true;

    // Call
    QString flow;
    bool continueOnFail = false;  // 子流程失败了：false 一起失败，true 记一笔接着往下走(Transfer 也用)

    // Sound：引擎只说"放哪个、放多久"，真正放声音的是界面(SoundPlayer)
    QString sound = QStringLiteral("done");  // 内置的(done、error、notice、alarm、chime)，或者用户导入的文件名
    int durationMs = 0;                      // 0：放一遍；大于 0：循环放这么久再停
    static constexpr int kMaxSoundMs = 600000;  // 最长 10 分钟

    // Transfer
    QString file;                     // 文件区里文件的编号、名字或标签
    FileStore::Match fileBy = FileStore::Match::Any;  // 只按名字 / 只按标签找；不写两种都找
    bool ownTransferOptions = false;  // false：用文件区里给这个文件设好的传输方式
    TransferOptions transferOptions;  // ownTransferOptions 为 true 时用这个

    // 读配置。where 是这一步的位置，出错时拼进 error，比如"第 2 步(if) → then 第 1 步"
    static bool fromJson(const QJsonObject &json, Step &out, const QString &where, QString *error);
    QJsonObject toJson() const;
};

// 一个流程：编号、名字、一串步骤
struct Flow
{
    QString id;
    QString name;
    std::vector<Step> steps;

    // {"id": "DeviceUpgrade", "name": "设备升级", "steps": [...]}
    static bool fromJson(const QJsonObject &json, Flow &out, QString *error);
    QJsonObject toJson() const;
};

QString stepTypeName(Step::Type type);  // "send"、"wait"……日志和出错信息里用

} // namespace Automation
