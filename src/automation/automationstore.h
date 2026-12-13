#pragma once

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QSet>
#include <QStringList>

#include <optional>

#include "automation/flow.h"
#include "automation/rule.h"
#include "automation/variables.h"

class CommandStore;
class FileStore;

namespace Automation {

// 变量的填写方式(配置里变量写成对象时的几项，都可以不写)：
//   "ask": true          每次运行用到它的流程前弹窗问(产线上填序列号、批次、选型号)，上次填的当默认值
//   "label": "板子序列号"  问的时候显示的说明，不写就显示变量名
//   "choices": ["A", "B"]  只能从这几个里选(下拉框)
//   "choicesFrom": "checksumModels"  可选值由程序生成，代替 choices：checksumModels 全部校验模型、
//                  fileFolders 文件区里现有的文件夹(跟着文件区实时变)
//   "min": 0, "max": 24    是数字，不能超出范围(写一个也行)
// 可选值来源："checksumModels" = 全部校验模型，"fileFolders" = 文件区的文件夹。不认识的来源 known 为 false
QStringList choiceSourceValues(const QString &source, bool *known = nullptr);
// fileFolders 从哪个文件区取(主窗口启动时设一次)
void setChoiceSourceFiles(const FileStore *files);
// 代码视图里的写法 checksum_models <-> 配置里的 checksumModels
QString choiceSourceCodeName(const QString &source);
QString choiceSourceFromCodeName(const QString &codeName);

struct VariableInput
{
    bool ask = false;
    QString label;
    QStringList choices;    // 有 choicesFrom 时是生成出来的列表
    QString choicesFrom;    // 可选值来源，见 choiceSourceValues
    std::optional<double> min;
    std::optional<double> max;
    QString choicesScript;
    bool allowCustom = false;
    QHash<QString, QString> choiceLabels;  // 候选值 → 显示名称
    QString choiceError;
    QStringList choiceDependencies;
    bool isDefault() const
    {
        return !ask && label.isEmpty() && choices.isEmpty() && choicesFrom.isEmpty() && choicesScript.isEmpty()
               && !allowCustom && !min && !max;
    }
    // 这个值能不能用：不在可选值里、不是数字、超出范围时返回原因，能用返回空
    QString check(const QString &value) const;
};

VariableInput resolveVariableChoices(VariableInput input, const Variables &variables);

// 所有规则和流程，以及"流程运行时手动发送怎么办"。存在 workspace.json 的 "automation" 里：
// {"manualSend": "ask", "onConnect": {"flow": "Boot", "delayMs": 500}, "variables": {...}, "rules": [...], "flows": [...]}
//
// 规则、流程各存两份：
//   rules() / flows()               配置里写的样子，${变量} 原样留着。编辑界面、保存文件用
//   runtimeRules() / runtimeFlows() 变量换成值以后的。交给规则引擎和执行引擎运行
// 读配置时两份一起做好，变量没定义、换完以后写法不对(比如目标值不是数字)都算错，整份不换
//
// 读进来时整体校验，有错就不改动现在的配置(要么全换，要么不换)，免得一半新一半旧。
// 启动时从文件读，万一读不进来(手改坏了、或者是以后新版本写的)，原样保留那份 JSON，
// 保存时照写回去，用户的配置不会因为这次读不懂就被清空
class AutomationStore : public QObject
{
    Q_OBJECT

public:
    // 流程正在运行时，用户在命令行 / 指令台 / 按钮上手动发送：
    enum class ManualSend {
        Ask,    // 弹窗问一下，确认了才发(默认)
        Allow,  // 不问，直接发
    };

    explicit AutomationStore(QObject *parent = nullptr);

    const QList<Rule> &rules() const { return m_rules; }
    const QList<Flow> &flows() const { return m_flows; }
    const Flow *findFlow(const QString &id) const;
    const Variables &variables() const { return m_variables; }
    // 变量怎么填(运行前问、下拉、数字范围)，没设过的是默认(随便填)
    // 可选值来源(choicesFrom)在这里展开成当前的列表
    VariableInput variableInput(const QString &name, const Variables &overrides = {}) const;
    // 运行这个流程前要问的变量：流程(连同它调用的子流程)里用到的、设了 "ask" 的，按名字排
    QStringList askVariables(const QString &flowId) const;
    // 一次改几个变量的值(运行前问到的)：先查能不能用，有一个不行就都不改、返回 false；
    // 改了就重新代入运行用的那份，下次问的时候默认填这次的
    bool setVariableValues(const QMap<QString, QString> &values, QString *error = nullptr);

    // 保留的变量("keep": true)：每次流程开始不回到初始值，接着用上次的值；所有流程共用；值写回配置，重启也在
    bool isKept(const QString &name) const { return m_keptVariables.contains(name); }
    QSet<QString> keptVariables() const { return m_keptVariables; }
    // 流程改了保留的变量：记下现在的值(保存配置、换方案、function 的 ctx.var 都用它)。
    // 不发 changed：流程可能每秒改很多次，不能每次都重建界面，只发 keptValueChanged 让界面改那一格
    void updateKeptValue(const QString &name, const QString &value);
    // 控件(滑条、旋钮、数值输入、状态灯)绑定了这个变量：变成共享的(保留的)，控件和流程改的值都记住、重启也在。
    // 界面上没有「保留值」开关了，变量由绑定它的东西决定怎么用。没有这个变量返回 false
    bool share(const QString &name);
    // 工作台控件修改共享参数；只允许已定义的「静态」文本变量。
    bool setSharedValue(const QString &name, const QString &value);
    // 静态变量改动后重新代入规则 / 流程模板；失败时保留上一次可用的运行配置。
    void refreshRuntimeValues();
    const QList<Rule> &runtimeRules() const { return m_runtimeRules; }
    const QList<Flow> &runtimeFlows() const { return m_runtimeFlows; }

    ManualSend manualSend() const { return m_manualSend; }
    void setManualSend(ManualSend mode);

    // 连接后自动运行：连上下位机(串口、网络这些真连接，不含 CSV 文件和录制回放)后，等 delayMs 毫秒运行这个流程。
    // flow 空 = 不自动运行
    QString onConnectFlow() const { return m_onConnectFlow; }
    int onConnectDelayMs() const { return m_onConnectDelayMs; }
    void setOnConnect(const QString &flowId, int delayMs);

    void setRuleEnabled(const QString &ruleId, bool enabled);

    // 读一份配置。有错返回 false、errors 里每条一个问题，现在的配置不变。
    // 指令台里找不到的指令只算提醒(warnings)，不挡着保存：运行到那一步时再报失败
    bool load(const QJsonObject &json, const CommandStore *commands, QStringList *errors,
              QStringList *warnings = nullptr);
    QJsonObject toJson() const;

    // 启动时从文件恢复：读不进来就原样保留，返回读不进来的原因(读进来了返回空)
    QStringList restore(const QJsonObject &json, const CommandStore *commands);
    // 现在用的是不是一份读不进来、原样留着的配置(这时不能随手用示例把它盖掉)
    bool hasUnparsed() const { return !m_unparsed.isEmpty(); }

    // 代码视图的 var 声明：flow 用到的方案变量(参数、局部变量除外)，带上值和运行前询问等设置
    QList<VariableDecl> declarationsFor(const Flow &flow) const;
    // 把 var 声明写进配置的 "variables"：有就改值 / 询问 / 说明 / 可选值(其他设置保留)，没有就新建
    static void mergeDeclarations(QJsonObject &config, const QList<VariableDecl> &decls);

    // 一份能直接用「测试数据」跑的示例：握手测试、调用子流程，再加一条(默认停用的)规则
    static QJsonObject example();

signals:
    // 有任何变化(保存配置文件用)
    void changed();
    void keptValueChanged(const QString &name, const QString &value);
    void runtimeValuesChanged();
    // 分开发，免得牵连：只是启用 / 停用一条规则，正在运行的流程不该被打断
    void rulesChanged();
    void flowsChanged();

private:
    QList<Rule> m_rules;
    QList<Flow> m_flows;
    Variables m_variables;
    QSet<QString> m_keptVariables;
    QMap<QString, VariableInput> m_variableInputs;  // 只存不是默认的
    QStringList withChoiceDependencies(QStringList names) const;
    QList<Rule> m_runtimeRules;
    QList<Flow> m_runtimeFlows;
    // 改了会影响运行用的那份(读配置时就代入)的变量：规则里写了 ${名字} 的，
    // 和流程里写了、又不是运行中才换的。别的静态变量改了不用重新代入(流程可能每秒改很多次)
    QSet<QString> m_loadTimeNames;
    void updateLoadTimeNames();
    ManualSend m_manualSend = ManualSend::Ask;
    QString m_onConnectFlow;
    int m_onConnectDelayMs = 0;
    QJsonObject m_unparsed;  // 读不进来的那份配置，原样存回去
};

} // namespace Automation
