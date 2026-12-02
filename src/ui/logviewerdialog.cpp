#include "ui/logviewerdialog.h"

#include <QCheckBox>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSplitter>
#include <QSyntaxHighlighter>
#include <QTextDocument>
#include <QTimer>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

#include "ui/logsettings.h"
#include "ui/theme.h"

namespace {

constexpr qint64 kMaxShownBytes = 4LL * 1024 * 1024;  // 只显示最后 4 MB，再大打开太慢
constexpr int kPathRole = Qt::UserRole + 1;

// 日志着色：跟命令行同一套配色(配色表里的名字)，换夜间 / 白天跟着变
class LogHighlighter : public QSyntaxHighlighter
{
public:
    using QSyntaxHighlighter::QSyntaxHighlighter;

protected:
    void highlightBlock(const QString &line) override
    {
        // 行首的日期时间「2026-11-10 12:00:00.123」灰色
        static const QRegularExpression stamp(QStringLiteral("^\\d{4}-\\d{2}-\\d{2} \\d{2}:\\d{2}:\\d{2}\\.\\d{3}"));
        const QRegularExpressionMatch time = stamp.match(line);
        const int after = time.hasMatch() ? time.capturedEnd() : 0;
        if (time.hasMatch())
            setFormat(0, after, color(QStringLiteral("consoleTime")));
        const QStringView rest = QStringView(line).mid(after).trimmed();

        // 整行的颜色：自动化日志、提示、运行日志的警告 / 出错、报告的成功 / 失败
        QString whole;
        if (rest.startsWith(u'⚙'))
            whole = QStringLiteral("automationLog");
        else if (rest.startsWith(u'•'))
            whole = QStringLiteral("infoLog");
        else if (rest.startsWith(u"[警告]"))
            whole = QStringLiteral("warning");
        else if (rest.startsWith(u"[错误]") || rest.startsWith(u"[严重]"))
            whole = QStringLiteral("danger");
        else if (line.startsWith(QStringLiteral("结果：成功")))
            whole = QStringLiteral("success");
        else if (line.startsWith(QStringLiteral("结果：")))
            whole = QStringLiteral("danger");
        if (!whole.isEmpty()) {
            setFormat(after, int(line.size()) - after, color(whole));
            return;
        }
        // 收发：只给箭头上色，文字是普通颜色(跟命令行一样)
        if (rest.startsWith(u'←'))
            setFormat(int(line.indexOf(QChar(0x2190), after)), 1, color(QStringLiteral("consoleReceived")));
        else if (rest.startsWith(u'→'))
            setFormat(int(line.indexOf(QChar(0x2192), after)), 1, color(QStringLiteral("consoleSent")));
    }

private:
    static QTextCharFormat color(const QString &key)
    {
        QTextCharFormat format;
        format.setForeground(Theme::color(key));
        return format;
    }
};

// 一类日志的所有文件，最新的在前(按文件名倒序：文件名以日期开头或者带日期)
QStringList filesIn(const QString &folder, const QString &pattern)
{
    QStringList files;
    QDirIterator it(folder, {pattern}, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext())
        files.append(it.next());
    std::sort(files.begin(), files.end(), [](const QString &a, const QString &b) {
        return QFileInfo(a).fileName() > QFileInfo(b).fileName();
    });
    return files;
}

QString sizeText(qint64 bytes)
{
    if (bytes < 1024)
        return QObject::tr("%1 字节").arg(bytes);
    if (bytes < 1024 * 1024)
        return QObject::tr("%1 KB").arg(QString::number(bytes / 1024.0, 'f', 1));
    return QObject::tr("%1 MB").arg(QString::number(bytes / 1024.0 / 1024.0, 'f', 1));
}

QPointer<LogViewerDialog> g_open;

}  // namespace

void LogViewerDialog::open(QWidget *parent, Kind kind)
{
    if (!g_open) {
        g_open = new LogViewerDialog(parent ? parent->window() : nullptr);
        g_open->setAttribute(Qt::WA_DeleteOnClose);
    }
    g_open->rebuildList(kind);
    g_open->show();
    g_open->raise();
    g_open->activateWindow();
}

LogViewerDialog::LogViewerDialog(QWidget *parent)
    : QDialog(parent)
    , m_list(new QTreeWidget(this))
    , m_text(new QPlainTextEdit(this))
    , m_search(new QLineEdit(this))
    , m_autoRefresh(new QCheckBox(tr("自动刷新"), this))
    , m_info(new QLabel(this))
    , m_timer(new QTimer(this))
{
    setWindowTitle(tr("日志"));
    resize(1100, 700);

    m_list->setObjectName(QStringLiteral("logFileList"));
    m_list->setHeaderHidden(true);
    m_list->setRootIsDecorated(true);
    m_list->setMinimumWidth(240);
    m_list->setIndentation(14);
    connect(m_list, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *item) {
        if (item && !item->data(0, kPathRole).toString().isEmpty())
            showFile(item->data(0, kPathRole).toString());
    });

    m_text->setReadOnly(true);
    m_text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_text->setLineWrapMode(QPlainTextEdit::NoWrap);  // 一行一条，不折行，左右滚着看
    new LogHighlighter(m_text->document());
    // 换夜间 / 白天：重新着色
    connect(Theme::notifier(), &Theme::Notifier::changed, this, [this] { reload(true); });

    m_search->setPlaceholderText(tr("搜索(回车找下一个，Shift+回车找上一个)"));
    m_search->setClearButtonEnabled(true);
    m_search->installEventFilter(this);
    connect(m_search, &QLineEdit::returnPressed, this, [this] { find(false); });

    auto *refresh = new QPushButton(tr("刷新"), this);
    connect(refresh, &QPushButton::clicked, this, [this] {
        rebuildList(m_kind);  // 重新列文件(可能有了新的)，选中的还是原来那个
        reload(true);
    });
    m_autoRefresh->setToolTip(tr("每秒看一次文件有没有变，变了就重新读，滚到最下面(盯着正在写的日志)"));
    m_timer->setInterval(1000);
    connect(m_autoRefresh, &QCheckBox::toggled, this, [this](bool on) {
        if (on) {
            m_timer->start();
            reload(false);
        } else {
            m_timer->stop();
        }
    });
    connect(m_timer, &QTimer::timeout, this, [this] {
        if (QFileInfo(m_path).size() != m_shownSize)
            reload(false);
    });
    auto *reveal = new QPushButton(tr("在文件夹中显示"), this);
    connect(reveal, &QPushButton::clicked, this, [this] {
        const QString folder = m_path.isEmpty() ? LogSettings::folder() : QFileInfo(m_path).absolutePath();
        QDir().mkpath(folder);
        QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
    });

    m_info->setProperty("role", "note");
    m_info->setTextInteractionFlags(Qt::TextSelectableByMouse);

    auto *tools = new QHBoxLayout;
    tools->addWidget(m_search, 1);
    tools->addWidget(refresh);
    tools->addWidget(m_autoRefresh);
    tools->addWidget(reveal);
    auto *right = new QWidget(this);
    auto *rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->addLayout(tools);
    rightLayout->addWidget(m_text, 1);
    rightLayout->addWidget(m_info);

    auto *splitter = new QSplitter(this);
    splitter->addWidget(m_list);
    splitter->addWidget(right);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({300, 800});
    auto *layout = new QVBoxLayout(this);
    layout->addWidget(splitter);
}

void LogViewerDialog::rebuildList(Kind select)
{
    // 换了要看的那一类(比如从「设置」打开过、又从「自动化」打开)：选那一类最新的
    const QString keep = select == m_kind ? m_path : QString();
    m_kind = select;
    const QSignalBlocker blocker(m_list);
    m_list->clear();
    struct Group
    {
        Kind kind;
        QString title;
        QString folder;
        QString pattern;
    };
    const QList<Group> groups = {
        {Kind::Traffic, tr("收发记录"), LogSettings::trafficFolder(), QStringLiteral("*.log")},
        {Kind::FlowReports, tr("流程报告"), LogSettings::flowReportFolder(), QStringLiteral("*.txt")},
        {Kind::AppLog, tr("运行日志"), LogSettings::appLogFolder(), QStringLiteral("*.log")},
    };
    QTreeWidgetItem *toSelect = nullptr;
    for (const Group &group : groups) {
        const QStringList files = filesIn(group.folder, group.pattern);
        auto *top = new QTreeWidgetItem(m_list, {files.isEmpty() ? tr("%1(暂无)").arg(group.title)
                                                                 : tr("%1(%2)").arg(group.title).arg(files.size())});
        top->setFlags(Qt::ItemIsEnabled);
        for (const QString &path : files) {
            const QFileInfo info(path);
            auto *item = new QTreeWidgetItem(top, {info.completeBaseName()});
            item->setData(0, kPathRole, path);
            item->setToolTip(0, tr("%1\n%2 · %3").arg(path, sizeText(info.size()),
                                                      info.lastModified().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))));
            if (path == keep || (!toSelect && keep.isEmpty() && group.kind == select))
                toSelect = item;
        }
        // 刚打开时只展开要看的那一类；刷新时保持原来的展开
        top->setExpanded(group.kind == select || (toSelect && toSelect->parent() == top));
    }
    if (!toSelect) {  // 原来看的没了：选要看的那一类里最新的
        for (int i = 0; i < m_list->topLevelItemCount(); ++i) {
            if (groups.at(i).kind == select && m_list->topLevelItem(i)->childCount() > 0)
                toSelect = m_list->topLevelItem(i)->child(0);
        }
    }
    if (toSelect) {
        m_list->setCurrentItem(toSelect);
        if (toSelect->data(0, kPathRole).toString() != m_path)
            showFile(toSelect->data(0, kPathRole).toString());
    } else {
        m_path.clear();
        m_shownSize = -1;
        m_text->setPlainText(tr("此类别暂无日志。\n\n收发记录需在「设置」→「日志」中勾选「把收发记录存成文件」后才会记录；"
                                "流程报告在流程运行结束时保存；运行日志始终记录。"));
        m_info->setText(LogSettings::folder());
    }
}

void LogViewerDialog::showFile(const QString &path)
{
    m_path = path;
    m_shownSize = -1;
    reload(false);
}

void LogViewerDialog::reload(bool keepPosition)
{
    if (m_path.isEmpty())
        return;
    QFile file(m_path);
    if (!file.open(QIODevice::ReadOnly)) {
        m_text->setPlainText(tr("打不开 %1：%2").arg(m_path, file.errorString()));
        return;
    }
    const qint64 size = file.size();
    QByteArray bytes;
    QString note;
    if (size > kMaxShownBytes) {
        file.seek(size - kMaxShownBytes);
        bytes = file.readAll();
        bytes = bytes.mid(bytes.indexOf('\n') + 1);  // 从一整行开始
        note = tr("(文件大小 %1，仅显示最后 4 MB；查看完整内容请单击「在文件夹中显示」并用其他软件打开)\n").arg(sizeText(size));
    } else {
        bytes = file.readAll();
    }
    QScrollBar *bar = m_text->verticalScrollBar();
    const bool atBottom = bar->value() >= bar->maximum() - 2;
    const int oldValue = bar->value();
    m_text->setPlainText(note + QString::fromUtf8(bytes));
    m_shownSize = size;
    // 自动刷新、刚打开：滚到最下面(最新的)；手动刷新：停在原来看的地方(原来就在最下面的话还在最下面)
    if (!keepPosition || atBottom)
        bar->setValue(bar->maximum());
    else
        bar->setValue(oldValue);
    m_info->setText(tr("%1 · %2").arg(QDir::toNativeSeparators(m_path), sizeText(size)));
}

void LogViewerDialog::find(bool backward)
{
    const QString text = m_search->text();
    if (text.isEmpty())
        return;
    const QTextDocument::FindFlags flags = backward ? QTextDocument::FindBackward : QTextDocument::FindFlags();
    if (m_text->find(text, flags))
        return;
    // 到头了：从另一头接着找
    QTextCursor cursor = m_text->textCursor();
    cursor.movePosition(backward ? QTextCursor::End : QTextCursor::Start);
    m_text->setTextCursor(cursor);
    if (!m_text->find(text, flags))
        m_info->setText(tr("没找到「%1」").arg(text));
}

bool LogViewerDialog::eventFilter(QObject *watched, QEvent *event)
{
    // 搜索框里 Shift+回车：找上一个
    if (watched == m_search && event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) && (key->modifiers() & Qt::ShiftModifier)) {
            find(true);
            return true;
        }
    }
    return QDialog::eventFilter(watched, event);
}
