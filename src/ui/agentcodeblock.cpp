#include "ui/agentcodeblock.h"
#include "ui/theme.h"

#include <QApplication>
#include <QClipboard>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSyntaxHighlighter>
#include <QTextEdit>
#include <QTimer>
#include <QWheelEvent>

namespace {
constexpr int previewLines = 18;

QString languageTitle(const QString &language)
{
    static const QHash<QString, QString> names{
        {"c", "C"}, {"cpp", "C++"}, {"c++", "C++"}, {"csharp", "C#"}, {"cs", "C#"},
        {"py", "Python"}, {"python", "Python"}, {"js", "JavaScript"}, {"javascript", "JavaScript"},
        {"ts", "TypeScript"}, {"typescript", "TypeScript"}, {"java", "Java"}, {"json", "JSON"},
        {"bash", "Bash"}, {"sh", "Shell"}, {"shell", "Shell"}, {"flow", "Flow"}, {"rust", "Rust"},
    };
    const auto key = language.toLower();
    if (key.isEmpty() || key == "text" || key == "plaintext" || key == "txt")
        return QObject::tr("纯文本");
    return names.value(key, language);
}

// 单次扫描一行，字符串里的注释符号不影响后续高亮。跨行注释通过块状态传递。
class CodeColors final : public QSyntaxHighlighter
{
public:
    CodeColors(QTextDocument *doc, const QString &lang) : QSyntaxHighlighter(doc)
    {
        const bool hash = lang == "Python" || lang == "Shell" || lang == "Bash" || lang == "Flow";
        const QString comment = hash ? QStringLiteral("#.*") : QStringLiteral(R"(//.*|/\*)");
        pattern = QRegularExpression(QStringLiteral(
            R"re((?<comment>%1)|(?<string>"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|`[^`]*`)|)re"
            R"re((?<number>\b(?:0[xX][\da-fA-F]+|\d+(?:\.\d+)?(?:[eE][+-]?\d+)?)[uUlLfF]*\b)|)re"
            R"re((?<keyword>#\w+|\b(?:u?int(?:8|16|32|64)_t|size_t|int|char|bool|float|double|void|long|short|unsigned|signed|const|static|extern|struct|typedef|enum|class|public|private|new|auto|namespace|using|template|if|else|elif|for|while|do|switch|case|break|continue|return|try|catch|throw|true|false|null|True|False|None|def|import|from|as|in|and|or|not|let|var|function|async|await|export|fn|mut|flow|wait|send|log)\b)|)re"
            R"re((?<call>\b[a-zA-Z_]\w*(?=\s*\()))re").arg(comment));
    }

protected:
    void highlightBlock(const QString &text) override
    {
        setCurrentBlockState(0);
        int pos = 0;
        bool inside = previousBlockState() == 1;
        while (pos < text.size() || inside) {
            if (inside) {
                const int end = text.indexOf("*/", pos);
                setFormat(pos, end < 0 ? text.size() - pos : end + 2 - pos, Theme::color("mutedText"));
                if (end < 0) {
                    setCurrentBlockState(1);
                    return;
                }
                pos = end + 2;
                inside = false;
                continue;
            }
            const auto m = pattern.match(text, pos);
            if (!m.hasMatch())
                break;
            pos = m.capturedEnd();
            if (m.capturedView() == u"/*")
                inside = true;
            const QString key = m.hasCaptured(u"comment") ? "mutedText" : m.hasCaptured(u"string") ? "codeString"
                              : m.hasCaptured(u"number") ? "codeNumber" : m.hasCaptured(u"keyword") ? "codeKeyword"
                              : "codeExpression";
            setFormat(m.capturedStart(), m.capturedLength(), Theme::color(key));
        }
    }

private:
    QRegularExpression pattern;
};

class CodeView final : public QTextEdit
{
public:
    CodeView(const QString &title, QWidget *parent) : QTextEdit(parent)
    {
        setObjectName("aiCodeView");
        setReadOnly(true);
        setAcceptDrops(false);
        setLineWrapMode(NoWrap);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        setTabStopDistance(fontMetrics().horizontalAdvance(' ') * 4);
        document()->setDocumentMargin(0);
        if (title != tr("纯文本"))
            colors = new CodeColors(document(), title);
        connect(horizontalScrollBar(), &QScrollBar::rangeChanged, this, [this] { fit(); });
    }

    void display(const QString &text)
    {
        setPlainText(text);
        horizontalScrollBar()->setValue(0);
        fit();
    }

protected:
    void changeEvent(QEvent *event) override
    {
        QTextEdit::changeEvent(event);
        if (event->type() == QEvent::StyleChange || event->type() == QEvent::FontChange) {
            if (colors)
                colors->rehighlight();
            fit();
        }
    }

    void wheelEvent(QWheelEvent *event) override
    {
        if (event->angleDelta().x() || event->pixelDelta().x())
            QTextEdit::wheelEvent(event);
        else
            event->ignore();
    }

private:
    void fit()
    {
        const auto *bar = horizontalScrollBar();
        setFixedHeight(qCeil(document()->size().height()) + (bar->maximum() ? bar->sizeHint().height() : 0) + 2);
    }
    CodeColors *colors = nullptr;
};
} // namespace

QWidget *agentCodeBlock(const QString &language, const QString &code, QWidget *parent)
{
    auto *card = new QFrame(parent);
    card->setObjectName("aiCodeCard");
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(1, 1, 1, 1);
    layout->setSpacing(0);
    auto *header = new QFrame(card);
    header->setObjectName("aiCodeHeader");
    auto *row = new QHBoxLayout(header);
    row->setContentsMargins(11, 3, 6, 3);
    const QString title = languageTitle(language);
    auto *label = new QLabel(title, header);
    label->setTextFormat(Qt::PlainText);
    label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    label->setObjectName("aiCodeLanguage");
    row->addWidget(label, 1);
    auto *copy = new QPushButton(QObject::tr("复制代码"), header);
    copy->setObjectName("aiCopyCode");
    Theme::attachButtonIcon(copy, "copy", "mutedText", 14, "text");
    copy->setProperty("role", "aiGhost");
    copy->setToolTip(QObject::tr("复制代码"));
    QObject::connect(copy, &QPushButton::clicked, card, [copy, code] {
        QApplication::clipboard()->setText(code);
        copy->setText(QObject::tr("已复制"));
        QTimer::singleShot(1500, copy, [copy] { copy->setText(QObject::tr("复制代码")); });
    });
    row->addWidget(copy);
    layout->addWidget(header);
    auto *inner = new QVBoxLayout;
    inner->setContentsMargins(11, 10, 11, 9);
    auto *view = new CodeView(title, card);
    inner->addWidget(view);
    layout->addLayout(inner);
    const int lines = code.count('\n') + 1;
    if (lines > previewLines + 4) {
        auto *toggle = new QPushButton(card);
        toggle->setObjectName("aiExpandCode");
        toggle->setProperty("role", "aiGhost");
        toggle->setCheckable(true);
        const auto update = [=](bool expanded) {
            view->display(expanded ? code : code.section('\n', 0, previewLines - 1));
            toggle->setText(expanded ? QObject::tr("收起代码") : QObject::tr("展开剩余 %1 行").arg(lines - previewLines));
        };
        QObject::connect(toggle, &QPushButton::toggled, card, update);
        layout->addWidget(toggle);
        update(false);
    } else {
        view->display(code);
    }
    return card;
}
