#pragma once

#include <QDialog>
#include <QList>

#include <functional>
#include <vector>

#include "automation/flow.h"
#include "automation/variables.h"

class QLabel;
class QLineEdit;
class QVBoxLayout;
class CommandStore;
class FileStore;

// 编辑一个流程：名字 + 一串步骤，每一步一张小卡片，可以上下移、修改、删除。
// 判断步骤下面缩进显示两个分支「满足时」「不满足时」，分支里也能再加步骤(包括再嵌一个判断)。
//
//   1  发送   f                               ↑ ↓ ⚙ ✕
//   2  判断   INV Flash CRC != "0x1234"        ↑ ↓ ⚙ ✕
//        满足时
//        2.1  调用  「Flash 升级」              ↑ ↓ ⚙ ✕
//        [＋ 添加步骤]
//        不满足时
//        [＋ 添加步骤]
//   [＋ 添加步骤]
//
// 窗口里改的是一份副本，点「保存」才交给 apply 去换掉存储里的那个流程。
// apply 返回问题列表(比如调用的子流程不存在)，有问题就显示出来、窗口不关
class FlowDialog : public QDialog
{
    Q_OBJECT

public:
    // std::function：能装任何"可以调用的东西"(普通函数、lambda)的变量，
    // 跟 C 里的函数指针一个用途，但 lambda 能带着它捕获的变量一起传进来
    using Apply = std::function<QStringList(const Automation::Flow &)>;

    FlowDialog(const Automation::Flow &flow, const QList<Automation::Flow> &allFlows, const CommandStore *commands,
               const FileStore *files, const Automation::Variables &variables,
               const QHash<QString, QString> &variableKinds, Apply apply, QWidget *parent = nullptr);

private:
    void rebuild();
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
    Automation::Variables m_variables;  // 步骤里能插入的变量；传输步骤选文件时也能选变量
    QHash<QString, QString> m_variableKinds;  // 绑定文件的变量是哪种(「文件 · 按标签」)
    Apply m_apply;

    QLineEdit *m_name;
    QWidget *m_list;           // 放所有卡片的容器，重做时整个换掉
    QVBoxLayout *m_listLayout;
    QLabel *m_error;
};
