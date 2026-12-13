#pragma once

#include <QDialog>
#include <QList>

#include <functional>
#include <vector>

#include "automation/flow.h"
#include "automation/variables.h"

class QLabel;
class QLineEdit;
class QPushButton;
class QStackedWidget;
class QTimer;
class QVBoxLayout;
class CodeEditor;
class CommandStore;
class FileStore;

namespace Automation {
class AutomationStore;
}

// 编辑一个流程：支持「图形步骤」与「代码视图」1:1 双向同步编辑。
// 顶部可声明流程参数（供子流程调用传参）与局部变量，并自动列出步骤内写入的变量来源。
// 窗口里改的是一份副本，点「保存」才交给 apply 去换掉存储里的那个流程。
// apply 返回问题列表(比如调用的子流程不存在)，有问题就显示出来、窗口不关
class FlowDialog : public QDialog
{
    Q_OBJECT

public:
    // std::function：能装任何"可以调用的东西"(普通函数、lambda)的变量，
    // 跟 C 里的函数指针一个用途，但 lambda 能带着它捕获的变量一起传进来
    using Apply = std::function<QStringList(const Automation::Flow &)>;
    static constexpr int kCodeCheckDelayMs = 500;  // 代码视图停止输入多久后检查语法

    FlowDialog(const Automation::Flow &flow, const QList<Automation::Flow> &allFlows, const CommandStore *commands,
               const FileStore *files, const Automation::Variables &variables, Apply apply, QWidget *parent = nullptr,
               const Automation::AutomationStore *store = nullptr);

signals:
    void globalValueChanged();

private:
    void rebuild();
    QWidget *createVariablesPanel();
    QWidget *createGlobalsPanel();
    QWidget *createRunInputsPanel();
    void editGlobal(const QString &existingName = {});
    Automation::VariableDecl globalDeclaration(const QString &name) const;
    void setGlobalValue(const QString &name, const QString &value);
    void addRunInput();
    void editRunInput(const QString &name);
    void addParam();
    void addLocal();
    void switchToCode();
    // 解析代码视图并标出错误(出错行标红、下方显示原因)；成功时 parsed 写解析结果
    bool checkCode(Automation::Flow *parsed);
    bool syncFromCode();  // 解析成功就换掉图形视图里的流程
    void switchToVisual();
    void formatCode();
    Automation::Variables globalVariables() const;
    Automation::Variables effectiveVariables() const;

    // 把一串步骤(流程本身的，或者某个判断的分支)排成卡片，放进 layout
    void addStepList(std::vector<Automation::Step> *steps, const QString &numberPrefix, QVBoxLayout *layout);
    QWidget *createStepCard(std::vector<Automation::Step> *steps, int index, const QString &number);
    QWidget *createAddButton(std::vector<Automation::Step> *steps);
    void addStep(std::vector<Automation::Step> *steps, Automation::Step::Type type);
    bool editStep(Automation::Step &step);  // 打开步骤对话框，点了确定返回 true
    void save();

    Automation::Flow m_flow;  // 正在编辑的副本
    QList<Automation::Flow> m_allFlows;
    const CommandStore *m_commands;
    const FileStore *m_files;
    const Automation::AutomationStore *m_store;
    Automation::Variables m_variables;  // 全局变量；叠加流程参数与局部变量后传给步骤
    Apply m_apply;

    QLineEdit *m_name;
    QPushButton *m_visualTab;
    QPushButton *m_codeTab;
    QStackedWidget *m_pages;
    QWidget *m_list;           // 放所有卡片的容器，重做时整个换掉
    QVBoxLayout *m_listLayout;
    CodeEditor *m_codeEditor;
    QLabel *m_error;
    QLabel *m_idLabel = nullptr;
    bool m_idLocked = true;  // 已保存过的流程：规则、子流程按编号引用它，编号不能改
    QTimer *m_checkTimer;  // 代码视图停止输入后延时检查
};
