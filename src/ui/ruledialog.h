#pragma once

#include <QDialog>
#include <QList>

#include <functional>

#include "automation/flow.h"
#include "automation/rule.h"
#include "automation/variables.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QFormLayout;
class QLayout;
class QPushButton;
class QSpinBox;
class CheckGroupEditor;
class MatchEditor;

// 新建 / 修改一条触发规则：
//   名称、哪一行满足什么条件(MatchEditor，带「试一下」)、
//   怎么算触发(每次满足 / 累计 N 次 / 连续 N 次，可选只触发一次)、触发后等多久、启动哪个流程
//
// 跟流程编辑窗口一样：改的是副本，点「保存」交给 apply，返回问题就显示出来、窗口不关
class RuleDialog : public QDialog
{
    Q_OBJECT

public:
    using Apply = std::function<QStringList(const Automation::Rule &)>;

    RuleDialog(const Automation::Rule &rule, const QList<Automation::Flow> &flows, Apply apply,
               QWidget *parent = nullptr);

    // 条件的目标值旁边能插入的变量
    void setVariables(const Automation::Variables &variables);

private:
    void refresh();
    void save();

    Automation::Rule m_rule;
    Apply m_apply;

    QLineEdit *m_name;
    QComboBox *m_source;      // 看什么：一行 / 字节 / 定时 / 断开
    MatchEditor *m_match;
    CheckGroupEditor *m_more;  // 组合条件(第一个条件之外的)
    QLineEdit *m_bytes;       // 收到字节：等哪些字节
    QSpinBox *m_interval;     // 定时：间隔(秒)
    QFormLayout *m_form = nullptr;
    QLayout *m_triggerRow = nullptr;
    QComboBox *m_trigger;
    QSpinBox *m_count;
    QCheckBox *m_once;
    QSpinBox *m_delay;
    QComboBox *m_flow;
    QCheckBox *m_enabled;
    QLabel *m_error;
    QPushButton *m_save;
};
