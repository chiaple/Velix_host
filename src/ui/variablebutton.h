#pragma once

#include <QHash>
#include <QToolButton>
#include <QWidget>

#include "automation/variables.h"

class QLabel;
class QLineEdit;

// 输入框旁边的「变量 ▾」按钮：点开列出所有变量(带现在的值)，选一个发 chosen。
// 给了 target 输入框的话，还会在它的光标处插入 ${名字}(发送内容、日志这种要跟别的字拼在一起的地方用)。
//
// 没有变量时自己藏起来。kinds：哪些变量是绑定文件的，菜单里标出来(在条件里用的是它的值，比如 0x1234)
class VariableButton : public QToolButton
{
    Q_OBJECT

public:
    explicit VariableButton(QLineEdit *target = nullptr, QWidget *parent = nullptr);

    void setVariables(const Automation::Variables &variables,
                      const QHash<QString, QString> &kinds = QHash<QString, QString>());

signals:
    void chosen(const QString &name);

private:
    QLineEdit *m_target;
};

// 「手写或者选变量」的输入格，条件的目标值用：
//   手写：[0x1234                ] [变量 ▾]
//   选了变量：[变量 FLASH_TARGET · 现在是 0x1234] ✕ [变量 ▾]     ✕ 退回手写
// 存的时候选了变量就是 "${FLASH_TARGET}"，界面上不用看到、也不用手打 ${}
class VariableField : public QWidget
{
    Q_OBJECT

public:
    explicit VariableField(QWidget *parent = nullptr);

    QString text() const;               // 手写的文字，或者 "${名字}"
    void setText(const QString &text);  // 整个是一个变量就切到「选了变量」的样子
    void setPlaceholderText(const QString &text);
    void setVariables(const Automation::Variables &variables, const QHash<QString, QString> &kinds = {});

signals:
    void textChanged();

private:
    void showState();  // 按现在是手写还是选了变量，显示对应的控件

    QLineEdit *m_edit;
    QLabel *m_chip;            // 选了变量时显示「变量 X · 现在是 …」
    QToolButton *m_clear;      // ✕：退回手写
    VariableButton *m_button;
    QString m_variable;        // 选了的变量名；空 = 手写
    Automation::Variables m_variables;
};

// 把一段说明里的 ${名字} 换成好认的样子(强调色的变量名，后面淡色写现在的值)，返回富文本(HTML)。
// 流程编辑窗口的步骤卡片、规则列表用：不用看一串 ${...}
QString variablesRichText(const QString &plain, const Automation::Variables &variables);
