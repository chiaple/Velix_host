#pragma once

#include <QToolButton>

#include "automation/variables.h"

class QLineEdit;

// 输入框旁边的「变量」按钮：点开列出所有变量(带现在的值)，选一个就在光标处插入 ${名字}。
// 用在条件的目标值、发送内容、日志这些写字的地方，不用自己记变量名、手打 ${}。
// 插进去的可以单独用，也可以跟别的字拼在一起，比如 SET ${N}
//
// 没有变量时自己藏起来。fileBy：哪些变量是绑定文件的，菜单里标出来(在条件里用的是它的值，比如 0x1234)
class VariableButton : public QToolButton
{
    Q_OBJECT

public:
    VariableButton(QLineEdit *target, QWidget *parent = nullptr);

    void setVariables(const Automation::Variables &variables,
                      const QHash<QString, QString> &fileKinds = QHash<QString, QString>());

private:
    QLineEdit *m_target;
};
