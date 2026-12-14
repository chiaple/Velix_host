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

    auto *note = new QLabel(exporting ? tr("勾选要导出的部分，全部保存到一个文件中，可在其他电脑上导入。背景图片也会一并保存")
                                      : tr("灰色表示文件中不包含的部分。勾选的部分将替换为文件中的内容；"
                                           "流程按方案合并，页面模板按名称合并：同一个更新，新的加进来，现有的其他保留。"
                                           "文件区是这台电脑自己的，不导出也不导入。"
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
        box->setChecked(usable);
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
