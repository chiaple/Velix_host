#include "ui/buttontile.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QLineEdit>
#include <QPushButton>

#include "ui/lineending.h"

ButtonTile::ButtonTile(const QString &title, QWidget *parent)
    : Tile(title, parent)
    , m_button(new QPushButton(this))
    , m_label(tr("按钮"))
{
    m_button->setObjectName(QStringLiteral("commandButton"));
    m_button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);  // 撑满整个控件
    connect(m_button, &QPushButton::clicked, this, &ButtonTile::press);
    setDragHandle(m_button);  // 按住按钮移动就是拖控件(见 Tile::setDragHandle)

    enableSettings();
    setContent(m_button);
    refreshButton();
}

void ButtonTile::press()
{
    if (m_command.isEmpty()) {
        openSettings();  // 还没设置命令，先去设置
        return;
    }
    emit commandRequested(m_command.toUtf8() + m_lineEnding);
}

void ButtonTile::refreshButton()
{
    m_button->setText(m_label);
    m_button->setToolTip(m_command.isEmpty() ? tr("还没设置命令，点一下去设置。按住拖动可以移动")
                                             : tr("发送：%1\n按住拖动可以移动").arg(m_command));
}

// 设置对话框：现做现用，exec() 会等用户点了确定或取消才返回
void ButtonTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("按钮设置"));

    auto *label = new QLineEdit(m_label, &dialog);

    auto *command = new QLineEdit(m_command, &dialog);
    command->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    command->setPlaceholderText(tr("比如 STOP"));
    command->setMinimumWidth(240);

    auto *ending = new QComboBox(&dialog);
    LineEnding::populate(ending, m_lineEnding);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("按钮文字"), label);
    form->addRow(tr("发送命令"), command);
    form->addRow(tr("行尾"), ending);
    form->addRow(buttons);

    if (dialog.exec() != QDialog::Accepted)
        return;

    m_label = label->text().trimmed().isEmpty() ? tr("按钮") : label->text().trimmed();
    m_command = command->text().trimmed();
    m_lineEnding = ending->currentData().toByteArray();
    refreshButton();
}

// 保存：{"label": "停止", "command": "STOP", "lineEnding": "\r\n"}
QJsonObject ButtonTile::saveSettings() const
{
    return {
        {"label", m_label},
        {"command", m_command},
        {"lineEnding", QString::fromLatin1(m_lineEnding)},
    };
}

void ButtonTile::loadSettings(const QJsonObject &settings)
{
    m_label = settings.value("label").toString(m_label);
    m_command = settings.value("command").toString();
    m_lineEnding = settings.value("lineEnding").toString(QStringLiteral("\r\n")).toLatin1();
    refreshButton();
}
