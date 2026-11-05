#include "ui/csvexportdialog.h"

#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QRadioButton>
#include <QVBoxLayout>

#include "data/channelstore.h"
#include "data/timewindow.h"
#include "ui/theme.h"
#include "ui/helptext.h"

CsvExportDialog::CsvExportDialog(const ChannelStore *store, const TimeWindow *window, QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("导出数据 (CSV)"));

    auto *note = new QLabel(tr("导出成 CSV 表格，Excel、MATLAB、Python 都能直接打开。"
                               "第一列是帧号(设了 Δt 第二列是时间，单位秒)，后面每个通道一列；没有值的单元格留空。"),
                            this);
    note->setProperty("role", "note");
    note->setWordWrap(true);
    HelpText::attach(note);

    // 范围：两个单选按钮。同一个父控件下的 QRadioButton 自动互斥(选一个另一个就取消)
    m_allRange = CsvExport::bufferedRange(*store);
    m_all = new QRadioButton(tr("缓冲区里的全部数据(%1 帧)").arg(m_allRange.count()), this);

    m_cursorRange = CsvExport::clampToBuffer(
        *store, {window->cursorFrame(TimeWindow::CursorA), window->cursorFrame(TimeWindow::CursorB)});
    const bool cursorsUsable = window->cursorsShown() && !m_cursorRange.isEmpty();
    m_cursors = new QRadioButton(
        cursorsUsable ? tr("测量游标 A ~ B 之间(第 %1 ~ %2 帧，%3 帧)")
                            .arg(m_cursorRange.first)
                            .arg(m_cursorRange.last)
                            .arg(m_cursorRange.count())
                      : tr("测量游标 A ~ B 之间(没开测量游标：波形图上右键「测量游标」)"),
        this);
    m_cursors->setEnabled(cursorsUsable);
    // 开着游标多半就是想导出这一段，默认选它
    (cursorsUsable ? m_cursors : m_all)->setChecked(true);

    // 通道：带勾选框的列表，默认全勾
    auto *channelsLabel = new QLabel(tr("通道"), this);
    m_list = new QListWidget(this);
    for (int i = 0; i < store->count(); ++i) {
        const ChannelStore::Channel &channel = store->channel(i);
        auto *item = new QListWidgetItem(
            channel.unit.isEmpty() ? channel.name : QStringLiteral("%1 (%2)").arg(channel.name, channel.unit), m_list);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Checked);
        item->setData(Qt::UserRole, i);  // 记住它是 ChannelStore 里的第几个
    }
    auto *checkAll = new QPushButton(tr("全选"), this);
    auto *checkNone = new QPushButton(tr("全不选"), this);
    auto setAll = [this](Qt::CheckState state) {
        for (int row = 0; row < m_list->count(); ++row)
            m_list->item(row)->setCheckState(state);
    };
    connect(checkAll, &QPushButton::clicked, this, [setAll] { setAll(Qt::Checked); });
    connect(checkNone, &QPushButton::clicked, this, [setAll] { setAll(Qt::Unchecked); });
    auto *listButtons = new QHBoxLayout;
    listButtons->addWidget(channelsLabel);
    listButtons->addStretch();
    listButtons->addWidget(checkAll);
    listButtons->addWidget(checkNone);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    QPushButton *ok = buttons->button(QDialogButtonBox::Ok);
    ok->setText(tr("导出…"));
    ok->setProperty("role", "primary");
    Theme::repolish(ok);
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    // 没数据或一个通道都没勾时「导出」按不了
    auto updateOk = [this, ok] { ok->setEnabled(!range().isEmpty() && !channels().isEmpty()); };
    connect(m_list, &QListWidget::itemChanged, this, updateOk);
    connect(m_all, &QRadioButton::toggled, this, updateOk);
    updateOk();

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(note);
    layout->addSpacing(4);
    layout->addWidget(m_all);
    layout->addWidget(m_cursors);
    layout->addSpacing(8);
    layout->addLayout(listButtons);
    layout->addWidget(m_list, 1);
    layout->addSpacing(8);
    layout->addWidget(buttons);
    resize(440, 460);
}

QList<int> CsvExportDialog::channels() const
{
    QList<int> result;
    for (int row = 0; row < m_list->count(); ++row) {
        const QListWidgetItem *item = m_list->item(row);
        if (item->checkState() == Qt::Checked)
            result.append(item->data(Qt::UserRole).toInt());
    }
    return result;
}

CsvExport::Range CsvExportDialog::range() const
{
    return m_cursors->isChecked() ? m_cursorRange : m_allRange;
}
