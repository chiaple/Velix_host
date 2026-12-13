#pragma once

#include <QComboBox>
#include <QHash>
#include <QStringList>
#include <functional>

#include "automation/variables.h"

class QWidget;
class FileStore;

namespace Automation {
class AutomationStore;
struct VariableInput;
struct VariableDecl;
}

// 运行流程前问变量的窗口：流程里用到了设了「运行前询问」的变量(序列号、批次、型号……)，
// 每个一行，有可选值的是下拉框，其余是输入框，先填上次的值；填得不对(不在可选值里、超出范围)「运行」是灰的。
// 点「运行」把填的值写回配置(下次默认填这次的)，返回 true；取消返回 false，流程不运行
namespace VariablePrompt {
class ChoiceBox : public QComboBox
{
public:
    explicit ChoiceBox(QWidget *parent = nullptr);
    void setChoices(const Automation::VariableInput &input, const QString &value);
    QString value() const;
    std::function<void()> refreshChoices;

protected:
    void showPopup() override;

private:
    QStringList m_choices;
    QHash<QString, QString> m_labels;
    bool m_initialized = false;
};

bool edit(QWidget *parent, const QString &name, Automation::VariableInput &input, const Automation::Variables &variables);
bool editDeclaration(QWidget *parent, Automation::VariableDecl &decl, const Automation::Variables &variables,
                     const Automation::Variables &occupied, const FileStore *files);
bool ask(QWidget *parent, Automation::AutomationStore *store, const QString &flowName, const QStringList &names,
         const QString &flowId = {});
}
