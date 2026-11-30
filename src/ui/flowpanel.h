#pragma once

#include <functional>

#include <QHash>
#include <QJsonObject>
#include <QPointer>
#include <QWidget>

#include <QJsonArray>

#include "data/filestore.h"  // 要用里面的 FileStore::Match，光写 class FileStore; 不够

class GlowFader;
class QComboBox;
class QFrame;
class QSpinBox;
class QLabel;
class QToolButton;
class QTimer;
class QPushButton;
class QScrollArea;
class QVBoxLayout;
class CommandStore;

namespace Automation {
class AutomationStore;
class ProfileStore;
}

// 自动化流程(侧边栏的「自动化」标签)：
//   - 最上面：方案下拉框(一套流程 + 规则 + 文件区)和「管理」菜单(新建、改名、删除、导入、导出、格式说明)
//   - 状态卡片：空闲 / 正在运行哪个流程的哪一步，上次运行的结果，「停止」
//   - 「＋ 新建流程」：打开流程编辑窗口(FlowDialog)，一步步添加，不用手写 JSON
//   - 变量：每个变量一行，值可以直接改，也可以从下拉框里选文件区的文件名
//   - 流程列表：每个流程一行，点「运行」手动启动，⚙ 修改、✕ 删除
//   - 触发规则列表：每条规则一行，可以单独启用 / 停用，⚙ 修改、✕ 删除；「＋ 新建规则」打开 RuleDialog
//   - 最下面：流程运行时手动发送要不要先提示；「编辑 JSON」改整份配置
//
// 跟 CommandPanel 一样只管显示和编辑：配置存在 AutomationStore 里，
// 真正运行由主窗口接 runRequested / stopRequested 交给 FlowRunner，运行状态再通过下面两个函数告诉它
class FlowPanel : public QWidget
{
    Q_OBJECT

public:
    FlowPanel(Automation::AutomationStore *store, Automation::ProfileStore *profiles, const CommandStore *commands,
              FileStore *files, QWidget *parent = nullptr);

    // 运行状态。path 是「示例主流程 › 等版本号」这样的当前位置，没在运行时不用
    // flowId：正在跑的最外层流程的编号，按它找卡片发光(名字可能重复)；不传就沿用上次的
    void setRunState(bool running, const QString &path, const QString &flowId = QString());
    // 上次运行的结果，success 决定显示成绿色还是红色
    void setLastResult(const QString &text, bool success);
    // 运行监视：运行中每 0.2 秒问一次「在等什么、等了多久」(FlowRunner::monitorText)，写在当前步骤下面
    void setMonitorSource(const std::function<QString()> &source) { m_monitorSource = source; }
    // 上次失败停在哪个流程的第几步(从 0 数)，-1 = 没有：状态卡片上给「从第 N 步重跑」
    void setFailedStep(const QString &flowId, int step);

signals:
    void runRequested(const QString &flowId);
    // 从流程的第 step 步(从 0 数)开始跑，前面的跳过
    void resumeRequested(const QString &flowId, int step);
    void stopRequested();

private:
    void rebuild();
    // 正在运行的流程那张卡片：边框变成强调色、慢慢呼吸(GlowFader)，停了慢慢熄灭
    void updateRunningCard();
    void paintRunningCard();
    QWidget *createFlowRow(int index);
    QWidget *createRuleRow(int index);
    QWidget *createVariableRow(const QString &name, const QString &value);
    // 绑定了文件的变量 → 「文件 · 按标签」这样的说明。编辑步骤、规则时「变量」菜单里标出来
    QHash<QString, QString> variableKinds() const;
    void editJson();
    void loadExample();
    void editFlow(const QString &id);  // id 为空表示新建
    void removeFlow(const QString &id);
    void editRule(const QString &id);  // id 为空表示新建
    void removeRule(const QString &id);
    void newVariable();
    // keep：保留的变量(流程之间不重置、写回配置)
    void setVariable(const QString &name, const QString &value, FileStore::Match fileBy, bool keep);
    // 填变量的下拉框：按文件夹分组，按标签找就只列标签(后面跟着文件名)，按名字找就只列文件名，不限就都列。
    // 返回「显示的文字 → 变量的值」，选了一项或者搜索选中以后，用它换回真正的值
    QHash<QString, QString> fillVariableBox(QComboBox *box, FileStore::Match fileBy) const;
    void removeVariable(const QString &name);
    // 改了变量表的配置交给 applyConfig；有问题弹窗说明，返回是否换上了
    bool applyVariables(const QJsonObject &variables, const QString &failTitle);
    // 换一份配置(界面上改流程 / 规则都走这里)：有问题返回问题列表，配置不变。
    // 流程正在运行时先问一下，因为换配置会停掉它
    QStringList applyConfig(const QJsonObject &json);

    // ---- 方案 ----
    void rebuildProfiles();      // 下拉框按方案列表重新填
    void switchProfile(int index, const QJsonArray &carried = QJsonArray());
    // 换方案会停掉正在运行的流程：运行中先问一下，返回 true 表示可以继续
    bool confirmStop(const QString &action);
    void newProfile();
    void renameProfile();
    void removeProfile();
    void importProfile();
    void exportProfile();
    // 换过去的方案里「传输文件」要的文件，这台电脑的文件区里没有：提醒一下。
    // carried：导入的方案文件里带的文件区(以前的版本导出的)，里面有缺的就问要不要加进文件区
    void reportMissingFiles(const QJsonArray &carried = QJsonArray());

    // 「格式说明」：预览格式说明(排好版)，底下两个复制按钮：
    //   复制给 AI —— 说明 + 当前方案的配置 + 写需求的地方，粘贴给 AI 就能让它照着写
    //   只复制说明
    void showReference(QWidget *parent);
    QString aiText() const;  // 「复制给 AI」复制的内容

    Automation::AutomationStore *m_store;
    Automation::ProfileStore *m_profiles;
    const CommandStore *m_commands;
    FileStore *m_files;
    bool m_running = false;
    bool m_settingVariable = false;  // 正在换变量：弹窗抢走焦点时输入框又发一次「改完了」，不能再换一次

    QLabel *m_stateLabel;    // ● 空闲 / ● 运行中
    QLabel *m_pathLabel;     // 当前在哪一步
    QLabel *m_resultLabel;   // 上次的结果
    QPushButton *m_stopButton;
    QLabel *m_monitorLabel = nullptr;   // 在等什么、等了多久、第几次、共多久
    QToolButton *m_resumeButton = nullptr;  // 「从第 N 步重跑」，旁边的箭头选别的步
    QTimer *m_monitorTimer = nullptr;
    std::function<QString()> m_monitorSource;
    QString m_failedFlow;
    int m_failedStep = -1;
    void updateResumeButton();
    QVBoxLayout *m_rows;     // 流程、规则的行，最后是个弹簧
    QScrollArea *m_scroll;
    QWidget *m_empty;        // 还没有配置时的说明和「加入示例」
    QWidget *m_createRow;    // 空的时候的「＋ 新建流程」；配置读不进来时藏起来
    QWidget *m_settings;     // 列表最后的「运行设置」：连接后自动运行、运行时手动发送
    QFrame *m_status = nullptr;  // 状态卡片：运行中或者有上次结果时才显示
    bool m_hasResult = false;
    QComboBox *m_manualSend;
    QComboBox *m_onConnectFlow;   // 连接后自动运行哪个流程(第一项是不自动运行)
    QSpinBox *m_onConnectDelay;   // 连上后等多久
    QHash<QString, QFrame *> m_flowCards;  // 流程编号 → 卡片，每次重建列表重填
    QString m_runningFlowId;               // 正在运行的流程编号，没在运行是空的
    QPointer<QFrame> m_glowCard;           // 正在发光(或正在熄灭)的那张卡片；列表重建后会变成空
    QPointer<QWidget> m_glowBorder;        // 盖在那张卡片上画呼吸边框的小控件(卡片删了它跟着没)
    GlowFader *m_runGlow = nullptr;
    QList<QPushButton *> m_runButtons;  // 运行中这些按钮变灰：同一时间只跑一个流程
    QComboBox *m_profileBox;
};
