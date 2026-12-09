#include "ui/frameinspectortile.h"

#include <QComboBox>
#include <QDateTime>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSplitter>
#include <QTableWidget>
#include <QTimer>
#include <QShowEvent>
#include <QHideEvent>
#include <QVBoxLayout>

#include <cmath>

#include "data/channelstore.h"
#include "ui/theme.h"

namespace {

constexpr int kPreviewBytes = 24;  // 表里「内容」一列最多显示多少字节，多的写 …

QString hexBytes(const QByteArray &bytes, int limit)
{
    QString text = QString::fromLatin1(bytes.left(limit).toHex(' ')).toUpper();
    if (bytes.size() > limit)
        text += QStringLiteral(" …");
    return text;
}

// 十六进制加右边的可显示字符，每行 16 个字节，跟常见的十六进制查看器一样
QString hexDump(const QByteArray &bytes)
{
    QStringList lines;
    for (qsizetype offset = 0; offset < bytes.size(); offset += 16) {
        const QByteArray row = bytes.mid(offset, 16);
        QString hex = QString::fromLatin1(row.toHex(' ')).toUpper();
        hex = hex.leftJustified(16 * 3 - 1, QLatin1Char(' '));
        QString ascii;
        for (char c : row)
            ascii += uchar(c) >= 0x20 && uchar(c) < 0x7f ? QLatin1Char(c) : QLatin1Char('.');
        lines << QStringLiteral("%1  %2  %3").arg(offset, 4, 16, QLatin1Char('0')).arg(hex, ascii);
    }
    return lines.join(QLatin1Char('\n'));
}

QString kindColorName(FrameLog::Kind kind)
{
    switch (kind) {
    case FrameLog::Kind::Frame:
        return QStringLiteral("success");
    case FrameLog::Kind::Discarded:
        return QStringLiteral("danger");
    case FrameLog::Kind::Unknown:
        return QStringLiteral("warning");
    case FrameLog::Kind::Text:
    case FrameLog::Kind::Info:
        break;
    }
    return QStringLiteral("mutedText");
}

} // namespace

FrameInspectorTile::FrameInspectorTile(const QString &title, FrameLog *log, ChannelStore *store, QWidget *parent)
    : Tile(title, parent)
    , m_log(log)
    , m_store(store)
    , m_filter(new QComboBox(this))
    , m_pause(new QPushButton(tr("暂停"), this))
    , m_table(new QTableWidget(this))
    , m_details(new QPlainTextEdit(this))
    , m_timer(new QTimer(this))
{
    m_log->acquire();  // 有人看了，解码器开始记
    m_lastSequence = m_log->lastSequence();  // 只看从现在起收到的

    m_filter->addItem(tr("全部"), int(Filter::All));
    m_filter->addItem(tr("仅显示数据帧"), int(Filter::Frames));
    m_filter->addItem(tr("仅显示异常帧"), int(Filter::Problems));
    m_filter->setToolTip(tr("异常数据：因校验错误、帧尾错误被丢弃的帧，以及无法识别的字节"));
    connect(m_filter, &QComboBox::currentIndexChanged, this, &FrameInspectorTile::rebuild);

    m_pause->setCheckable(true);
    m_pause->setProperty("size", "small");
    m_pause->setToolTip(tr("暂停后表不动，方便细看；继续时把这段时间收到的补上(最多留最近 %1 条)").arg(FrameLog::kCapacity));
    connect(m_pause, &QPushButton::toggled, this, [this](bool paused) {
        m_pause->setText(paused ? tr("继续") : tr("暂停"));
        if (!paused)
            refresh();
    });
    auto *clear = new QPushButton(tr("清空"), this);
    clear->setProperty("size", "small");
    connect(clear, &QPushButton::clicked, this, [this] {
        if (m_log)
            m_lastSequence = m_log->lastSequence();
        m_records.clear();
        m_table->setRowCount(0);
        m_details->clear();
    });

    m_table->setColumnCount(5);
    m_table->setHorizontalHeaderLabels({tr("时间"), tr("类型"), tr("字节"), tr("内容"), tr("值 / 说明")});
    m_table->verticalHeader()->hide();
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setWordWrap(false);
    m_table->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_table->verticalHeader()->setDefaultSectionSize(m_table->fontMetrics().height() + 6);
    QHeaderView *header = m_table->horizontalHeader();
    header->setSectionResizeMode(QHeaderView::Interactive);
    header->setStretchLastSection(true);
    const QFontMetrics metrics(m_table->font());
    // 单元格左右各有内边距(theme.qss 里 QTableView::item 的 padding)，按文字宽度再多留一些
    constexpr int kCellPadding = 28;
    m_table->setColumnWidth(0, metrics.horizontalAdvance(QStringLiteral("00:00:00.000")) + kCellPadding);
    m_table->setColumnWidth(1, metrics.horizontalAdvance(QStringLiteral("JustFloat")) + kCellPadding);
    m_table->setColumnWidth(2, metrics.horizontalAdvance(QStringLiteral("0000")) + kCellPadding);
    m_table->setColumnWidth(3, metrics.horizontalAdvance(QStringLiteral("00 ")) * 16 + kCellPadding);
    connect(m_table, &QTableWidget::itemSelectionChanged, this, &FrameInspectorTile::showDetails);
    m_table->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_table, &QTableWidget::customContextMenuRequested, this, &FrameInspectorTile::showTableMenu);

    m_details->setReadOnly(true);
    m_details->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_details->setPlaceholderText(tr("点上面一行，这里显示它的完整十六进制和每个通道的值"));
    m_details->setLineWrapMode(QPlainTextEdit::NoWrap);

    auto *splitter = new QSplitter(Qt::Vertical, this);
    splitter->addWidget(m_table);
    splitter->addWidget(m_details);
    splitter->setChildrenCollapsible(false);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 1);

    auto *content = new QWidget(this);
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);
    m_toolbar = new QHBoxLayout;
    m_toolbar->addStretch();
    m_toolbar->addWidget(m_filter);
    m_toolbar->addWidget(m_pause);
    m_toolbar->addWidget(clear);
    layout->addLayout(m_toolbar);
    layout->addWidget(splitter, 1);
    setContent(content);
    titleSizeChanged(titleSize());

    // 显示时才启动刷新；隐藏页面保留数据与配置，不重建表格。
    m_timer->setInterval(200);
    connect(m_timer, &QTimer::timeout, this, &FrameInspectorTile::refresh);
}

FrameInspectorTile::~FrameInspectorTile()
{
    if (m_log)
        m_log->release();
}

void FrameInspectorTile::showEvent(QShowEvent *event)
{
    Tile::showEvent(event);
    refresh();
    m_timer->start();
}
void FrameInspectorTile::hideEvent(QHideEvent *event)
{
    m_timer->stop();
    Tile::hideEvent(event);
}

void FrameInspectorTile::titleSizeChanged(const QSize &size)
{
    if (m_toolbar)  // 基类构造时就会调一次，那时还没建好
        // 按钮排在名字右边，不压着名字；右边让出 ✕ 的位置(鼠标移上来时 ✕ 浮在右上角)
        m_toolbar->setContentsMargins(size.width() + 8, 0, 24, 0);
}

bool FrameInspectorTile::accepts(const FrameLog::Record &record) const
{
    switch (Filter(m_filter->currentData().toInt())) {
    case Filter::All:
        return true;
    case Filter::Frames:
        return record.kind == FrameLog::Kind::Frame;
    case Filter::Problems:
        return record.kind == FrameLog::Kind::Discarded || record.kind == FrameLog::Kind::Unknown;
    }
    return true;
}

void FrameInspectorTile::refresh()
{
    if (m_pause->isChecked() || !m_log)
        return;
    const QList<FrameLog::Record> fresh = m_log->since(m_lastSequence);
    if (fresh.isEmpty())
        return;
    m_lastSequence = fresh.last().sequence;

    // 在最下面看着最新的：加完接着滚到最下面；往上翻着看老的：不打扰
    QScrollBar *bar = m_table->verticalScrollBar();
    const bool atBottom = bar->value() >= bar->maximum() - 2;
    m_table->setUpdatesEnabled(false);
    for (const FrameLog::Record &record : fresh) {
        m_records.append(record);
        if (accepts(record))
            addRow(record);
    }
    while (m_records.size() > kMaxRows)
        m_records.removeFirst();
    // 表里只留最近 kMaxRows 行：多的从上面删(删的是最老的)
    const int extra = m_table->rowCount() - kMaxRows;
    for (int i = 0; i < extra; ++i)
        m_table->removeRow(0);
    m_table->setUpdatesEnabled(true);
    if (atBottom)
        m_table->scrollToBottom();
}

void FrameInspectorTile::rebuild()
{
    m_table->setUpdatesEnabled(false);
    m_table->setRowCount(0);
    for (const FrameLog::Record &record : std::as_const(m_records)) {
        if (accepts(record))
            addRow(record);
    }
    m_table->setUpdatesEnabled(true);
    m_table->scrollToBottom();
    m_details->clear();
}

QString FrameInspectorTile::valuesText(const FrameLog::Record &record, bool multiline) const
{
    QStringList parts;
    int meaningful = 0;
    for (float value : record.values)
        if (!std::isnan(value) || record.source == QLatin1String("JustFloat")) ++meaningful;
    for (int i = 0; i < record.values.size(); ++i) {
        if (!multiline && parts.size() >= 4) break;
        // 第 i 个值是设备的第 i 路通道，对应数据中心里的哪个槽见 actualChannelIndex
        QString name = QStringLiteral("CH%1").arg(i);
        QString unit;
        if (i < m_store->actualChannelCount()) {
            const ChannelStore::Channel &channel = m_store->channel(m_store->actualChannelIndex(i));
            name = channel.name;
            unit = channel.unit;
        }
        const float value = record.values.at(i);
        if (std::isnan(value) && record.source != QLatin1String("JustFloat"))
            continue;  // 文本模板这一行没有这个通道
        QString text = QStringLiteral("%1 = %2").arg(name, QString::number(value, 'g', 7));
        if (!unit.isEmpty())
            text += QLatin1Char(' ') + unit;
        parts << text;
    }
    if (!multiline && meaningful > parts.size()) parts << tr("… 共 %1 路").arg(meaningful);
    return parts.join(multiline ? QStringLiteral("\n  ") : QStringLiteral(", "));
}

void FrameInspectorTile::addRow(const FrameLog::Record &record)
{
    const int row = m_table->rowCount();
    m_table->insertRow(row);
    const QString time = QDateTime::fromMSecsSinceEpoch(record.msecs).toString(QStringLiteral("HH:mm:ss.zzz"));
    QString content;
    QString detail;
    switch (record.kind) {
    case FrameLog::Kind::Frame:
        content = hexBytes(record.raw, kPreviewBytes);
        detail = valuesText(record, false);
        break;
    case FrameLog::Kind::Text:
    case FrameLog::Kind::Info:
        content = hexBytes(record.raw, kPreviewBytes);
        detail = record.note;
        break;
    case FrameLog::Kind::Discarded:
        content = hexBytes(record.raw, kPreviewBytes);
        detail = record.note.isEmpty() ? tr("丢掉了") : record.note;
        break;
    case FrameLog::Kind::Unknown:
        content = hexBytes(record.raw, kPreviewBytes);
        detail = tr("无法识别的字节，已跳过");
        break;
    }
    const QStringList cells = {time, record.source, QString::number(record.length), content, detail};
    for (int column = 0; column < cells.size(); ++column) {
        auto *item = new QTableWidgetItem(cells.at(column));
        if (column == 0)
            item->setData(Qt::UserRole, record.sequence);  // 点了这一行，按它找回记录
        if (column == 1 || (column == 4 && record.kind != FrameLog::Kind::Frame))
            item->setForeground(Theme::color(kindColorName(record.kind)));
        m_table->setItem(row, column, item);
    }
}

const FrameLog::Record *FrameInspectorTile::recordForRow(int row) const
{
    const QTableWidgetItem *first = m_table->item(row, 0);
    if (!first)
        return nullptr;
    const qint64 sequence = first->data(Qt::UserRole).toLongLong();
    for (const FrameLog::Record &record : m_records) {
        if (record.sequence == sequence)
            return &record;
    }
    return nullptr;
}

void FrameInspectorTile::showDetails()
{
    const QList<QTableWidgetItem *> selected = m_table->selectedItems();
    if (selected.isEmpty())
        return;
    const FrameLog::Record *record = recordForRow(selected.first()->row());
    if (!record)
        return;
    QStringList lines;
    lines << tr("%1  %2  %3 字节")
                 .arg(QDateTime::fromMSecsSinceEpoch(record->msecs).toString(QStringLiteral("HH:mm:ss.zzz")),
                      record->source)
                 .arg(record->length);
    lines << hexDump(record->raw);
    if (record->raw.size() < record->length)
        lines << tr("…只留了开头 %1 字节").arg(record->raw.size());
    if (record->kind == FrameLog::Kind::Frame)
        lines << tr("值：") + QStringLiteral("\n  ") + valuesText(*record, true);
    else if (!record->note.isEmpty())
        lines << record->note;
    m_details->setPlainText(lines.join(QLatin1Char('\n')));
}

void FrameInspectorTile::showTableMenu(const QPoint &pos)
{
    const QTableWidgetItem *item = m_table->itemAt(pos);
    const FrameLog::Record *record = item ? recordForRow(item->row()) : nullptr;
    if (!record || record->raw.isEmpty())
        return;
    const QString hex = QString::fromLatin1(record->raw.toHex(' ')).toUpper();
    auto *menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    QAction *checksum = menu->addAction(tr("计算校验"));
    checksum->setToolTip(tr("在校验计算器中计算这一帧原始字节的校验值"));
    connect(checksum, &QAction::triggered, this, [this, hex] { emit checksumDataRequested(hex); });
    menu->popup(m_table->viewport()->mapToGlobal(pos));
}

// 保存：{"filter": 0}。表里的内容不存
QJsonObject FrameInspectorTile::saveSettings() const
{
    return {{"filter", m_filter->currentData().toInt()}};
}

void FrameInspectorTile::loadSettings(const QJsonObject &settings)
{
    m_filter->setCurrentIndex(qMax(0, m_filter->findData(settings.value("filter").toInt(0))));
}
