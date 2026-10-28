#include "ui/variablebutton.h"

#include <QLineEdit>
#include <QMenu>

VariableButton::VariableButton(QLineEdit *target, QWidget *parent)
    : QToolButton(parent)
    , m_target(target)
{
    setText(tr("变量 ▾"));
    setToolTip(tr("插入一个变量：运行时换成变量现在的值"));
    setPopupMode(QToolButton::InstantPopup);  // 一点就弹出菜单
    setProperty("role", "variableButton");
    setMenu(new QMenu(this));
    hide();  // 有变量才显示
}

void VariableButton::setVariables(const Automation::Variables &variables, const QHash<QString, QString> &fileKinds)
{
    QMenu *menu = this->menu();
    menu->clear();
    for (auto it = variables.cbegin(); it != variables.cend(); ++it) {
        const QString name = it.key();
        // 菜单里写：FLASH_TARGET  =  0x1234  (文件 · 标签)
        QString text = tr("%1  =  %2").arg(name, it.value().isEmpty() ? tr("(空)") : it.value());
        if (fileKinds.contains(name))
            text += tr("  (%1)").arg(fileKinds.value(name));
        connect(menu->addAction(text), &QAction::triggered, this, [this, name] {
            // insert：在光标处插入(选中了一段就替换那一段)，跟打字一样
            m_target->insert(QStringLiteral("${%1}").arg(name));
            m_target->setFocus();
        });
    }
    setVisible(!variables.isEmpty());
}
