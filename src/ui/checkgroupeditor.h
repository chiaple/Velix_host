#pragma once

#include <QList>
#include <QStringList>
#include <QWidget>

#include <vector>

#include "automation/flow.h"
#include "automation/variables.h"

class QComboBox;
class QFormLayout;
class QLabel;
class QToolButton;
class QVBoxLayout;
class MatchEditor;

// 组合条件：等待、判断、循环条件在第一个条件之外再加的条件(Step::moreChecks)。
//
//   组合方式 [全部满足（并且） ▾]
//   ┌ 条件 2 ───────────────────── ✕ ┐
//   │ 判断对象 [文本行 / 变量值 ▾] [变量 ▾] │
//   │ (MatchEditor：取值方式、条件、试一下)  │
//   └──────────────────────────────┘
//   ＋ 添加条件
//
// 第一个条件仍由步骤窗口自己的表单编辑；这里只管后面几个和组合方式
class CheckGroupEditor : public QWidget
{
    Q_OBJECT

public:
    // allowVariable：每个条件可以判断变量(判断、循环)；等待只看设备发来的一行或通道
    CheckGroupEditor(bool allowVariable, const QStringList &variableNames, const Automation::Variables &variables,
                     QWidget *parent = nullptr);

    void setChecks(const std::vector<Automation::Check> &checks, bool any);
    // 填得不对返回 false，error 里写是第几个条件、什么原因
    bool value(std::vector<Automation::Check> *checks, bool *any, QString *error) const;
    int count() const { return int(m_rows.size()); }
    void setVariables(const Automation::Variables &variables);  // 目标值旁边能插入的变量

signals:
    void changed();

private:
    struct Row
    {
        QWidget *box = nullptr;
        QLabel *title = nullptr;
        QComboBox *source = nullptr;    // 文本行 / 变量值(allowVariable 时才有)
        QComboBox *variable = nullptr;
        QFormLayout *form = nullptr;    // 判断对象、变量这两行
        MatchEditor *match = nullptr;
    };
    void addRow(const Automation::Check &check);
    void removeRow(QWidget *box);
    void refresh();

    bool m_allowVariable;
    QStringList m_variableNames;
    Automation::Variables m_variables;
    QWidget *m_modeRow;
    QComboBox *m_mode;
    QVBoxLayout *m_rowsLayout;
    QToolButton *m_add;
    std::vector<Row> m_rows;
};
