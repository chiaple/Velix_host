#include "ui/variablebutton.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QRegularExpression>

#include "ui/theme.h"

VariableButton::VariableButton(QLineEdit *target, QWidget *parent)
    : QToolButton(parent)
    , m_target(target)
{
    setText(tr("变量 ▾"));
    setToolTip(target ? tr("插入一个变量：运行时换成变量现在的值") : tr("选一个变量：运行时换成变量现在的值"));
    setPopupMode(QToolButton::InstantPopup);  // 一点就弹出菜单
    setProperty("role", "variableButton");
    setMenu(new QMenu(this));
    hide();  // 有变量才显示
}

void VariableButton::setVariables(const Automation::Variables &variables, const QHash<QString, QString> &kinds)
{
    QMenu *menu = this->menu();
    menu->clear();
    for (auto it = variables.cbegin(); it != variables.cend(); ++it) {
        const QString name = it.key();
        // 菜单里写：FLASH_TARGET  =  0x1234  (文件 · 按标签)
        QString text = tr("%1  =  %2").arg(name, it.value().isEmpty() ? tr("(空)") : it.value());
        if (kinds.contains(name))
            text += tr("  (%1)").arg(kinds.value(name));
        connect(menu->addAction(text), &QAction::triggered, this, [this, name] {
            if (m_target) {
                // insert：在光标处插入(选中了一段就替换那一段)，跟打字一样
                m_target->insert(QStringLiteral("${%1}").arg(name));
                m_target->setFocus();
            }
            emit chosen(name);
        });
    }
    setVisible(!variables.isEmpty());
}

VariableField::VariableField(QWidget *parent)
    : QWidget(parent)
    , m_edit(new QLineEdit(this))
    , m_chip(new QLabel(this))
    , m_clear(new QToolButton(this))
    , m_button(new VariableButton(nullptr, this))
{
    m_chip->setProperty("role", "variableChip");
    Theme::setButtonIcon(m_clear, QStringLiteral("close"), QStringLiteral("iconText"), 10);
    m_clear->setToolTip(tr("不使用变量，改为手动填写"));

    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);
    layout->addWidget(m_edit, 1);
    layout->addWidget(m_chip, 1);
    layout->addWidget(m_clear);
    layout->addWidget(m_button);

    connect(m_edit, &QLineEdit::textChanged, this, &VariableField::textChanged);
    connect(m_button, &VariableButton::chosen, this, [this](const QString &name) {
        m_variable = name;  // 整格换成这个变量
        showState();
        emit textChanged();
    });
    connect(m_clear, &QToolButton::clicked, this, [this] {
        m_variable.clear();
        showState();
        m_edit->setFocus();
        emit textChanged();
    });
    showState();
}

QString VariableField::text() const
{
    return m_variable.isEmpty() ? m_edit->text() : QStringLiteral("${%1}").arg(m_variable);
}

void VariableField::setText(const QString &text)
{
    m_variable = Automation::wholeVariable(text);
    m_edit->setText(m_variable.isEmpty() ? text : QString());
    showState();
}

void VariableField::setPlaceholderText(const QString &text)
{
    m_edit->setPlaceholderText(text);
}

void VariableField::setVariables(const Automation::Variables &variables, const QHash<QString, QString> &kinds)
{
    m_variables = variables;
    m_button->setVariables(variables, kinds);
    showState();
}

void VariableField::showState()
{
    const bool chosen = !m_variable.isEmpty();
    m_edit->setVisible(!chosen);
    m_chip->setVisible(chosen);
    m_clear->setVisible(chosen);
    if (chosen) {
        m_chip->setText(m_variables.contains(m_variable)
                            ? tr("变量 %1 · 现在是 %2").arg(m_variable, m_variables.value(m_variable))
                            : tr("变量 %1(没有这个变量)").arg(m_variable));
    }
}

QString variablesRichText(const QString &plain, const Automation::Variables &variables)
{
    // 先把整段转成 HTML 安全的文字(< > & 之类转义)，再把 ${名字} 换成带颜色的片段。
    // 颜色从主题取(Theme::color)，不写死：夜间 / 白天、用户改过的颜色都跟着变
    static const QRegularExpression re(QStringLiteral(R"(\$\{\s*([A-Za-z_][A-Za-z0-9_]*)\s*\})"));
    const QString accent = Theme::color(QStringLiteral("accent")).name();
    const QString muted = Theme::color(QStringLiteral("mutedText")).name();
    QString html;
    qsizetype last = 0;
    auto it = re.globalMatch(plain);
    while (it.hasNext()) {
        const QRegularExpressionMatch match = it.next();
        html += plain.mid(last, match.capturedStart() - last).toHtmlEscaped();
        const QString name = match.captured(1);
        html += QStringLiteral("<span style=\"color:%1; font-weight:600;\">%2</span>").arg(accent, name.toHtmlEscaped());
        if (variables.contains(name)) {
            html += QStringLiteral("<span style=\"color:%1;\"> = %2</span>")
                        .arg(muted, variables.value(name).toHtmlEscaped());
        }
        last = match.capturedEnd();
    }
    html += plain.mid(last).toHtmlEscaped();
    return html;
}
