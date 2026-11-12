#include "ui/focuslogview.h"
#include "ui/backgroundlog.h"
#include "ui/theme.h"
#include "ui/screenstyle.h"
#include <QPlainTextEdit>
#include <QLineEdit>
#include <QComboBox>
#include <QCheckBox>
#include <QPushButton>
#include <QLabel>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextCursor>
#include <QStyle>
#include <QSignalBlocker>

FocusLogView::FocusLogView(BackgroundLog *log, QWidget *parent)
    : QWidget(parent), m_log(log)
{
    setObjectName(QStringLiteral("focusLogView"));
    m_search = new QLineEdit(this);
    m_search->setObjectName(QStringLiteral("focusLogSearch"));
    m_search->setPlaceholderText(tr("筛选日志关键词"));
    m_search->setClearButtonEnabled(true);
    m_source = new QComboBox(this);
    m_source->setObjectName(QStringLiteral("focusLogSource"));
    for (const auto &source : Theme::logSources()) m_source->addItem(source.second, source.first);
    m_source->setCurrentIndex(m_source->findData(Theme::settings().logSource()));
    m_source->setToolTip(tr("与外观中的背景日志来源同步，修改后自动保存"));
    m_follow = new QCheckBox(tr("跟随最新"), this);
    m_follow->setObjectName(QStringLiteral("focusLogFollow"));
    m_follow->setChecked(true);
    auto *latest = new QPushButton(tr("回到最新"), this);
    latest->setObjectName(QStringLiteral("focusLogLatest"));
    auto *tools = new QHBoxLayout;
    tools->addWidget(m_search, 1);
    tools->addWidget(m_source);
    tools->addWidget(m_follow);
    tools->addWidget(latest);
    m_text = new QPlainTextEdit(this);
    m_text->setObjectName(QStringLiteral("focusLogText"));
    m_text->setReadOnly(true);
    m_text->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_text->setPlaceholderText(tr("暂无匹配日志"));
    m_text->setFont(ScreenStyle::font(13));
    m_text->viewport()->setAutoFillBackground(false);
    m_count = new QLabel(this);
    m_count->setProperty("role", "hint");
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->addLayout(tools);
    layout->addWidget(m_text, 1);
    layout->addWidget(m_count);
    connect(m_log, &BackgroundLog::changed, this, [this] { if (isVisible()) refresh(); });
    connect(m_search, &QLineEdit::textChanged, this, [this] { refresh(); });
    connect(m_source, &QComboBox::currentIndexChanged, this, [this] {
        auto settings = Theme::settings();
        settings.backgroundLogSource = m_source->currentData().toString();
        settings.backgroundLogAll = settings.backgroundLogSource == QLatin1String("all");
        Theme::setSettings(settings);
    });
    connect(Theme::notifier(), &Theme::Notifier::changed, this, &FocusLogView::refresh);
    connect(m_follow, &QCheckBox::toggled, this, [this](bool on) {
        if (on) m_text->verticalScrollBar()->setValue(m_text->verticalScrollBar()->maximum());
    });
    connect(latest, &QPushButton::clicked, this, [this] {
        m_follow->setChecked(true);
        m_text->verticalScrollBar()->setValue(m_text->verticalScrollBar()->maximum());
    });
    connect(m_text->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
        if (!m_updating) m_follow->setChecked(value == m_text->verticalScrollBar()->maximum());
    });
}

void FocusLogView::refresh()
{
    const auto settings = Theme::settings();
    const QString logStyle = settings.backgroundLogHacker ? QStringLiteral("hacker") : QStringLiteral("plain");
    if (m_text->property("logStyle").toString() != logStyle) {
        m_text->setProperty("logStyle", logStyle);
        m_text->style()->unpolish(m_text);
        m_text->style()->polish(m_text);
    }
    const QString source = settings.logSource();
    { const QSignalBlocker block(m_source); m_source->setCurrentIndex(m_source->findData(source)); }
    const auto records = m_log->records();
    QStringList lines;
    QVector<quint64> ids;
    const QString query = m_search->text().trimmed();
    for (const auto &record : records) {
        if (!BackgroundLog::sourceMatches(record.marker, source, settings.backgroundLogDetailed)) continue;
        const QString line = BackgroundLog::formatRecord(record, settings.backgroundLogDetailed, settings.backgroundLogHacker);
        if (!query.isEmpty() && !line.contains(query, Qt::CaseInsensitive)) continue;
        lines.append(line);
        ids.append(record.id);
    }
    m_count->setText(tr("匹配 %1 / 缓存 %2 条 · 保留最近 400 条 · 可选中文字复制").arg(lines.size()).arg(records.size()));
    const QString text = lines.join(QLatin1Char('\n'));
    if (m_text->toPlainText() == text) return;
    auto *bar = m_text->verticalScrollBar();
    const bool follow = m_follow->isChecked();
    const quint64 anchor = m_ids.value(bar->value(), 0);
    const int horizontal = m_text->horizontalScrollBar()->value();
    const auto cursor = m_text->textCursor();
    auto cursorPoint = [&](int position) {
        QTextCursor c(m_text->document()); c.setPosition(position);
        return qMakePair(m_ids.value(c.blockNumber(), 0), c.positionInBlock());
    };
    const auto selectionStart = cursorPoint(cursor.anchor());
    const auto selectionEnd = cursorPoint(cursor.position());
    m_updating = true;
    m_text->setPlainText(text);
    auto restorePoint = [&](const QPair<quint64, int> &point) {
        const int row = int(ids.indexOf(point.first));
        if (row < 0) return -1;
        const auto block = m_text->document()->findBlockByNumber(row);
        return block.position() + qMin(point.second, block.length() - 1);
    };
    const int start = restorePoint(selectionStart), end = restorePoint(selectionEnd);
    if (start >= 0 && end >= 0) {
        QTextCursor restored(m_text->document());
        restored.setPosition(start); restored.setPosition(end, QTextCursor::KeepAnchor);
        m_text->setTextCursor(restored);
    }
    bar->setValue(follow ? bar->maximum() : qMax(0, int(ids.indexOf(anchor))));
    m_text->horizontalScrollBar()->setValue(horizontal);
    m_ids = ids;
    m_updating = false;
}
