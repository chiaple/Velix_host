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
#include <QScrollArea>
#include <QTabWidget>
#include <QTableView>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QPushButton>
#include <QTextBlock>
#include <QRegularExpression>

#include "data/channelstore.h"
#include "data/functionmanager.h"
#include "data/virtualchannelmanager.h"
#include "ui/functiondialog.h"

#include <QMenu>
#include "ui/channellistmodel.h"
#include "ui/virtualchannelgrapheditor.h"

namespace {

class VirtualChannelDialog : public QDialog
{
public:
    VirtualChannelDialog(VirtualChannelManager *manager, ChannelStore *store, int editIndex,
                         QWidget *parent = nullptr)
        : QDialog(parent)
        , m_manager(manager)
        , m_editIndex(editIndex)
    {
        setWindowTitle(editIndex >= 0 ? tr("编辑虚拟通道") : tr("新增虚拟通道"));
        m_name = new QLineEdit(this);
        m_unit = new QLineEdit(this);
        m_code = new QPlainTextEdit(this);
        m_graph = new VirtualChannelGraphEditor(store, this);
        m_color = QColor(QStringLiteral("#3b82f6"));
        bool graphRecognized = true;

        if (editIndex >= 0) {
            const ChannelStore::Channel &channel = store->channel(editIndex);
            m_name->setText(channel.name);
            m_unit->setText(channel.unit);
            m_color = channel.color;
            m_code->setPlainText(manager->code(editIndex));
            graphRecognized = m_graph->applyCode(m_code->toPlainText());
        } else {
            m_name->setText(QStringLiteral("虚拟通道"));
            m_graph->resetToDefault();
            m_code->setPlainText(m_graph->code());
        }
        m_code->setMinimumSize(520, 260);

        auto *tabs = new QTabWidget(this);
        auto *graphScroll = new QScrollArea(this);
        graphScroll->setWidgetResizable(true);
        graphScroll->setFrameShape(QFrame::NoFrame);
        graphScroll->setWidget(m_graph);
        tabs->addTab(graphScroll, tr("图形"));
        tabs->addTab(m_code, tr("代码"));
        if (!graphRecognized)
            tabs->setCurrentIndex(1);
        m_syncHint = new QLabel(this);
        m_syncHint->setProperty("role", "hint");
        m_syncHint->setWordWrap(true);
        m_syncHint->setText(graphRecognized
            ? tr("修改图形会生成代码；手写代码保留在代码页。")
            : tr("当前是手写代码。修改图形会重新生成并替换代码。"));
        m_errorLabel = new QLabel(this);
        m_errorLabel->setObjectName(QStringLiteral("scriptError"));
        m_errorLabel->setTextFormat(Qt::PlainText);
        m_errorLabel->setWordWrap(true);
        m_errorLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        m_errorLabel->setText(manager->channelError(editIndex));
        m_errorLabel->setVisible(!m_errorLabel->text().isEmpty());
        if (!m_errorLabel->text().isEmpty())
            tabs->setCurrentIndex(1); // 图形生成的脚本出错时也直接显示代码位置
        const auto match = QRegularExpression(QStringLiteral("第 (\\d+) 行")).match(m_errorLabel->text());
        if (match.hasMatch()) {
            const auto block = m_code->document()->findBlockByNumber(match.captured(1).toInt() - 1);
            if (block.isValid())
                m_code->setTextCursor(QTextCursor(block));
        }

        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
        connect(buttons, &QDialogButtonBox::accepted, this, [this] {
            const bool ok = m_editIndex >= 0
                                ? m_manager->updateVirtualChannel(m_editIndex, m_name->text(),
                                                                 m_unit->text(), m_color,
                                                                 m_code->toPlainText(), &m_error)
                                : m_manager->addVirtualChannel(m_name->text(), m_unit->text(),
                                                               m_color, m_code->toPlainText(), &m_error);
            if (!ok) {
                m_errorLabel->setText(m_error);
                m_errorLabel->show();
                return;
            }
            accept();
        });
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

        auto *form = new QFormLayout;
        form->addRow(tr("名称"), m_name);
        form->addRow(tr("单位"), m_unit);
        auto *layout = new QVBoxLayout(this);
        layout->addLayout(form);
        layout->addWidget(tabs, 1);
        resize(760, 760);
        layout->addWidget(m_syncHint);
        layout->addWidget(m_errorLabel);

        // 图形改完生成代码；代码改完尝试反解析回图形。m_syncing 防止两边互相触发死循环
        connect(m_graph, &VirtualChannelGraphEditor::graphChanged, this, [this](const QString &generated) {
            if (m_syncing)
                return;
            m_syncing = true;
            m_code->setPlainText(generated);
            m_syncing = false;
            m_syncHint->setText(tr("图形和代码已同步。"));
        });
        connect(m_code, &QPlainTextEdit::textChanged, this, [this] {
            if (m_syncing)
                return;
            m_syncing = true;
            const bool parsed = m_graph->applyCode(m_code->toPlainText());
            m_syncing = false;
            m_syncHint->setText(parsed
                                    ? tr("图形和代码已同步。")
                                    : tr("代码已手动修改：图形不会自动改它；再改图形会重新生成代码。"));
        });

        layout->addWidget(buttons);
    }

private:
    VirtualChannelManager *m_manager;
    int m_editIndex;
    QLineEdit *m_name = nullptr;
    QLineEdit *m_unit = nullptr;
    QPlainTextEdit *m_code = nullptr;
    VirtualChannelGraphEditor *m_graph = nullptr;
    QLabel *m_syncHint = nullptr;
    QLabel *m_errorLabel = nullptr;
    bool m_syncing = false;
    QColor m_color;
    QString m_error;
};

} // namespace

ChannelPanel::ChannelPanel(ChannelStore *store, VirtualChannelManager *virtualChannels,
                           FunctionManager *functions, QWidget *parent)
    : QWidget(parent)
{
    auto *model = new ChannelListModel(store, this);
    model->setVirtualChannels(virtualChannels);
    model->setFunctions(functions);

    auto *table = new QTableView(this);
    table->setModel(model);
    table->setShowGrid(false);
    table->setWordWrap(false);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setObjectName(QStringLiteral("channelTable"));
    table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    table->setToolTip(tr("Ctrl/⌘ 或 Shift 多选通道，再点击「添加到波形」"));
    connect(table, &QTableView::clicked, this, [this, store, model, virtualChannels, functions](const QModelIndex &index) {
        const int channel = model->channelIndexAt(index.row());
        const int functionIndex = functions ? functions->functionForOutputChannel(channel) : -1;
        if (channel >= 0 && index.column() == ChannelListModel::ValueColumn && functionIndex >= 0
            && !functions->functionError(functionIndex).isEmpty()) {
            FunctionDialog dialog(functions, functionIndex, this);
            dialog.exec();
            return;
        }
        if (channel >= 0 && index.column() == ChannelListModel::ValueColumn && virtualChannels
            && !virtualChannels->channelError(channel).isEmpty()) {
            VirtualChannelDialog dialog(virtualChannels, store, channel, this);
            dialog.exec();
        }
    });
    // 双击名字、或者选中后按 F2：就地改名(只有名字那一列能改，见 ChannelListModel::flags)
    table->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);

    // 右键：改名、恢复设备给的名字
    table->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(table, &QTableView::customContextMenuRequested, this, [this, table, store, model, virtualChannels, functions](const QPoint &pos) {
        const QModelIndex index = table->indexAt(pos);
        if (!index.isValid())
            return;
        const int row = model->channelIndexAt(index.row());
        if (row < 0)
            return;
        QMenu menu(table);

        // function 的输出通道也标记成虚拟通道，但它归所属 function 管，
        // 不能走 VirtualChannelManager 的删除（那边不认识它）
        const int functionIndex = functions ? functions->functionForOutputChannel(row) : -1;
        if (functionIndex >= 0) {
            menu.addAction(tr("编辑所属 function…"), this, [this, functions, functionIndex] {
                FunctionDialog dialog(functions, functionIndex, this);
                dialog.exec();
            });
            menu.addAction(tr("删除所属 function…"), this, [this, store, functions, functionIndex, row] {
                if (QMessageBox::question(this, tr("删除 function"),
                                          tr("删除「%1」以及它的所有输出通道吗？").arg(store->channel(row).name))
                    != QMessageBox::Yes)
                    return;
                QString error;
                if (!functions->removeFunction(functionIndex, &error))
                    QMessageBox::warning(this, tr("删除 function"), error);
            });
            menu.exec(table->viewport()->mapToGlobal(pos));
            return;
        }

        if (virtualChannels && store->channel(row).virtualChannel) {
            menu.addAction(tr("编辑虚拟通道…"), this, [this, virtualChannels, store, row] {
                VirtualChannelDialog dialog(virtualChannels, store, row, this);
                dialog.exec();
            });
            if (!virtualChannels->channelError(row).isEmpty()) {
                menu.addAction(tr("重新运行"), this, [this, virtualChannels, row] {
                    QString error;
                    if (!virtualChannels->restartChannel(row, &error))
                        QMessageBox::warning(this, tr("虚拟通道"), error);
                });
            }
            menu.addAction(tr("删除虚拟通道…"), this, [this, store, virtualChannels, row] {
                if (QMessageBox::question(this, tr("删除虚拟通道"),
                                          tr("确定删除「%1」吗？").arg(store->channel(row).name))
                    != QMessageBox::Yes)
                    return;
                QString error;
                if (!virtualChannels->removeVirtualChannel(row, &error))
                    QMessageBox::warning(this, tr("删除虚拟通道"), error);
            });
            menu.addSeparator();
        }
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

    // 加号直接浮在表头最左边，不占一整行高度
    table->horizontalHeader()->setMinimumHeight(30);
    auto *addVirtual = new QToolButton(table->horizontalHeader());
    addVirtual->setText(QStringLiteral("+"));
    addVirtual->setToolTip(tr("新增一个用 JavaScript 计算或生成的通道"));
    addVirtual->setAutoRaise(true);
    addVirtual->setFixedSize(26, 26);
    addVirtual->move(2, 2);
    addVirtual->setEnabled(virtualChannels != nullptr);
    addVirtual->raise();

    auto *addFunction = new QToolButton(table->horizontalHeader());
    addFunction->setText(QStringLiteral("ƒ"));
    addFunction->setToolTip(tr("新增 function（一个脚本，多路输出）"));
    addFunction->setAutoRaise(true);
    addFunction->setFixedSize(26, 26);
    addFunction->move(30, 2);
    addFunction->setEnabled(functions != nullptr);
    addFunction->raise();
    connect(addFunction, &QToolButton::clicked, this, [this, addFunction, functions] {
        if (!functions)
            return;
        QMenu menu(addFunction);
        menu.addAction(tr("新增 function…"), this, [this, functions] {
            FunctionDialog dialog(functions, -1, this);
            dialog.exec();
        });
        if (functions->functionCount() > 0) {
            menu.addSeparator();
            const QJsonArray definitions = functions->functions();
            for (int i = 0; i < definitions.size(); ++i) {
                const QString name = definitions.at(i).toObject().value(QStringLiteral("name")).toString();
                menu.addAction(name, this, [this, functions, i] {
                    FunctionDialog dialog(functions, i, this);
                    dialog.exec();
                });
            }
        }
        menu.exec(addFunction->mapToGlobal(QPoint(0, addFunction->height())));
    });
    connect(addVirtual, &QToolButton::clicked, this, [this, virtualChannels, store] {
        if (!virtualChannels)
            return;
        VirtualChannelDialog dialog(virtualChannels, store, -1, this);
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
    auto *search = new QLineEdit(this);
    search->setObjectName(QStringLiteral("channelSearch"));
    search->setPlaceholderText(tr("搜索通道名称或单位"));
    search->setClearButtonEnabled(true);
    auto *actual = new QToolButton(this);
    auto *generated = new QToolButton(this);
    actual->setObjectName(QStringLiteral("actualChannels"));
    generated->setObjectName(QStringLiteral("virtualChannels"));
    for (auto *group : {actual, generated}) {
        group->setCheckable(true);
        group->setChecked(true);
    }
    auto *bind = new QPushButton(tr("添加到波形"), this);
    auto *noMatches = new QLabel(tr("没有匹配的通道"), this);
    noMatches->setProperty("role", "hint");
    noMatches->setAlignment(Qt::AlignCenter);
    bind->setObjectName(QStringLiteral("bindSelectedChannels"));
    bind->setEnabled(false);
    connect(table->selectionModel(), &QItemSelectionModel::selectionChanged, this, [table, bind] {
        bind->setEnabled(!table->selectionModel()->selectedRows().isEmpty());
    });
    connect(bind, &QPushButton::clicked, this, [this, model, table] {
        QList<int> channels;
        for (const auto &index : table->selectionModel()->selectedRows()) {
            const int channel = model->channelIndexAt(index.row());
            if (channel >= 0 && !table->isRowHidden(index.row()))
                channels.append(channel);
        }
        if (!channels.isEmpty())
            emit channelsRequested(channels);
    });
    auto filter = [store, model, table, search, actual, generated, noMatches] {
        bool actualVisible = false, virtualVisible = false;
        const QString query = search->text().trimmed();
        for (int row = 0; row < model->rowCount(); ++row) {
            const int channel = model->channelIndexAt(row);
            if (channel < 0)
                continue;
            const auto &value = store->channel(channel);
            const bool shown = (value.virtualChannel ? generated->isChecked() : actual->isChecked())
                && (value.name.contains(query, Qt::CaseInsensitive) || value.unit.contains(query, Qt::CaseInsensitive)
                    || value.deviceName.contains(query, Qt::CaseInsensitive));
            table->setRowHidden(row, !shown);
            if (!shown)
                table->selectionModel()->select(model->index(row, 0), QItemSelectionModel::Deselect | QItemSelectionModel::Rows);
            else if (value.virtualChannel)
                virtualVisible = true;
            else
                actualVisible = true;
        }
        if (model->separatorRow() >= 0)
            table->setRowHidden(model->separatorRow(), !actualVisible || !virtualVisible);
        noMatches->setVisible(store->count() > 0 && !actualVisible && !virtualVisible);
        actual->setText(QObject::tr("%1 实际 %2").arg(actual->isChecked() ? "▾" : "▸").arg(store->actualChannelCount()));
        generated->setText(QObject::tr("%1 虚拟 %2").arg(generated->isChecked() ? "▾" : "▸").arg(store->count() - store->actualChannelCount()));
    };
    connect(search, &QLineEdit::textChanged, this, filter);
    connect(actual, &QToolButton::toggled, this, filter);
    connect(generated, &QToolButton::toggled, this, filter);
    connect(model, &QAbstractItemModel::modelReset, this, filter);
    filter();
    auto *groups = new QHBoxLayout;
    groups->addWidget(actual);
    groups->addWidget(generated);
    groups->addStretch();
    layout->addWidget(search);
    layout->addLayout(groups);
    layout->addWidget(bind);
    layout->addWidget(noMatches);
    layout->addWidget(table, 1);
    layout->addWidget(hint, 1);
}
