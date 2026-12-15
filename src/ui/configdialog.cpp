#include "ui/configdialog.h"

#include <QCheckBox>
#include <QGridLayout>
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

    auto *note = new QLabel(exporting
        ? tr("选中的配置将保存到一个 .velix 文件。文件区只保存索引和位置，不包含文件内容。")
        : tr("勾选的配置将替换现有内容，流程按方案合并，页面模板按名称合并，在线位置按连接合并。文件区会替换索引并恢复目录关联，请只导入可信配置。"), this);
    note->setProperty("role", "note");
    note->setWordWrap(true);
    note->setMaximumWidth(570);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(note);
    auto *grid = new QGridLayout;
    layout->addLayout(grid);
    int index = 0;
    for (ConfigBundle::Part part : ConfigBundle::allParts()) {
        const bool usable = available.contains(part);
        auto *box = new QCheckBox(usable ? ConfigBundle::label(part)
                                         : tr("%1(文件里没有)").arg(ConfigBundle::label(part)),
                                  this);
        box->setChecked(usable && (exporting || part != ConfigBundle::Part::FileArea));
        box->setEnabled(usable);  // 不能用的灰掉，勾不上
        grid->addWidget(box, index / 2, index % 2);
        ++index;
        m_boxes.insert(int(part), box);
    }

    auto *select = new QHBoxLayout;
    for (bool checked : {true, false}) {
        auto *toggle = new QPushButton(checked ? tr("全选") : tr("全不选"), this);
        connect(toggle, &QPushButton::clicked, this, [this, checked] {
            for (auto *box : std::as_const(m_boxes))
                if (box->isEnabled())
                    box->setChecked(checked);
        });
        select->addWidget(toggle);
    }
    select->addStretch();
    layout->addLayout(select);
    m_sensitive = new QCheckBox(tr("包含敏感信息（密码、令牌、AI 密钥和终端历史）"), this);
    layout->addWidget(m_sensitive);
    auto *tip = new QLabel(exporting
        ? tr("敏感信息以明文保存。路径、用户名、自定义指令、变量和提示词可能包含隐私，分享前请检查。")
        : tr("默认跳过敏感信息。服务地址变更后可能需要重新登录。导入前会自动备份配置，不备份密钥。"), this);
    tip->setWordWrap(true);
    tip->setMaximumWidth(570);
    tip->setProperty("role", "note");
    layout->addWidget(tip);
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

bool ConfigDialog::includeSensitive() const
{
    return m_sensitive->isChecked();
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
