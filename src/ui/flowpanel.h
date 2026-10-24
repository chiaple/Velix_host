#pragma once

#include <QWidget>

class QComboBox;
class QLabel;
class QPushButton;
class QScrollArea;
class QVBoxLayout;
class CommandStore;

namespace Automation {
class AutomationStore;
}

// 自动化流程(侧边栏的「流程」标签)：
//   - 最上面一张状态卡片：空闲 / 正在运行哪个流程的哪一步，上次运行的结果，「停止」
//   - 流程列表：每个流程一行，点「运行」手动启动
//   - 触发规则列表：每条规则一行，可以单独启用 / 停用
//   - 最下面：流程运行时手动发送要不要先提示；「编辑 JSON」改整份配置
//
// 跟 CommandPanel 一样只管显示和编辑：配置存在 AutomationStore 里，
// 真正运行由主窗口接 runRequested / stopRequested 交给 FlowRunner，运行状态再通过下面两个函数告诉它
class FlowPanel : public QWidget
{
    Q_OBJECT

public:
    FlowPanel(Automation::AutomationStore *store, const CommandStore *commands, QWidget *parent = nullptr);

    // 运行状态。path 是「示例主流程 › 等版本号」这样的当前位置，没在运行时不用
    void setRunState(bool running, const QString &path);
    // 上次运行的结果，success 决定显示成绿色还是红色
    void setLastResult(const QString &text, bool success);

signals:
    void runRequested(const QString &flowId);
    void stopRequested();

private:
    void rebuild();
    QWidget *createFlowRow(int index);
    QWidget *createRuleRow(int index);
    void editJson();
    void loadExample();

    Automation::AutomationStore *m_store;
    const CommandStore *m_commands;
    bool m_running = false;

    QLabel *m_stateLabel;    // ● 空闲 / ● 运行中
    QLabel *m_pathLabel;     // 当前在哪一步
    QLabel *m_resultLabel;   // 上次的结果
    QPushButton *m_stopButton;
    QVBoxLayout *m_rows;     // 流程、规则的行，最后是个弹簧
    QScrollArea *m_scroll;
    QWidget *m_empty;        // 还没有配置时的说明和「加入示例」
    QComboBox *m_manualSend;
    QList<QPushButton *> m_runButtons;  // 运行中这些按钮变灰：同一时间只跑一个流程
};
