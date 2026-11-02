#include "ui/channelpanel.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QTableView>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include "data/channelstore.h"
#include "data/virtualchannelmanager.h"
#include "ui/channellistmodel.h"

namespace {

class VirtualChannelDialog : public QDialog
{
public:
    explicit VirtualChannelDialog(QWidget *parent = nullptr)
        : QDialog(parent)
    {
        setWindowTitle(tr("新增虚拟通道"));
        auto *name = new QLineEdit(QStringLiteral("虚拟通道"), this);
        auto *unit = new QLineEdit(this);
        auto *code = new QPlainTextEdit(this);
        code->setPlainText(QStringLiteral(
            "function tick(ctx) {\n"
            "    // ctx.value(\"通道名\") 取实际通道当前帧的值\n"
            "    // ctx.time 是秒，ctx.frame 是帧号，ctx.rate 是帧率\n"
            "    return Math.sin(2 * Math.PI * 1 * ctx.time);\n"
            "}"));
        code->setMinimumSize(520, 220);

        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
        connect(buttons, &QDialogButtonBox::accepted, this, [this, name, unit, code] {
            if (!m_manager->addVirtualChannel(name->text(), unit->text(), QColor(QStringLiteral("#3b82f6")),
                                              code->toPlainText(), &m_error)) {
                QMessageBox::warning(this, tr("虚拟通道"), m_error);
                return;
            }
            accept();
        });
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

        auto *form = new QFormLayout;
        form->addRow(tr("名称"), name);
        form->addRow(tr("单位"), unit);
        form->addRow(tr("代码"), code);
        auto *layout = new QVBoxLayout(this);
        layout->addLayout(form);
        layout->addWidget(buttons);
    }

    void setManager(VirtualChannelManager *manager) { m_manager = manager; }

private:
    VirtualChannelManager *m_manager = nullptr;
    QString m_error;
};

} // namespace

ChannelPanel::ChannelPanel(ChannelStore *store, VirtualChannelManager *virtualChannels,
                           QWidget *parent)
    : QWidget(parent)
{
    auto *model = new ChannelListModel(store, this);

    auto *table = new QTableView(this);
    table->setModel(model);
    table->setShowGrid(false);
    table->setWordWrap(false);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    // 双击名字、或者选中后按 F2：就地改名(只有名字那一列能改，见 ChannelListModel::flags)
    table->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);

    // 右键：改名、恢复设备给的名字
    table->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(table, &QTableView::customContextMenuRequested, this, [table, store, model](const QPoint &pos) {
        const QModelIndex index = table->indexAt(pos);
        if (!index.isValid())
            return;
        const int row = model->channelIndexAt(index.row());
        if (row < 0)
            return;
        QMenu menu(table);
        menu.addAction(tr("改名…"), table, [table, index] {
            table->edit(index.siblingAtColumn(ChannelListModel::NameColumn));
        });
        QAction *restoreName = menu.addAction(tr("恢复设备给的名字(%1)").arg(store->channel(row).deviceName),
                                              store, [store, row] { store->setAlias(row, QString()); });
        restoreName->setEnabled(!store->alias(row).isEmpty());
        menu.addSeparator();
        menu.addAction(tr("改单位…"), table, [table, index] {
            table->edit(index.siblingAtColumn(ChannelListModel::UnitColumn));
        });
        QAction *restoreUnit = menu.addAction(tr("恢复设备给的单位(%1)").arg(store->channel(row).deviceUnit),
                                              store, [store, row] { store->setUnit(row, QString()); });
        restoreUnit->setEnabled(!store->unitOverride(row).isEmpty());
        menu.exec(table->viewport()->mapToGlobal(pos));
    });
    table->verticalHeader()->hide();
    table->verticalHeader()->setDefaultSectionSize(26);
    table->horizontalHeader()->setSectionResizeMode(ChannelListModel::NameColumn, QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(ChannelListModel::ValueColumn, QHeaderView::Fixed);
    table->horizontalHeader()->setSectionResizeMode(ChannelListModel::UnitColumn,
                                                    QHeaderView::ResizeToContents);
    table->setColumnWidth(ChannelListModel::ValueColumn, 96);

    // 分隔行跨所有列显示「虚拟通道」；模型重置后要重新设
    auto updateSeparatorSpan = [table, model] {
        table->clearSpans();
        const int row = model->separatorRow();
        if (row >= 0)
            table->setSpan(row, 0, 1, ChannelListModel::ColumnCount);
    };
    connect(store, &ChannelStore::channelsChanged, this, updateSeparatorSpan);
    connect(model, &QAbstractItemModel::modelReset, this, updateSeparatorSpan);
    updateSeparatorSpan();

    auto *addVirtual = new QToolButton(this);
    addVirtual->setText(tr("＋ 虚拟通道"));
    addVirtual->setToolTip(tr("新增一个用 JavaScript 计算或生成的通道"));
    addVirtual->setEnabled(virtualChannels != nullptr);
    connect(addVirtual, &QToolButton::clicked, this, [this, virtualChannels] {
        if (!virtualChannels)
            return;
        VirtualChannelDialog dialog(this);
        dialog.setManager(virtualChannels);
        dialog.exec();
    });

    // 没有数据时表格是空的，给个提示
    auto *hint = new QLabel(tr("还没有通道\n连接后收到数据会自动出现"), this);
    hint->setProperty("role", "hint");
    hint->setAlignment(Qt::AlignCenter);
    auto updateHint = [this, store, hint, table] {
        hint->setVisible(store->count() == 0);
        table->setVisible(store->count() > 0);
        emit countChanged(store->count());
    };
    connect(store, &ChannelStore::channelsChanged, this, updateHint);
    updateHint();

    // 数值每秒刷新 10 次
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, model, &ChannelListModel::refreshValues);
    timer->start(100);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    layout->addWidget(addVirtual, 0, Qt::AlignLeft);
    layout->addWidget(table, 1);
    layout->addWidget(hint, 1);
}
