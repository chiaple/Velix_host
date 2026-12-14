#include "ui/channelpanel.h"
#include "data/channelprofiles.h"
#include "ui/channelprofilesdialog.h"

#include <cmath>

#include <QHBoxLayout>
#include <QHeaderView>
#include <QEvent>
#include <functional>
#include <memory>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QSettings>
#include <QMessageBox>
#include <QStyledItemDelegate>
#include <QTableView>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>


#include "data/channelstore.h"
#include "data/channelsender.h"
#include "data/functionmanager.h"
#include "ui/functiondialog.h"

#include <QMenu>
#include "ui/channellistmodel.h"
#include "ui/helptext.h"
#include "ui/revealhover.h"
#include "ui/theme.h"

namespace {
class RowHoverDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void setCursorPos(const QPointF &pos) { m_cursorPos = pos; m_hasCursor = true; }
    void clearCursor() { m_hasCursor = false; }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        QStyledItemDelegate::paint(painter, option, index);
        // 跟指令、文件那些卡片一样：鼠标附近的行都画亮边(白色，越靠近鼠标越亮，超出半径就没有)。
        // 行与行上下留一点缝，相邻两行的边框不会叠成一条粗线
        constexpr qreal kRadius = 110.0;
        const bool nearCursor = m_cursorPos.y() >= option.rect.top() - kRadius
                                && m_cursorPos.y() <= option.rect.bottom() + kRadius;
        if (m_hasCursor && nearCursor && !(option.state & QStyle::State_Selected)
            && (index.flags() & Qt::ItemIsEnabled)) {
            const auto *view = qobject_cast<const QAbstractItemView *>(option.widget);
            const int viewWidth = view && view->viewport()
                                      ? view->viewport()->width()
                                      : (option.widget ? option.widget->width() : option.rect.right());
            const QRectF rowRect(2.5, option.rect.top() + 1.5, viewWidth - 5.0, option.rect.height() - 3.0);
            painter->save();
            painter->setClipRect(option.rect);
            RevealHover::paintBorder(painter, rowRect, m_cursorPos, kRadius, 6.0, Theme::color(QStringLiteral("text")));
            painter->restore();
        }
    }

private:
    QPointF m_cursorPos;
    bool m_hasCursor = false;
};

class CursorWatcher : public QObject
{
public:
    CursorWatcher(std::function<void(const QPointF &)> onMove, std::function<void()> onLeave, QObject *parent)
        : QObject(parent), m_onMove(std::move(onMove)), m_onLeave(std::move(onLeave)) {}
protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() == QEvent::MouseMove) {
            m_onMove(static_cast<QMouseEvent *>(event)->position());
        } else if (event->type() == QEvent::Leave) {
            m_onLeave();
        }
        return QObject::eventFilter(watched, event);
    }
private:
    std::function<void(const QPointF &)> m_onMove;
    std::function<void()> m_onLeave;
};

class ResizeWatcher : public QObject
{
public:
    ResizeWatcher(std::function<void()> callback, QObject *parent)
        : QObject(parent), m_callback(std::move(callback)) {}
protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() == QEvent::Resize || event->type() == QEvent::Show)
            m_callback();
        return QObject::eventFilter(watched, event);
    }
private:
    std::function<void()> m_callback;
};
}

ChannelPanel::ChannelPanel(ChannelStore *store, FunctionManager *functions, QWidget *parent)
    : QWidget(parent)
{
    m_store = store;
    auto *model = m_model = new ChannelListModel(store, this);
    model->setFunctions(functions);

    auto *table = new QTableView(this);
    table->setModel(model);
    table->setShowGrid(false);
    table->setWordWrap(false);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setObjectName(QStringLiteral("channelTable"));
    table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    // 通道可以拖到接收通道的插件控件上
    table->setDragEnabled(true);
    table->setDragDropMode(QAbstractItemView::DragOnly);
    table->setDefaultDropAction(Qt::CopyAction);
    table->setMouseTracking(true);
    table->viewport()->setMouseTracking(true);
    auto *hoverDelegate = new RowHoverDelegate(table);
    table->setItemDelegate(hoverDelegate);
    table->viewport()->installEventFilter(new CursorWatcher(
        [table, hoverDelegate](const QPointF &pos) {
            hoverDelegate->setCursorPos(pos);
            table->viewport()->update();
        },
        [table, hoverDelegate] {
            hoverDelegate->clearCursor();
            table->viewport()->update();
        },
        table));
    table->setToolTip(tr("Ctrl/⌘ 或 Shift 多选通道，右键「添加到示波器」"));

    m_selectedChannels = [model, table] {
        QList<int> channels;
        for (const auto &index : table->selectionModel()->selectedRows()) {
            const int channel = model->channelIndexAt(index.row());
            if (channel >= 0 && !table->isRowHidden(index.row()))
                channels.append(channel);
        }
        return channels;
    };
    // 点「配置有误」：直接打开所属 function 修改
    connect(table, &QTableView::clicked, this, [this, store, model, functions](const QModelIndex &index) {
        const int channel = model->channelIndexAt(index.row());
        const int functionIndex = functions ? functions->functionForOutputChannel(channel) : -1;
        if (channel >= 0 && index.column() == ChannelListModel::ValueColumn && functionIndex >= 0
            && !functions->functionError(functionIndex).isEmpty()) {
            FunctionDialog dialog(store, functions, functionIndex, this);
            dialog.exec();
        }
    });
    // 双击名字、或者选中后按 F2：就地改名(只有名字那一列能改，见 ChannelListModel::flags)
    table->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);

    // 右键：改名、恢复设备给的名字
    table->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(table, &QTableView::customContextMenuRequested, this, [this, table, store, model, functions](const QPoint &pos) {
        const QModelIndex index = table->indexAt(pos);
        if (!index.isValid())
            return;
        const int row = model->channelIndexAt(index.row());
        if (row < 0)
            return;
        // 右键点在没选中的行上：只选这一行(跟文件管理器一样)；点在选中的行上：保留多选
        if (!table->selectionModel()->isRowSelected(index.row(), QModelIndex()))
            table->selectionModel()->select(index, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        QMenu menu(table);
        // 「添加到波形」子菜单：工作台往里填当前页面的波形(打开时每个波形上显示编号)
        const QList<int> channels = selectedChannels();
        QMenu *targets = menu.addMenu(channels.size() > 1 ? tr("添加到示波器(%1 个通道)").arg(channels.size())
                                                          : tr("添加到示波器"));
        emit waveformMenuRequested(targets, channels);
        // 「… · 已发送」记的是发出去的值，不能再拿来发送
        if (!ChannelSender::isEchoChannelName(store->channel(row).name))
            menu.addAction(tr("配置通道发送…"), this, [this, row] { emit channelSendRequested(row); });
        if (m_canWriteValue && m_canWriteValue(row))
            menu.addAction(tr("写入值…"), this, [this, row] { emit writeValueRequested(row); })
                ->setObjectName(QStringLiteral("writeValue"));
        menu.addSeparator();

        // function 的输出通道：编辑 / 重新运行 / 删除整个 function，下面照样能改名、改单位
        const int functionIndex = functions ? functions->functionForOutputChannel(row) : -1;
        if (functionIndex >= 0) {
            menu.addAction(tr("编辑 function…"), this, [this, store, functions, functionIndex] {
                FunctionDialog dialog(store, functions, functionIndex, this);
                dialog.exec();
            });
            if (!functions->functionError(functionIndex).isEmpty()) {
                menu.addAction(tr("重新运行"), this, [this, functions, functionIndex] {
                    QString error;
                    if (!functions->restartFunction(functionIndex, &error))
                        QMessageBox::warning(this, tr("function"), error);
                });
            }
            const bool enabled = functions->functionEnabled(functionIndex);
            menu.addAction(enabled ? tr("停用 function") : tr("启用 function"), this, [functions, functionIndex, enabled] {
                functions->setFunctionEnabled(functionIndex, !enabled);
            });
            menu.addAction(tr("删除 function…"), this, [this, functions, functionIndex] {
                if (QMessageBox::question(this, tr("删除 function"),
                                          tr("删除「%1」以及它的所有输出通道吗？")
                                              .arg(functions->definition(functionIndex).name))
                    != QMessageBox::Yes)
                    return;
                QString error;
                if (!functions->removeFunction(functionIndex, &error))
                    QMessageBox::warning(this, tr("删除 function"), error);
            });
            menu.addSeparator();
        }
        // 不属于任何 function 的生成通道(比如通道发送的「… · 已发送」)：可以直接删
        if (functionIndex < 0 && store->channel(row).virtualChannel) {
            menu.addAction(tr("删除通道…"), this, [this, store, row] {
                if (QMessageBox::question(this, tr("删除通道"), tr("删除「%1」以及它记下的数据吗？").arg(store->channel(row).name))
                    != QMessageBox::Yes)
                    return;
                store->removeVirtualChannel(row);  // 控件里记着的编号、function 的输出编号都会跟着挪
            });
            // 静态通道：一次全删掉(串口收坏过、设备换了一套名字，留下一堆不要的)。设备再发 #VAL 会重新建
            if (store->channel(row).staticChannel) {
                const int statics = store->staticChannelCount();
                menu.addAction(tr("删除全部静态通道(%1 个)…").arg(statics), this, [this, store, statics] {
                    if (QMessageBox::question(this, tr("删除静态通道"),
                                              tr("删除全部 %1 个静态通道和它们记下的数据吗？设备再发「#VAL」时会重新建").arg(statics))
                        != QMessageBox::Yes)
                        return;
                    for (int i = store->count() - 1; i >= 0; --i) {
                        if (store->channel(i).staticChannel)
                            store->removeVirtualChannel(i);
                    }
                });
            }
            menu.addSeparator();
        }
        menu.addAction(tr("重命名…"), table, [table, index] {
            table->edit(index.siblingAtColumn(ChannelListModel::NameColumn));
        });
        const bool manual = m_profiles && !m_profiles->autoFollow() && !store->channel(row).virtualChannel;
        if (!manual) {
            QAction *restoreName = menu.addAction(tr("恢复设备默认名称(%1)").arg(store->channel(row).deviceName),
                                                  store, [store, row] {
                store->setAlias(row, store->usesTemplate(row) ? store->channel(row).deviceName : QString());
            });
            restoreName->setEnabled(store->channel(row).name != store->channel(row).deviceName);
        }
        menu.addSeparator();
        menu.addAction(tr("修改单位…"), table, [table, index] {
            table->edit(index.siblingAtColumn(ChannelListModel::UnitColumn));
        });
        if (!manual) {
            QAction *restoreUnit = menu.addAction(tr("恢复设备默认单位(%1)").arg(store->channel(row).deviceUnit),
                                                  store, [store, row] {
                store->setUnit(row, store->usesTemplate(row) ? store->channel(row).deviceUnit : QString());
            });
            restoreUnit->setEnabled(store->channel(row).unit != store->channel(row).deviceUnit);
        }
        // 设备现在发的路数后面、最近没有数据(数值那一列是「—」)的旧通道：一次去掉。
        // 只去掉最后一个有数据的设备通道后面的，中间的空通道留着(去掉会让设备发的第几路对不上)
        menu.addSeparator();
        int keep = 0;
        for (int n = store->actualChannelCount() - 1; n >= 0 && keep == 0; --n) {
            if (std::isfinite(store->latestValue(store->actualChannelIndex(n))))  // 跟数值那一列一样看最近 2 万帧
                keep = n + 1;
        }
        const int empty = store->actualChannelCount() - keep;
        QAction *trim = menu.addAction(tr("清理无数据的旧通道(%1 个)").arg(empty), store, [store, keep] { store->trimEmptyActualChannels(keep, 20000); });
        trim->setEnabled(empty > 0 && keep > 0);
        trim->setToolTip(keep > 0 ? tr("设备发的最后一路(第 %1 路)后面、最近没有数据(数值是「—」)的通道；连上设备、收到数据后再用")
                                        .arg(keep)
                                  : tr("尚未收到数据：请连接设备并收到数据后再使用"));
        // 通道方案：设备发「#ID 代号」时按代号记通道名(见 ChannelProfiles)
        if (m_profiles)
            populateTemplates(menu.addMenu(tr("通道模板")), store);
        menu.setToolTipsVisible(true);
        menu.exec(table->viewport()->mapToGlobal(pos));
    });
    table->verticalHeader()->hide();
    table->verticalHeader()->setDefaultSectionSize(26);
    // 拖宽一列时只限制该列，不能挤窄其他列，也不能拖出可视区域。
    QHeaderView *header = table->horizontalHeader();
    header->setSectionResizeMode(QHeaderView::Interactive);
    header->setStretchLastSection(false);
    header->setMinimumSectionSize(36);
    table->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    static const int kDefaults[] = {104, 56, 88, 56};
    const QList<QVariant> saved = QSettings().value(QStringLiteral("channelList/columnWidths")).toList();
    for (int column = 0; column < ChannelListModel::ColumnCount; ++column)
        table->setColumnWidth(column, qMax(36, saved.value(column, kDefaults[column]).toInt()));

    auto adjusting = std::make_shared<bool>(false);
    // 拖两列之间的分隔线：只在这两列之间挪宽度(像分隔条)，别的列不动；Qt 默认会把右边所有列整体往右推。
    // 最后一列(单位)始终把右边剩下的地方补满，表格右边不留空白，最窄也要放得下表头的「单位」两个字。
    // 侧边栏收窄、旧设置的列太宽时，前面几列按各自能缩的空间同比例收回
    auto fit = [table, header, adjusting](int changed, int oldSize) {
        if (*adjusting || !table->isVisible())
            return;
        const int count = ChannelListModel::ColumnCount;
        const int last = count - 1;
        const int available = table->viewport()->width();
        const int minimum = header->minimumSectionSize();
        const QString unitTitle = table->model()->headerData(last, Qt::Horizontal).toString();
        const int lastMinimum = qMax(minimum, header->fontMetrics().horizontalAdvance(unitTitle) + 24);
        auto minimumOf = [&](int column) { return column == last ? lastMinimum : minimum; };
        if (available < last * minimum + lastMinimum)
            return;
        *adjusting = true;
        auto othersWidth = [header, last] {
            int width = 0;
            for (int column = 0; column < last; ++column)
                width += header->sectionSize(column);
            return width;
        };
        if (changed >= 0 && changed < last && oldSize >= 0) {
            // 多出来的从右边紧挨的那一列里拿，它最多让到自己的最小宽度；空出来的给它
            const int neighbor = changed + 1;
            const int room = header->sectionSize(neighbor) - minimumOf(neighbor);
            const int delta = qMin(header->sectionSize(changed) - oldSize, room);
            header->resizeSection(changed, qMax(minimum, oldSize + delta));
            header->resizeSection(neighbor, header->sectionSize(neighbor) - (header->sectionSize(changed) - oldSize));
        } else if (othersWidth() + lastMinimum > available) {
            const int extra = othersWidth() - last * minimum;
            int remaining = available - last * minimum - lastMinimum;
            int remainingExtra = extra;
            for (int column = 0; column < last; ++column) {
                const int weight = header->sectionSize(column) - minimum;
                const int share = remainingExtra > 0
                    ? int(qint64(remaining) * weight / remainingExtra) : 0;
                header->resizeSection(column, minimum + share);
                remaining -= share;
                remainingExtra -= weight;
            }
        }
        header->resizeSection(last, qMax(lastMinimum, available - othersWidth()));
        *adjusting = false;
    };
    connect(header, &QHeaderView::sectionResized, this, [header, fit, adjusting](int column, int oldSize) {
        if (*adjusting)
            return;
        fit(column, oldSize);
        QList<QVariant> widths;
        for (int index = 0; index < ChannelListModel::ColumnCount; ++index)
            widths.append(header->sectionSize(index));
        QSettings().setValue(QStringLiteral("channelList/columnWidths"), widths);
    });
    table->viewport()->installEventFilter(new ResizeWatcher([fit] { fit(-1, -1); }, table->viewport()));
    connect(header, &QHeaderView::sectionHandleDoubleClicked, table, [table](int column) {
        table->resizeColumnToContents(column);
    });
    // 右键表头：调乱了一下恢复
    header->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(header, &QWidget::customContextMenuRequested, this, [table, header, fit, adjusting](const QPoint &pos) {
        QMenu menu;
        menu.addAction(tr("恢复默认列宽"), table, [table, fit, adjusting] {
            // 一列列设回默认：设的时候不按「只跟相邻列换宽度」处理，设完再让单位列补满
            *adjusting = true;
            for (int column = 0; column < ChannelListModel::ColumnCount; ++column)
                table->setColumnWidth(column, kDefaults[column]);
            *adjusting = false;
            fit(-1, -1);
        });
        menu.exec(header->mapToGlobal(pos));
    });

    // 分组的小标题行(「静态通道」「function」)跨所有列显示；模型重置后要重新设
    auto updateSeparatorSpan = [table, model] {
        table->clearSpans();
        for (int row : model->separatorRows())
            table->setSpan(row, 0, 1, ChannelListModel::ColumnCount);
    };
    connect(store, &ChannelStore::channelsChanged, this, updateSeparatorSpan);
    connect(model, &QAbstractItemModel::modelReset, this, updateSeparatorSpan);
    updateSeparatorSpan();

    // 新增 function 的按钮：放在搜索框右边(以前浮在表头左上角，把「名称」挤歪了)，写一个斜体的 f
    table->horizontalHeader()->setMinimumHeight(30);
    auto *addFunction = new QToolButton(this);
    addFunction->setObjectName(QStringLiteral("addFunction"));
    addFunction->setText(QStringLiteral("f"));
    addFunction->setToolTip(tr("新增 function：用 JavaScript 计算或生成通道"));
    addFunction->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);  // 跟搜索框一样高
    addFunction->setEnabled(functions != nullptr);
    connect(addFunction, &QToolButton::clicked, this, [this, store, functions] {
        FunctionDialog dialog(store, functions, -1, this);
        dialog.exec();
    });

    // 没有数据时表格是空的，给个提示
    auto *hint = new QLabel(tr("暂无通道\n连接设备并收到数据后将自动显示"), this);
    hint->setProperty("role", "hint");
    hint->setAlignment(Qt::AlignCenter);
    auto updateHint = [this, model, hint, table] {
        hint->setVisible(model->rowCount() == 0 && HelpText::shown());
        table->setVisible(model->rowCount() > 0);
        emit countChanged(model->deviceCount());
    };
    connect(model, &QAbstractItemModel::modelReset, this, updateHint);
    connect(HelpText::notifier(), &HelpText::Notifier::changed, this, updateHint);
    updateHint();

    // 数值每秒刷新 10 次（仅面板可见时运行）
    m_refreshTimer = new QTimer(this);
    m_refreshTimer->setInterval(100);
    connect(m_refreshTimer, &QTimer::timeout, model, [model] { model->refreshValues(); });

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    auto *search = new QLineEdit(this);
    search->setObjectName(QStringLiteral("channelSearch"));
    search->setPlaceholderText(tr("搜索通道名称或单位"));
    search->setClearButtonEnabled(true);
    auto *noMatches = new QLabel(tr("没有匹配的通道"), this);
    noMatches->setProperty("role", "hint");
    noMatches->setAlignment(Qt::AlignCenter);
    auto filter = [this, store, model, table, search, noMatches] {
        bool anyVisible = false;
        int header = -1;            // 当前这一组的小标题行
        bool headerNeeded = false;  // 这一组有没有露出来的通道
        auto closeGroup = [&] {
            if (header >= 0)
                table->setRowHidden(header, !headerNeeded);
        };
        const QString query = search->text().trimmed();
        for (int row = 0; row < model->rowCount(); ++row) {
            if (model->isPreviewOnly(row)) {
                const bool shown = model->index(row, ChannelListModel::NameColumn).data().toString().contains(query, Qt::CaseInsensitive)
                    || model->index(row, ChannelListModel::UnitColumn).data().toString().contains(query, Qt::CaseInsensitive)
                    || ChannelStore::defaultAddress(row).contains(query, Qt::CaseInsensitive);
                table->setRowHidden(row, !shown);
                anyVisible = anyVisible || shown;
                continue;
            }
            if (model->isIntervalRow(row)) {
                const bool shown = query.isEmpty() || tr("帧间隔").contains(query, Qt::CaseInsensitive)
                                   || QStringLiteral("Δt").contains(query, Qt::CaseInsensitive);
                table->setRowHidden(row, !shown);
                headerNeeded = headerNeeded || shown;
                continue;
            }
            const int channel = model->channelIndexAt(row);
            if (channel < 0) {
                closeGroup();
                header = row;
                headerNeeded = false;
                continue;
            }
            const auto &value = store->channel(channel);
            const bool useDeviceName = value.virtualChannel || !m_profiles || m_profiles->autoFollow();
            const bool shown = value.name.contains(query, Qt::CaseInsensitive) || value.unit.contains(query, Qt::CaseInsensitive)
                || (useDeviceName && value.deviceName.contains(query, Qt::CaseInsensitive));
            table->setRowHidden(row, !shown);
            if (!shown)
                table->selectionModel()->select(model->index(row, 0), QItemSelectionModel::Deselect | QItemSelectionModel::Rows);
            headerNeeded = headerNeeded || shown;
            anyVisible = anyVisible || shown;
        }
        closeGroup();
        noMatches->setVisible(model->rowCount() > 0 && !anyVisible);
    };
    connect(search, &QLineEdit::textChanged, this, filter);
    connect(model, &QAbstractItemModel::modelReset, this, filter);
    filter();
    // 搜索行包一层、高度固定：没接设备时下面的表格和提示都是藏着的，不包的话这行会被拉满整个面板，
    // 「f」变成一个竖条、搜索框飘到中间去
    auto *searchBox = new QWidget(this);
    auto *searchRow = new QHBoxLayout(searchBox);
    searchRow->setContentsMargins(0, 0, 0, 0);
    searchRow->setSpacing(6);
    searchRow->addWidget(search, 1);
    searchRow->addWidget(addFunction);
    searchBox->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    // 顶到最上面：下面的表格和提示都藏着的时候(还没接设备)，多余的高度没人要，不加 AlignTop 这行会被居中
    m_templateButton = new QToolButton(this);
    m_templateButton->setObjectName("channelTemplateButton");
    m_templateButton->setPopupMode(QToolButton::InstantPopup);
    m_templateButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_templateButton->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    m_templateButton->setCursor(Qt::PointingHandCursor);
    m_templateButton->hide();
    auto *templates = new QMenu(m_templateButton);
    m_templateButton->setMenu(templates);
    connect(templates, &QMenu::aboutToShow, this, [this, templates, store] {
        templates->clear();
        if (m_profiles)
            populateTemplates(templates, store);
    });
    layout->addWidget(m_templateButton);
    layout->addWidget(searchBox, 0, Qt::AlignTop);
    layout->addWidget(noMatches);
    layout->addWidget(table, 1);
    layout->addWidget(hint, 1);
}

void ChannelPanel::setTimeWindow(TimeWindow *window)
{
    m_model->setTimeWindow(window);
}

QList<int> ChannelPanel::selectedChannels() const
{
    return m_selectedChannels ? m_selectedChannels() : QList<int>();
}

QToolButton *ChannelPanel::templateButton() const
{
    return m_templateButton;
}

void ChannelPanel::setChannelProfiles(ChannelProfiles *profiles)
{
    if (m_profiles)
        disconnect(m_profiles, nullptr, this, nullptr);
    m_profiles = profiles;
    auto syncPreview = [this] {
        m_model->setDisplayCounts(m_profiles ? m_profiles->previewCount(*m_store) : 0,
                                  m_profiles ? m_profiles->receivedWidth() : -1);
    };
    syncPreview();
    if (profiles) {
        connect(profiles, &ChannelProfiles::selectionChanged, this, &ChannelPanel::updateTemplateButton);
        connect(profiles, &ChannelProfiles::selectionChanged, this, syncPreview);
        connect(profiles, &ChannelProfiles::connectionChanged, this, syncPreview);
        connect(profiles, &QObject::destroyed, this, [this] {
            m_profiles = nullptr;
            m_model->setDisplayCounts(0, -1);
            if (m_templateButton)
                m_templateButton->hide();
        });
    }
    updateTemplateButton();
}

void ChannelPanel::updateTemplateButton()
{
    if (!m_templateButton)
        return;
    m_templateButton->setVisible(m_profiles != nullptr);
    if (!m_profiles)
        return;
    const QString id = m_profiles->current();
    const bool autoFollow = m_profiles->autoFollow();
    const QString full = id.isEmpty() ? tr("自动") : (autoFollow ? tr("自动 · %1").arg(id) : id);
    QString shown = full;
    // 放到侧边栏标题行右侧时按剩余宽度截断，避免长模板名挤掉「通道 (N)」或撑宽侧边栏
    if (QWidget *host = m_templateButton->parentWidget();
        host && host != this && host->isVisible() && host->width() > 0) {
        const int textMax = qMax(36, host->width() - 32);
        shown = m_templateButton->fontMetrics().elidedText(full, Qt::ElideRight, textMax);
    }
    const QString display = QString(shown).replace(QLatin1Char('&'), QStringLiteral("&&"));
    if (m_templateButton->text() != display)
        m_templateButton->setText(display);
    const bool empty = id.isEmpty();
    if (!m_templateButton->property("empty").isValid() || m_templateButton->property("empty").toBool() != empty) {
        m_templateButton->setProperty("empty", empty);
        Theme::repolish(m_templateButton);
    }
    const ChannelProfiles::Profile *profile = empty ? nullptr : m_profiles->profile(id);
    const QString modeText = autoFollow ? tr("自动匹配") : tr("手动锁定");
    if (empty) {
        m_templateButton->setToolTip(tr("按设备 #ID 自动匹配模板，未匹配时使用设备名称"));
    } else if (profile && !profile->deviceId.isEmpty()) {
        m_templateButton->setToolTip(tr("通道模板 · %1（#ID: %2）· %3").arg(id, profile->deviceId, modeText));
    } else {
        m_templateButton->setToolTip(tr("通道模板 · %1 · %2").arg(id, modeText));
    }
}

void ChannelPanel::populateTemplates(QMenu *menu, ChannelStore *store)
{
    auto *automatic = menu->addAction(tr("自动"), this, [this, store] {
        if (!m_profiles->autoFollow())
            m_profiles->selectAutomatic(store);
    });
    automatic->setCheckable(true);
    automatic->setChecked(m_profiles->autoFollow());
    if (!m_profiles->ids().isEmpty())
        menu->addSeparator();
    for (const auto &id : m_profiles->ids()) {
        auto *action = menu->addAction(QString(id).replace("&", "&&"), this, [this, store, id] {
            m_profiles->selectTemplate(id, store);
        });
        action->setCheckable(true);
        action->setChecked(!m_profiles->autoFollow() && id == m_profiles->current());
    }
    menu->addSeparator();
    menu->addAction(tr("新建模板…"), this, [this, store] {
        ChannelProfilesDialog::createTemplate(m_profiles, store, this);
    });
    menu->addAction(tr("管理模板…"), this, [this, store] {
        ChannelProfilesDialog dialog(m_profiles, store, this);
        dialog.exec();
    });
}

void ChannelPanel::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (m_model)
        m_model->refreshValues(true);
    if (m_refreshTimer)
        m_refreshTimer->start();
}

void ChannelPanel::hideEvent(QHideEvent *event)
{
    if (m_refreshTimer)
        m_refreshTimer->stop();
    QWidget::hideEvent(event);
}
