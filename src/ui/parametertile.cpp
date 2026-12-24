#include "ui/parametertile.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QLinearGradient>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QEvent>
#include <QSpinBox>
#include <QTableWidget>
#include <QStyledItemDelegate>
#include "comm/modbussource.h"
#include "comm/modbuscommand.h"
#include <QTimer>
#include <QVariantAnimation>
#include <QWheelEvent>
#include <QShowEvent>
#include <QHideEvent>
#include <QVBoxLayout>

#include <cmath>
#include <limits>

#include "data/channelstore.h"
#include "ui/glass.h"
#include "ui/helptext.h"
#include "ui/lineending.h"
#include "ui/theme.h"

namespace {

enum Column { NameColumn, AddressColumn, ValueColumn, UnitColumn, NoteColumn, ColumnCount };

class ValueDelegate final : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QString hint;
    std::function<bool(int)> beginEdit;
    QWidget *createEditor(QWidget *parent, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        if (!beginEdit(index.row())) return nullptr;
        return QStyledItemDelegate::createEditor(parent, option, index);
    }
};

QString writeRange(const Modbus::Point &point)
{
    if (point.isBit()) return QObject::tr("0 或 1");
    double low = 0, high = 0;
    using Modbus::ValueType;
    switch (point.type) {
    case ValueType::UInt16: high = 65535; break;
    case ValueType::Int16: low = -32768; high = 32767; break;
    case ValueType::UInt32: high = 4294967295.; break;
    case ValueType::Int32: low = -2147483648.; high = 2147483647.; break;
    case ValueType::Float32: high = std::numeric_limits<float>::max(); low = -high; break;
    }
    if (point.scale != 0) {
        low = low * point.scale + point.offset;
        high = high * point.scale + point.offset;
    }
    if (low > high) std::swap(low, high);
    return QStringLiteral("%1 ～ %2").arg(QString::number(low, 'g', 15), QString::number(high, 'g', 15));
}

constexpr int kTopGlassHeight = 64;  // 顶上那条渐变毛玻璃的高度，跟视频控件顶部一样

// 顶上那条毛玻璃的底色：控件底色从顶上 58% 不透明渐渐变透明，跟视频控件顶部是同一个渐变
void paintGlassTint(QPainter &painter, const QRect &area)
{
    QColor tint = Theme::color(QStringLiteral("tileBg"));
    tint.setAlpha(255);
    static const double stops[][2] = {{0, 0.58}, {0.19, 0.55}, {0.34, 0.49}, {0.47, 0.41}, {0.58, 0.32},
                                      {0.68, 0.23}, {0.77, 0.15}, {0.85, 0.08}, {0.93, 0.03}, {1, 0}};
    QLinearGradient gradient(0, area.top(), 0, area.bottom());
    for (const auto &stop : stops) {
        QColor color = tint;
        color.setAlphaF(float(stop[1]));
        gradient.setColorAt(stop[0], color);
    }
    painter.fillRect(area, gradient);
}

} // namespace

// 顶上那一条渐变毛玻璃：底下那一条先按"渐进毛玻璃"糊掉(几层模糊半径不同的图叠起来，越靠边越糊，
// 跟视频控件上下两条用的是 ui/glass.cpp 里同一个实现)，再铺一层底色渐变。
// 上面两个角按卡片的圆角(7px)切掉；定义在文件作用域(不在匿名 namespace 里)，头文件里能前向声明它当成员用
class TopGlass : public QWidget
{
public:
    explicit TopGlass(QWidget *parent)
        : QWidget(parent)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents);  // 只是个遮罩：鼠标照常点在下面的表格上
    }

    // layer 是 Glass::progressive 算好的模糊层，offset 是它左上角在玻璃里的位置(表格不在 (0,0))
    void setLayer(const QImage &layer, const QPoint &offset)
    {
        m_layer = layer;
        m_offset = offset;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        QPainterPath clip;
        clip.addRoundedRect(QRectF(rect()).adjusted(0, 0, 0, 7), 7, 7);  // 下面伸出去：只圆上面两个角
        painter.setClipPath(clip);
        if (!m_layer.isNull())
            painter.drawImage(m_offset, m_layer);
        paintGlassTint(painter, rect());
    }

private:
    QImage m_layer;   // 底下那一条的渐进毛玻璃(带设备像素比)
    QPoint m_offset;  // 它在玻璃里的位置
};

ParameterTile::ParameterTile(const QString &title, ChannelStore *store, QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_table(new QTableWidget(this))
    , m_search(new QLineEdit(this))
    , m_status(new QLabel(this))
    , m_timer(new QTimer(this))
{
    m_table->setColumnCount(ColumnCount);
    // 名称：设备给的或用户起的；通道：这一路在设备里的位置(Modbus 寄存器地址 40001，别的连接方式 CH0)
    m_table->setHorizontalHeaderLabels({tr("名称"), tr("通道"), tr("当前值"), tr("单位"), tr("备注")});
    auto *delegate = new ValueDelegate(m_table);
    m_table->setItemDelegateForColumn(ValueColumn, delegate);
    delegate->beginEdit = [this, delegate](int row) {
        delegate->hint.clear();
        if (!activeModbusConfig || row < 0 || row >= m_listed.size()) return true;
        const auto config = activeModbusConfig();
        if (config.points.isEmpty()) return true;
        const auto &channel = m_store->channel(m_listed.at(row));
        if (channel.virtualChannel || channel.staticChannel) return true;
        const QString target = deviceName(m_listed.at(row)).trimmed();
        for (int i = 0; i < config.points.size(); ++i) {
            const auto &point = config.points.at(i);
            const QString address = Modbus::modscanName(point.function, point.address);
            // 镜像通道传输的是界面地址，本机通道保留完整 Modscan 编号。
            const bool mirror = channel.address == QString::number(point.address + config.addressBase);
            if (address != channel.address && !mirror) continue;
            if (point.name.trimmed() != target && i != m_listed.at(row)) continue;
            const QString label = tr("%1 %2（地址 %3）").arg(Modbus::functionName(point.function), address)
                                      .arg(point.address + config.addressBase);
            if (!Modbus::isWritable(point)) {
                m_status->setText(tr("%1 · 只读").arg(label));
                return false;
            }
            delegate->hint = tr("%1 · 写入范围 %2").arg(label, writeRange(point));
            m_status->setText(delegate->hint);
            return true;
        }
        return true;
    };
    connect(delegate, &QAbstractItemDelegate::closeEditor, this, [this, delegate] {
        if (m_status->text() == delegate->hint) m_status->clear();
    });
    m_table->verticalHeader()->hide();
    m_table->setSelectionMode(QAbstractItemView::NoSelection);
    // 双击能改的只有「当前值」(填要写入的数)和「备注」(写给自己看的)，别的格子去掉了可编辑的标记
    m_table->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);
    // 列宽跟资源管理器一样自己拖：按住表头两列之间的分隔线拖动，双击分隔线按内容自动调宽。拖过的存进布局
    QHeaderView *header = m_table->horizontalHeader();
    header->setSectionResizeMode(QHeaderView::Interactive);
    header->setStretchLastSection(false);
    header->setMinimumSectionSize(36);
    m_table->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_table->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_vScroll = new QScrollBar(Qt::Vertical, m_table);
    m_vScroll->hide();
    auto *innerVBar = m_table->verticalScrollBar();
    connect(innerVBar, &QScrollBar::rangeChanged, this, [this, innerVBar](int min, int max) {
        m_vScroll->setRange(min, max);
        m_vScroll->setPageStep(innerVBar->pageStep());
        m_vScroll->setSingleStep(innerVBar->singleStep());
        m_vScroll->setVisible(max > min);
        placeVerticalScrollBar();
    });
    connect(innerVBar, &QScrollBar::valueChanged, m_vScroll, &QScrollBar::setValue);
    connect(m_vScroll, &QScrollBar::valueChanged, innerVBar, &QScrollBar::setValue);
    m_table->installEventFilter(this);
    connect(header, &QHeaderView::sectionResized, this, [this, header](int column, int oldSize, int) {
        if (m_applyingWidths)
            return;  // 程序自己调的(备注占剩下的地方)，不算用户拖的
        fitColumnWidths(column, oldSize);
        m_columnWidths.clear();
        for (int c = 0; c < ColumnCount; ++c)
            m_columnWidths.append(header->sectionSize(c));
    });
    connect(header, &QHeaderView::sectionHandleDoubleClicked, m_table, &QTableView::resizeColumnToContents);
    // 右键表头：调乱了一下恢复(「备注」重新占剩下的地方)
    header->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(header, &QWidget::customContextMenuRequested, this, [this, header](const QPoint &pos) {
        QMenu menu;
        fillHeaderMenu(&menu);
        menu.exec(header->mapToGlobal(pos));
    });
    m_table->viewport()->installEventFilter(this);
    m_table->setColumnHidden(NoteColumn, !m_showNote);
    applyColumnWidths();
    m_table->verticalHeader()->setDefaultSectionSize(30);

    m_status->setProperty("role", "hint");
    m_status->setWordWrap(true);

    m_content = new QWidget(this);
    auto *layout = new QVBoxLayout(m_content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);

    m_searchBar = new QWidget(m_content);
    auto *searchLayout = new QVBoxLayout(m_searchBar);
    searchLayout->setContentsMargins(0, 0, 0, 0);
    searchLayout->setSpacing(4);
    m_search->setObjectName(QStringLiteral("parameterSearch"));
    m_search->setPlaceholderText(tr("搜索名称或通道"));
    m_search->setClearButtonEnabled(true);
    m_search->installEventFilter(this);
    searchLayout->addWidget(m_search);

    // 写其他参数：要写的不在表里(Modbus：只写不读、没加进读取列表的寄存器)，填名字或地址直接写(收在顶部抽屉，只读时隐藏)
    m_direct = new QWidget(m_searchBar);
    auto *direct = new QHBoxLayout(m_direct);
    direct->setContentsMargins(0, 0, 0, 0);
    direct->setSpacing(8);
    m_directAddress = new QLineEdit(m_direct);
    m_directValue = new QLineEdit(m_direct);
    m_directValue->setPlaceholderText(tr("值"));
    m_directAddress->installEventFilter(this);
    m_directValue->installEventFilter(this);
    auto *directWrite = new QPushButton(tr("写入"), m_direct);
    directWrite->setProperty("size", "small");
    connect(directWrite, &QPushButton::clicked, this, &ParameterTile::writeDirect);
    connect(m_directValue, &QLineEdit::returnPressed, this, &ParameterTile::writeDirect);
    connect(m_directAddress, &QLineEdit::returnPressed, m_directValue, qOverload<>(&QWidget::setFocus));
    direct->addWidget(m_directAddress, 1);
    direct->addWidget(m_directValue, 1);
    direct->addWidget(directWrite);
    searchLayout->addWidget(m_direct);

    m_searchBar->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    m_searchBar->setMaximumHeight(0);
    m_searchBar->hide();
    layout->addWidget(m_searchBar);

    m_searchAnim = new QVariantAnimation(this);
    m_searchAnim->setDuration(180);
    m_searchAnim->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_searchAnim, &QVariantAnimation::valueChanged, this, [this](const QVariant &v) {
        m_searchBar->setMaximumHeight(v.toInt());
    });
    connect(m_searchAnim, &QVariantAnimation::finished, this, [this] {
        if (!m_searchOpen)
            m_searchBar->hide();
    });

    m_searchHideTimer = new QTimer(this);
    m_searchHideTimer->setSingleShot(true);
    m_searchHideTimer->setInterval(3500);
    connect(m_searchHideTimer, &QTimer::timeout, this, [this] {
        if (!topBarHasText())
            setSearchBarOpen(false);
    });

    layout->addWidget(m_table, 1);
    auto onTopTextChanged = [this] {
        if (topBarHasText()) {
            setSearchBarOpen(true);
            m_searchHideTimer->stop();
        } else if (m_searchOpen) {
            m_searchHideTimer->start();
        }
    };
    connect(m_search, &QLineEdit::textChanged, this, [this, onTopTextChanged] {
        filterRows();
        onTopTextChanged();
    });
    connect(m_directAddress, &QLineEdit::textChanged, this, onTopTextChanged);
    connect(m_directValue, &QLineEdit::textChanged, this, onTopTextChanged);
    layout->addWidget(m_status);
    enableSettings();
    setContent(m_content);
    // 顶上那一条渐变毛玻璃：名字、✕ 平时藏着，鼠标在顶上停 0.5 秒才跟玻璃一起淡入，名字压在玻璃上面
    m_topGlass = new TopGlass(this);
    m_topGlass->setObjectName(QStringLiteral("topGlass"));
    m_topGlassEffect = new QGraphicsOpacityEffect(m_topGlass);
    m_topGlass->setGraphicsEffect(m_topGlassEffect);
    m_topGlass->setGeometry(0, 0, width(), qMin(height(), kTopGlassHeight));
    m_topGlass->hide();
    placeOverlays();  // 名字、✕ 要在玻璃上面
    m_glassTimer = new QTimer(this);
    m_glassTimer->setInterval(200);  // 底下的表格一直在变：玻璃跟着重新糊一张
    connect(m_glassTimer, &QTimer::timeout, this, &ParameterTile::refreshTopGlass);
    setChromeRevealDelay(500);
    updateTopGlass();

    // 改了备注：按设备给的名字记下来(rebuild 里填表时信号是挡住的，到这里的都是用户改的)
    connect(m_table, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *item) {
        if (item->row() < 0 || item->row() >= m_listed.size())
            return;
        if (item->column() == ValueColumn) {
            writeValue(item->row(), item->text().trimmed());  // 填了要写入的数：发出去
            return;
        }
        if (item->column() != NoteColumn)
            return;
        const QString name = deviceName(m_listed.at(item->row()));
        const QString text = item->text().trimmed();
        if (text.isEmpty())
            m_notes.remove(name);
        else
            m_notes.insert(name, text);
    });
    connect(m_store, &ChannelStore::channelsChanged, this, &ParameterTile::refresh);
    connect(m_timer, &QTimer::timeout, this, &ParameterTile::refresh);
    // 显示时才启动刷新；隐藏页面保留数据与配置，不重建表格。
    m_timer->setInterval(200);  // 当前值每秒刷新 5 次，够看了，也不会闪
    refresh();
}

void ParameterTile::showEvent(QShowEvent *event)
{
    Tile::showEvent(event);
    refresh();
    m_timer->start();
    updateTopGlass();
}

void ParameterTile::resizeEvent(QResizeEvent *event)
{
    Tile::resizeEvent(event);
    if (m_topGlass)
        m_topGlass->setGeometry(0, 0, width(), qMin(height(), kTopGlassHeight));
}

void ParameterTile::chromeOpacityChanged(double)
{
    updateTopGlass();
}

// 顶上那条渐变毛玻璃跟名字、✕ 一个透明度：它们藏起来的时候整条不显示，不挡表格的表头和第一行
void ParameterTile::updateTopGlass()
{
    if (!m_topGlass)
        return;
    const double opacity = titleMode() == ChromeMode::Always ? 1.0 : chromeOpacity();
    const bool visible = opacity > 0.01;
    if (visible && !m_topGlass->isVisible()) {
        refreshTopGlass();  // 出来之前先糊一张底下的
        m_topGlass->show();
        placeOverlays();    // 玻璃是后建的，压在了名字、✕ 上面：重新摆一次把它们抬上来
    } else if (!visible && m_topGlass->isVisible()) {
        m_topGlass->hide();
        if (m_glassTimer)
            m_glassTimer->stop();
        return;
    }
    if (visible) {
        m_topGlassEffect->setOpacity(opacity);
        if (!m_glassTimer->isActive())
            m_glassTimer->start();
    }
}

// 把玻璃底下那一条(表格)按"渐进毛玻璃"糊掉：几层模糊半径不同的图叠起来，越靠边越糊，跟视频控件上下两条一样
void ParameterTile::refreshTopGlass()
{
    if (!m_topGlass || !m_table)
        return;
    const QRect band(0, 0, width(), qMin(height(), kTopGlassHeight));
    const QPoint offset = m_table->mapTo(this, QPoint(0, 0));
    const QRect area = QRect(offset, m_table->size()).intersected(band);
    if (area.isEmpty())
        return;
    const QPixmap underneath = m_table->grab(area.translated(-offset));
    const qreal ratio = underneath.devicePixelRatio();
    // extent 从玻璃的上边算起；表格跟玻璃上边之间空着的那几像素就是 skip(跟视频上下留黑边时一样)
    const QImage layer = Glass::progressive(underneath.toImage(), qRound(band.height() * ratio),
                                            qRound(area.top() * ratio), true, ratio);
    m_topGlass->setLayer(layer, area.topLeft());
}
void ParameterTile::hideEvent(QHideEvent *event)
{
    m_timer->stop();
    if (m_glassTimer)
        m_glassTimer->stop();
    Tile::hideEvent(event);
}

QList<int> ParameterTile::rows() const
{
    QList<int> result;
    if (m_showAll) {
        for (int i = 0; i < m_store->count(); ++i)
            result.append(i);
        return result;
    }
    for (int channel : m_channels) {
        if (channel >= 0 && channel < m_store->count())
            result.append(channel);
    }
    return result;
}

QString ParameterTile::deviceName(int channel) const
{
    const ChannelStore::Channel &c = m_store->channel(channel);
    return c.deviceName.isEmpty() ? c.name : c.deviceName;
}

void ParameterTile::fillHeaderMenu(QMenu *menu)
{
    auto *showNote = menu->addAction(tr("显示备注列"));
    showNote->setCheckable(true);
    showNote->setChecked(m_showNote);
    connect(showNote, &QAction::toggled, this, &ParameterTile::setNoteColumnVisible);
    menu->addAction(tr("恢复默认列宽"), this, [this] {
        m_columnWidths.clear();
        applyColumnWidths();
    });
}

void ParameterTile::setNoteColumnVisible(bool visible)
{
    if (m_showNote == visible)
        return;
    m_showNote = visible;
    m_table->setColumnHidden(NoteColumn, !m_showNote);
    applyColumnWidths();
}

bool ParameterTile::topBarHasText() const
{
    return !m_search->text().isEmpty() || !m_directAddress->text().isEmpty() || !m_directValue->text().isEmpty();
}

void ParameterTile::setSearchBarOpen(bool open)
{
    if (open) {
        if (!m_searchOpen) {
            m_searchOpen = true;
            m_searchBar->show();
            const int target = m_searchBar->sizeHint().height();
            m_searchAnim->stop();
            m_searchAnim->setStartValue(m_searchBar->maximumHeight());
            m_searchAnim->setEndValue(target);
            m_searchAnim->start();
        }
        if (!topBarHasText())
            m_searchHideTimer->start();
        else
            m_searchHideTimer->stop();
        return;
    }
    if (!m_searchOpen && m_searchBar->isHidden())
        return;
    m_searchOpen = false;
    m_searchHideTimer->stop();
    for (QLineEdit *edit : {m_search, m_directAddress, m_directValue}) {
        if (edit && edit->hasFocus())
            edit->clearFocus();
    }
    m_searchAnim->stop();
    m_searchAnim->setStartValue(m_searchBar->maximumHeight());
    m_searchAnim->setEndValue(0);
    m_searchAnim->start();
}

void ParameterTile::fitColumnWidths(int changed, int oldSize)
{
    if (m_applyingWidths || !m_table->isVisible())
        return;
    QHeaderView *header = m_table->horizontalHeader();
    const int last = m_showNote ? NoteColumn : UnitColumn;
    const int available = m_table->viewport()->width();
    const int minimum = header->minimumSectionSize();
    const QString lastTitle = m_table->horizontalHeaderItem(last) ? m_table->horizontalHeaderItem(last)->text() : QString();
    const int lastMinimum = qMax(minimum, header->fontMetrics().horizontalAdvance(lastTitle) + 24);
    auto minimumOf = [&](int column) { return column == last ? lastMinimum : minimum; };
    if (available < last * minimum + lastMinimum)
        return;
    m_applyingWidths = true;
    auto othersWidth = [header, last] {
        int width = 0;
        for (int column = 0; column < last; ++column)
            width += header->sectionSize(column);
        return width;
    };
    if (changed >= 0 && changed < last && oldSize >= 0) {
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
            const int share = remainingExtra > 0 ? int(qint64(remaining) * weight / remainingExtra) : 0;
            header->resizeSection(column, minimum + share);
            remaining -= share;
            remainingExtra -= weight;
        }
    }
    header->resizeSection(last, qMax(lastMinimum, available - othersWidth()));
    m_applyingWidths = false;
}

void ParameterTile::applyColumnWidths()
{
    m_applyingWidths = true;
    const int last = m_showNote ? NoteColumn : UnitColumn;
    const int defaults[] = {80, 60, 80, 56, 0};
    const bool hasCustom = (m_columnWidths.size() == ColumnCount);
    int used = 0;
    for (int column = 0; column <= last; ++column) {
        if (column == last)
            continue;
        const int width = qMax(36, hasCustom ? m_columnWidths.at(column) : defaults[column]);
        m_table->setColumnWidth(column, width);
        used += width;
    }
    m_table->setColumnWidth(last, qMax(36, m_table->viewport()->width() - used));
    m_applyingWidths = false;
    fitColumnWidths(-1, -1);
}

void ParameterTile::placeVerticalScrollBar()
{
    if (!m_vScroll)
        return;
    const int headerH = m_table->horizontalHeader()->height();
    m_vScroll->setGeometry(m_table->width() - 9, headerH + 1, 8, qMax(0, m_table->height() - headerH - 2));
    m_vScroll->raise();
}

bool ParameterTile::eventFilter(QObject *watched, QEvent *event)
{
    // 看的是表格本身的大小：控件刚建好、布局还没排完时，控件的大小跟表格最后的大小对不上
    if (watched == m_table) {
        if (event->type() == QEvent::Resize)
            placeVerticalScrollBar();
        else if (event->type() == QEvent::KeyPress && m_searchOpen
                 && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) {
            setSearchBarOpen(false);
            return true;
        }
    } else if (watched == m_table->viewport()) {
        if (event->type() == QEvent::Resize)
            applyColumnWidths();
        else if (event->type() == QEvent::KeyPress && m_searchOpen
                 && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) {
            setSearchBarOpen(false);
            return true;
        }
        else if (event->type() == QEvent::Wheel) {
            const int dy = static_cast<QWheelEvent *>(event)->angleDelta().y();
            const auto *vbar = m_table->verticalScrollBar();
            const bool atTop = !vbar || vbar->value() <= vbar->minimum();
            if (dy > 0 && atTop) {
                setSearchBarOpen(true);
                event->accept();
                return true;
            }
            if (dy < 0) {
                if (m_searchOpen && !topBarHasText()) {
                    setSearchBarOpen(false);
                    event->accept();
                    return true;
                }
                if (!m_searchOpen && m_searchBar->isVisible()) {
                    event->accept();
                    return true;
                }
            }
        }
    } else if (watched == m_search || watched == m_directAddress || watched == m_directValue) {
        if (event->type() == QEvent::KeyPress) {
            if (static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) {
                setSearchBarOpen(false);
                return true;
            }
            if (m_searchOpen && !topBarHasText())
                m_searchHideTimer->start();
        } else if (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::FocusIn
                   || event->type() == QEvent::FocusOut) {
            if (m_searchOpen && !topBarHasText())
                m_searchHideTimer->start();
        }
    }
    return Tile::eventFilter(watched, event);
}

QString ParameterTile::nameText(const ChannelStore::Channel &channel) const
{
    // 名字就是地址(还没起名)：不在两列里重复写地址，跟侧边栏一样写「未命名」
    return channel.unnamed() ? tr("未命名") : channel.name;
}

QString ParameterTile::commandFor(const QString &name, const QString &value) const
{
    QString command = m_template;
    command.replace(QStringLiteral("${name}"), name);
    command.replace(QStringLiteral("${value}"), value);
    return command;
}

void ParameterTile::refresh()
{
    // 正在格子里打字(双击当前值、双击备注)：这一轮什么都不动。
    // 重建会把正在编辑的格子删掉、刷新会把打的字冲掉，等提交完下一轮再跟上
    if (m_table->findChild<QLineEdit *>() != nullptr)
        return;
    const QList<int> listed = rows();
    QStringList names;
    for (int channel : listed)
        names.append(deviceName(channel));
    if (listed != m_listed || names != m_listedNames)
        rebuild();
    refreshOtherRow();
    const QSignalBlocker blocker(m_table);  // 这里是程序改文字，不是用户填了要写入的值
    for (int row = 0; row < m_listed.size() && row < m_table->rowCount(); ++row) {
        const ChannelStore::Channel &channel = m_store->channel(m_listed.at(row));
        const float value = m_store->displayValue(m_listed.at(row), displayLag());  // 暂停时跟示波器停在同一刻
        QTableWidgetItem *item = m_table->item(row, ValueColumn);
        const QString text = formatValue(double(value), m_format, m_decimals);
        if (item && item->text() != text)
            item->setText(text);
        if (QTableWidgetItem *name = m_table->item(row, NameColumn)) {
            const QString shown = nameText(channel);
            if (name->text() != shown) {
                name->setText(shown);
                name->setForeground(channel.unnamed() ? Theme::color(QStringLiteral("mutedText"))
                                                      : Theme::color(QStringLiteral("text")));
            }
        }
        if (QTableWidgetItem *address = m_table->item(row, AddressColumn); address && address->text() != channel.displayAddress())
            address->setText(channel.displayAddress());
        if (QTableWidgetItem *unit = m_table->item(row, UnitColumn); unit && unit->text() != channel.unit)
            unit->setText(channel.unit);
    }
    if (m_listed.isEmpty())
        m_status->setText(tr("尚无通道：连接设备后此处列出各通道的当前值。Modbus 连接中配置的每个点对应一行"));
    else if (m_status->text().startsWith(tr("尚无通道")))
        m_status->clear();
    if (!m_search->text().isEmpty())
        filterRows();
}

void ParameterTile::filterRows()
{
    const QString query = m_search->text().trimmed();
    for (int row = 0; row < m_listed.size() && row < m_table->rowCount(); ++row) {
        const int index = m_listed.at(row);
        if (index >= m_store->count())
            continue;
        const auto &channel = m_store->channel(index);
        const QString address = channel.displayAddress().isEmpty() ? QStringLiteral("CH%1").arg(index) : channel.displayAddress();
        const bool matches = query.isEmpty() || nameText(channel).contains(query, Qt::CaseInsensitive)
                             || address.contains(query, Qt::CaseInsensitive)
                             || deviceName(index).contains(query, Qt::CaseInsensitive);
        m_table->setRowHidden(row, !matches);
    }
}

QString ParameterTile::formatValue(double value, Format format, int decimals)
{
    if (!std::isfinite(value))
        return QStringLiteral("—");
    const bool integer = value == std::floor(value) && std::abs(value) < 4294967296.0;
    if (format == Format::Decimal || !integer)
        return QString::number(value, 'f', decimals);
    // 负数按补码：16 位放得下就按 16 位，不然按 32 位
    const bool wide = value > 65535.0 || value < -32768.0;
    const quint32 bits = wide ? quint32(qint64(value)) : quint32(quint16(qint32(value)));
    const int width = wide ? 32 : 16;
    if (format == Format::Hex)
        return QStringLiteral("0x%1").arg(bits, width / 4, 16, QLatin1Char('0')).toUpper().replace(QStringLiteral("0X"), QStringLiteral("0x"));
    QString binary = QStringLiteral("%1").arg(bits, width, 2, QLatin1Char('0'));
    for (int i = width - 4; i > 0; i -= 4)
        binary.insert(i, QLatin1Char(' '));  // 四位一组，好数
    return binary;
}

void ParameterTile::rebuild()
{
    m_listed = rows();
    m_listedNames.clear();
    for (int channel : std::as_const(m_listed))
        m_listedNames.append(deviceName(channel));
    const QSignalBlocker blocker(m_table);  // 填表不算用户改了备注 / 填了要写入的值
    m_table->setRowCount(0);
    m_table->setRowCount(int(m_listed.size()));
    for (int row = 0; row < m_listed.size(); ++row) {
        const int channel = m_listed.at(row);
        const Qt::ItemFlags readOnly = Qt::ItemIsEnabled;
        const QString name = deviceName(channel);
        auto *nameItem = new QTableWidgetItem(nameText(m_store->channel(channel)));
        if (m_store->channel(channel).unnamed())
            nameItem->setForeground(Theme::color(QStringLiteral("mutedText")));
        nameItem->setToolTip(m_store->channel(channel).unnamed()
                                 ? tr("尚未命名：在侧边栏通道列表中双击命名。发送时 ${name} 替换为「%1」").arg(name)
                                 : tr("发送时 ${name} 换成「%1」").arg(name));
        nameItem->setFlags(readOnly);
        m_table->setItem(row, NameColumn, nameItem);
        auto *address = new QTableWidgetItem(m_store->channel(channel).displayAddress());
        address->setFlags(readOnly);
        address->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        m_table->setItem(row, AddressColumn, address);
        // 当前值：平时显示设备发来的值，双击就能填要写入的数，回车发送(见 itemChanged)
        auto *value = new QTableWidgetItem;
        value->setFlags(Qt::ItemIsEnabled | Qt::ItemIsEditable);
        value->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        value->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        m_table->setItem(row, ValueColumn, value);
        auto *unit = new QTableWidgetItem(m_store->channel(channel).unit);
        unit->setFlags(readOnly);
        m_table->setItem(row, UnitColumn, unit);
        // 备注放最后：没有备注时不占中间的地方
        auto *note = new QTableWidgetItem(m_notes.value(name));
        note->setToolTip(tr("双击填写备注，例如该地址的含义、正常范围等"));
        note->setFlags(Qt::ItemIsEnabled | Qt::ItemIsEditable);
        m_table->setItem(row, NoteColumn, note);
    }
}

// 用户在「当前值」那一格填完(回车，或者点到别处提交)：按模板发给设备。
// 空着不发；下一轮刷新会把设备发来的当前值填回去，所以这一格不会留着用户打的字
void ParameterTile::writeValue(int row, const QString &value)
{
    if (row < 0 || row >= m_listed.size())
        return;
    if (value.isEmpty()) {
        m_status->setText(tr("「%1」没有填写要写入的值").arg(m_store->channel(m_listed.at(row)).name));
        return;
    }
    const QString command = commandFor(deviceName(m_listed.at(row)), value);
    emit commandRequested(command.toUtf8() + m_lineEnding);
    m_status->setText(tr("已发送 %1。写没写成看终端，当前值会跟着变").arg(command));
}

void ParameterTile::refreshOtherRow()
{
    if (!m_directAddress->placeholderText().isEmpty())
        return;
    m_directAddress->setPlaceholderText(tr("名称或通道"));
    m_directAddress->setToolTip(tr("表里没有的也能写，换成写命令模板里的 ${name}。\n"
                                   "Modbus：通道就是寄存器地址，保持寄存器写 40001 这种，线圈写 00001 这种，或者「编辑点表…」里点的名字"));
    m_directValue->setToolTip(tr("换成写命令模板里的 ${value}。Modbus 按地址写只能写整数(-32768 ~ 65535)"));
}

void ParameterTile::writeDirect()
{
    const QString address = m_directAddress->text().trimmed();
    const QString value = m_directValue->text().trimmed();
    if (address.isEmpty() || value.isEmpty()) {
        m_status->setText(tr("写其他参数：名称或通道、值都要填"));
        return;
    }
    const QString command = commandFor(address, value);
    emit commandRequested(command.toUtf8() + m_lineEnding);
    m_status->setText(tr("已发送 %1。写没写成看终端").arg(command));
}

QJsonObject ParameterTile::exportValues() const
{
    QJsonArray params;
    for (int channel : m_listed) {
        const ChannelStore::Channel &c = m_store->channel(channel);
        const float latest = m_store->latestValue(channel);
        if (!std::isfinite(latest) || !m_store->readError(channel).isEmpty())
            continue;  // 没值的不存
        QJsonObject param{{"name", deviceName(channel)}, {"value", double(latest)}};
        if (!c.unit.isEmpty())
            param.insert("unit", c.unit);
        if (m_notes.contains(deviceName(channel)))
            param.insert("note", m_notes.value(deviceName(channel)));  // 只是给人看的，写回去时不用
        params.append(param);
    }
    return {{"velixParams", 1}, {"params", params}};
}

QList<QByteArray> ParameterTile::commandsFromFile(const QJsonObject &file, QString *error) const
{
    QList<QByteArray> commands;
    if (!file.value("params").isArray()) {
        if (error)
            *error = tr("不是参数文件(没有 params)");
        return {};
    }
    const QJsonArray params = file.value("params").toArray();
    for (int i = 0; i < params.size(); ++i) {
        const QJsonObject param = params.at(i).toObject();
        const QString name = param.value("name").toString().trimmed();
        const QJsonValue value = param.value("value");
        if (name.isEmpty() || !(value.isDouble() || value.isString())) {
            if (error)
                *error = tr("第 %1 个参数缺名字或值").arg(i + 1);
            return {};
        }
        const QString text = value.isDouble() ? QString::number(value.toDouble(), 'g', 10) : value.toString().trimmed();
        commands.append(commandFor(name, text).toUtf8() + m_lineEnding);
    }
    return commands;
}

void ParameterTile::exportToFile()
{
    const QString path = QFileDialog::getSaveFileName(this, tr("导出参数"), tr("参数.json"), tr("参数文件 (*.json)"));
    if (path.isEmpty())
        return;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(this, tr("导出参数"), tr("写不进去：%1").arg(file.errorString()));
        return;
    }
    const QJsonObject json = exportValues();
    file.write(QJsonDocument(json).toJson());
    m_status->setText(tr("导出了 %1 个参数").arg(json.value("params").toArray().size()));
}

void ParameterTile::writeFromFile()
{
    const QString path = QFileDialog::getOpenFileName(this, tr("从文件写入参数"), QString(), tr("参数文件 (*.json)"));
    if (path.isEmpty())
        return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        QMessageBox::warning(this, tr("从文件写入参数"), tr("打不开：%1").arg(file.errorString()));
        return;
    }
    QString error;
    const QList<QByteArray> commands = commandsFromFile(QJsonDocument::fromJson(file.readAll()).object(), &error);
    if (commands.isEmpty()) {
        QMessageBox::warning(this, tr("从文件写入参数"), error.isEmpty() ? tr("文件里没有参数") : error);
        return;
    }
    QStringList preview;
    for (int i = 0; i < commands.size() && i < 8; ++i)
        preview << QString::fromUtf8(commands.at(i)).trimmed();
    if (commands.size() > 8)
        preview << tr("…共 %1 条").arg(commands.size());
    if (QMessageBox::question(this, tr("从文件写入参数"),
                              tr("要给设备发这 %1 条命令：\n\n%2").arg(commands.size()).arg(preview.join(QLatin1Char('\n'))))
        != QMessageBox::Yes)
        return;
    for (const QByteArray &command : commands)
        emit commandRequested(command);
    m_status->setText(tr("从文件发了 %1 条。写没写成看终端").arg(commands.size()));
}

void ParameterTile::fillContextMenu(QMenu *menu)
{
    menu->addAction(tr("导出当前值…"), this, &ParameterTile::exportToFile)->setEnabled(!m_listed.isEmpty());
    menu->addAction(tr("从文件写入…"), this, &ParameterTile::writeFromFile);
}

void ParameterTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("参数表设置"));

    auto *command = new QLineEdit(m_template, &dialog);
    command->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    command->setMinimumWidth(260);
    auto *commandHint = new QLabel(tr("双击表格里的「当前值」填写要写入的数，按回车发送。\n"
                                      "${name} 替换为设备提供的通道名，${value} 替换为填写的数。\n"
                                      "Modbus 连接使用默认的「W ${name} ${value}」；其他设备请改为其支持的格式"),
                                   &dialog);
    commandHint->setProperty("role", "hint");
    HelpText::attach(commandHint);
    auto *ending = new QComboBox(&dialog);
    LineEnding::populate(ending, m_lineEnding);
    auto *decimals = new QSpinBox(&dialog);
    decimals->setRange(0, 8);
    decimals->setValue(m_decimals);

    auto *format = new QComboBox(&dialog);
    format->addItem(tr("十进制"), int(Format::Decimal));
    format->addItem(tr("十六进制"), int(Format::Hex));
    format->addItem(tr("二进制"), int(Format::Binary));
    format->setToolTip(tr("十六进制和二进制仅适用于整数"));
    format->setCurrentIndex(format->findData(int(m_format)));
    auto *showNote = new QCheckBox(tr("显示备注列"), &dialog);
    showNote->setChecked(m_showNote);
    auto *selectAll = new QPushButton(tr("全选"), &dialog);
    auto *selectNone = new QPushButton(tr("全不选"), &dialog);
    selectAll->setProperty("size", "small");
    selectNone->setProperty("size", "small");
    auto *channelHeader = new QHBoxLayout;
    channelHeader->setContentsMargins(0, 0, 0, 0);
    channelHeader->setSpacing(6);
    channelHeader->addWidget(selectAll);
    channelHeader->addWidget(selectNone);
    channelHeader->addStretch();

    auto *list = new QListWidget(&dialog);
    for (int i = 0; i < m_store->count(); ++i) {
        auto *item = new QListWidgetItem(m_store->channel(i).name, list);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(m_showAll || m_channels.contains(i) ? Qt::Checked : Qt::Unchecked);
        item->setData(Qt::UserRole, i);
    }
    list->setMinimumHeight(140);
    selectAll->setEnabled(list->count() > 0);
    selectNone->setEnabled(list->count() > 0);
    for (bool checked : {true, false}) {
        connect(checked ? selectAll : selectNone, &QPushButton::clicked, list, [list, checked] {
            for (int row = 0; row < list->count(); ++row)
                list->item(row)->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
        });
    }

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("写入命令模板"), command);
    form->addRow(QString(), commandHint);
    form->addRow(tr("行尾"), ending);
    form->addRow(tr("当前值显示"), format);
    form->addRow(tr("小数位数"), decimals);
    form->addRow(QString(), showNote);
    form->addRow(tr("显示通道"), channelHeader);
    form->addRow(QString(), list);
    form->addRow(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return;

    m_template = command->text().trimmed().isEmpty() ? QStringLiteral("W ${name} ${value}") : command->text().trimmed();
    m_lineEnding = ending->currentData().toByteArray();
    m_decimals = decimals->value();
    m_format = Format(format->currentData().toInt());
    setNoteColumnVisible(showNote->isChecked());
    m_channels.clear();
    for (int row = 0; row < list->count(); ++row) {
        if (list->item(row)->checkState() == Qt::Checked)
            m_channels.append(list->item(row)->data(Qt::UserRole).toInt());
    }
    m_showAll = (list->count() == 0 || m_channels.size() == list->count());
    m_listed.clear();  // 小数位数可能变了：重新列一遍
    refresh();
}

// 保存：{"showAll": true, "channels": [0, 2], "command": "W ${name} ${value}", "lineEnding": "\r\n", "decimals": 3, "format": 0, "notes": {"40001": "电机转速"}, "showNote": false, "columnWidths": [90, 70, 180, 90, 50]}
QJsonObject ParameterTile::saveSettings() const
{
    QJsonArray channels;
    for (int channel : m_channels)
        channels.append(channel);
    QJsonObject notes;
    for (auto it = m_notes.cbegin(); it != m_notes.cend(); ++it)
        notes.insert(it.key(), it.value());
    QJsonArray widths;  // 用户拖过的列宽；没拖过是空的(最后一列占剩下的地方)
    for (int width : m_columnWidths)
        widths.append(width);
    return {{"showAll", m_showAll}, {"channels", channels}, {"command", m_template},
            {"lineEnding", QString::fromLatin1(m_lineEnding)}, {"decimals", m_decimals}, {"format", int(m_format)},
            {"notes", notes}, {"showNote", m_showNote}, {"columnWidths", widths}};
}

void ParameterTile::loadSettings(const QJsonObject &settings)
{
    m_showAll = settings.value("showAll").toBool(true);
    m_channels.clear();
    for (const QJsonValue &value : settings.value("channels").toArray())
        m_channels.append(value.toInt());
    const QString command = settings.value("command").toString().trimmed();
    m_template = command.isEmpty() ? QStringLiteral("W ${name} ${value}") : command;
    m_lineEnding = settings.value("lineEnding").toString(QStringLiteral("\r\n")).toLatin1();
    m_decimals = qBound(0, settings.value("decimals").toInt(3), 8);
    m_format = Format(qBound(0, settings.value("format").toInt(0), 2));
    m_notes.clear();
    const QJsonObject notes = settings.value("notes").toObject();
    for (auto it = notes.constBegin(); it != notes.constEnd(); ++it) {
        if (!it.value().toString().trimmed().isEmpty())
            m_notes.insert(it.key(), it.value().toString().trimmed());
    }
    const bool showNote = settings.contains("showNote") ? settings.value("showNote").toBool() : !m_notes.isEmpty();
    m_columnWidths.clear();
    const QJsonArray widths = settings.value("columnWidths").toArray();
    if (widths.size() == ColumnCount) {
        for (const QJsonValue &width : widths)
            m_columnWidths.append(width.toInt());
    }
    setNoteColumnVisible(showNote);
    applyColumnWidths();
    m_listed.clear();
    refresh();
}

void ParameterTile::channelRemoved(int index)
{
    QList<int> kept;
    for (int channel : std::as_const(m_channels)) {
        const int moved = afterRemoval(channel, index, -1);
        if (moved >= 0)
            kept.append(moved);
    }
    m_channels = kept;
}

void ParameterTile::channelInserted(int index)
{
    for (int &channel : m_channels)
        channel = afterInsertion(channel, index);
}
