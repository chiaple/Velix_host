#include "ui/configdialog.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

#include "ui/theme.h"
#include "ui/helptext.h"

ConfigDialog::ConfigDialog(Mode mode, const QList<ConfigBundle::Part> &available, QWidget *parent)
    : QDialog(parent)
{
    const bool exporting = mode == Mode::Export;
    setWindowTitle(exporting ? tr("导出配置") : tr("导入配置"));

    auto *note = new QLabel(exporting ? tr("勾选要导出的部分，全部存进一个文件，可以拿到别的电脑上导入。背景图也会一起存进去")
                                      : tr("灰色的是文件里没有的部分。勾上的部分会换成文件里的；"
                                           "流程按方案合并：同一个方案更新，新方案加进来，现有的其他方案保留；"
                                           "文件区跟这台电脑上的合在一起，同一个文件用文件里的。"
                                           "导入前会自动备份当前完整配置，可从设置菜单选择「恢复导入前配置…」。"),
                            this);
    note->setProperty("role", "note");
    note->setWordWrap(true);
    HelpText::attach(note);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(note);
    for (ConfigBundle::Part part : ConfigBundle::allParts()) {
        const bool usable = available.contains(part);
        auto *box = new QCheckBox(usable ? ConfigBundle::label(part)
                                         : tr("%1(文件里没有)").arg(ConfigBundle::label(part)),
                                  this);
        // 文件区记的是这台电脑上的路径，换电脑多半对不上：导出时默认不勾(要备份可以自己勾上)
        box->setChecked(usable && !(exporting && part == ConfigBundle::Part::Files));
        box->setEnabled(usable);  // 不能用的灰掉，勾不上
        layout->addWidget(box);
        m_boxes.insert(int(part), box);
    }

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    QPushButton *ok = buttons->button(QDialogButtonBox::Ok);
    ok->setText(exporting ? tr("导出…") : tr("导入"));
    ok->setProperty("role", "primary");
    Theme::repolish(ok);
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    layout->addSpacing(8);
    layout->addWidget(buttons);

    // 一项都没勾时「导出 / 导入」按不了
    auto updateOk = [this, ok] { ok->setEnabled(!selected().isEmpty()); };
    for (QCheckBox *box : std::as_const(m_boxes))
        connect(box, &QCheckBox::toggled, this, updateOk);
    updateOk();

    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

QList<ConfigBundle::Part> ConfigDialog::selected() const
{
    QList<ConfigBundle::Part> parts;
    for (ConfigBundle::Part part : ConfigBundle::allParts()) {
        const QCheckBox *box = m_boxes.value(int(part));
        if (box && box->isEnabled() && box->isChecked())
            parts.append(part);
    }
    return parts;
}
