#pragma once

#include <QWidget>

#include <functional>

#include "automation/condition.h"
#include "automation/extractor.h"
#include "automation/variables.h"

class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QSpinBox;
class VariableField;

// "从一行里取什么、跟什么比"的表单：等待步骤、判断步骤、触发规则都用它。
//
//   取值方式 [关键字后面 ▾]
//   关键字   [INV Flash CRC]  [✓ 忽略大小写]
//   从第几位 [6]   取几位 [6]     (关键字后面的空格、冒号都算一位，原样数)
//   条件     [不等于 ▾]  [0x1234]  [变量 ▾] [按数值 ▾] [✓ 忽略大小写]
//   试一下   [把设备发的一行粘贴到这里]
//            取到 "0xb76a" → 满足
//
// 「试一下」是为了少踩坑：比如设备在关键字后面多了几个空格，按位置取就会取错，
// 贴一行进来马上能看出来，不用接板子反复试
class MatchEditor : public QWidget
{
    Q_OBJECT

public:
    explicit MatchEditor(QWidget *parent = nullptr);

    void setValue(const Automation::Extract &extract, const Automation::Condition &condition);
    // 按现在填的内容拼出配置。填得不对返回 false，error 里写原因
    bool value(Automation::Extract *extract, Automation::Condition *condition, QString *error) const;

    void setSampleLine(const QString &line);  // 「试一下」里预先填一行(比如命令行里最近收到的)
    // 能插入的变量。「试一下」时目标值里的变量换成现在的值再判断
    void setVariables(const Automation::Variables &variables);

    // 「通道数值」的通道下拉框列出哪些通道名。主窗口启动时设一次(编辑器各处都在用，挨个传太绕)
    static void setChannelNameProvider(const std::function<QStringList()> &provider);

signals:
    void changed();

private:
    void refresh();  // 按取值方式、运算符显示该填的项，并重新"试一下"

    QFormLayout *m_form;
    QComboBox *m_mode;
    QWidget *m_keywordRow;
    QLineEdit *m_keyword;
    QCheckBox *m_extractIgnoreCase;
    bool m_regexCaseSensitive = true;
    QSpinBox *m_position;  // 关键字后面第几位(从 1 数)
    QLineEdit *m_delimiter;
    QSpinBox *m_index;
    QSpinBox *m_offset;
    QSpinBox *m_length;
    QLineEdit *m_pattern;
    QLineEdit *m_path;
    QComboBox *m_channel;  // 通道数值：通道名(可以手打还没出现的通道)
    QComboBox *m_op;
    VariableField *m_expected;  // 目标值：手写，或者选一个变量
    Automation::Variables m_variables;
    QComboBox *m_compare;
    QCheckBox *m_ignoreCase;
    QLineEdit *m_sample;
    QLabel *m_result;
};
