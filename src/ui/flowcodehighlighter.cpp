#include "ui/flowcodehighlighter.h"

#include <QSet>

#include "ui/theme.h"

namespace {

// 代码视图里所有的关键字(语句、选项、比较方式)：跟 FlowCode 的写法一致
const QSet<QString> &keywords()
{
    static const QSet<QString> words = {
        QStringLiteral("flow"),      QStringLiteral("local"),       QStringLiteral("if"),
        QStringLiteral("else"),      QStringLiteral("while"),       QStringLiteral("repeat"),
        QStringLiteral("until"),     QStringLiteral("max"),         QStringLiteral("break"),
        QStringLiteral("continue"),  QStringLiteral("return"),      QStringLiteral("call"),
        QStringLiteral("goto"),      QStringLiteral("send"),        QStringLiteral("wait"),
        QStringLiteral("delay"),     QStringLiteral("log"),         QStringLiteral("notify"),
        QStringLiteral("sound"),     QStringLiteral("transfer"),    QStringLiteral("record"),
        QStringLiteral("run"),       QStringLiteral("http"),        QStringLiteral("script"),
        QStringLiteral("channel_send"), QStringLiteral("calc"),     QStringLiteral("var"),
        QStringLiteral("cmd"),       QStringLiteral("hex"),         QStringLiteral("text"),
        QStringLiteral("bytes"),     QStringLiteral("timeout"),     QStringLiteral("retries"),
        QStringLiteral("resend"),    QStringLiteral("on_timeout"),  QStringLiteral("on_fail"),
        QStringLiteral("ok"),        QStringLiteral("fail"),        QStringLiteral("success"),
        QStringLiteral("true"),      QStringLiteral("false"),       QStringLiteral("value"),
        QStringLiteral("with"),      QStringLiteral("tag"),         QStringLiteral("name"),
        QStringLiteral("protocol"),  QStringLiteral("profile"),     QStringLiteral("level"),
        QStringLiteral("ending"),    QStringLiteral("duration"),    QStringLiteral("headers"),
        QStringLiteral("body"),      QStringLiteral("no_time"),     QStringLiteral("nocase"),
        QStringLiteral("number"),    QStringLiteral("exists"),      QStringLiteral("not_exists"),
        QStringLiteral("contains"),  QStringLiteral("not_contains"), QStringLiteral("matches"),
        QStringLiteral("after"),     QStringLiteral("split"),       QStringLiteral("fixed"),
        QStringLiteral("regex"),     QStringLiteral("json"),        QStringLiteral("channel"),
        QStringLiteral("delim"),     QStringLiteral("extract"),
    };
    return words;
}

bool isIdentifierStart(QChar c) { return c.isLetter() || c == QLatin1Char('_'); }
bool isIdentifierPart(QChar c) { return c.isLetterOrNumber() || c == QLatin1Char('_'); }

} // namespace

QList<FlowCodeHighlighter::Span> FlowCodeHighlighter::classify(const QString &line)
{
    QList<Span> spans;
    const int n = int(line.size());
    auto add = [&](int start, int length, Kind kind) {
        if (length > 0)
            spans.append({start, length, kind});
    };
    // 文本 "…"：里面的 ${变量} 单独标成变量色。返回结束位置(右引号之后)
    auto scanString = [&](int i) {
        const int start = i++;
        int segment = start;
        while (i < n && line.at(i) != QLatin1Char('"')) {
            if (line.at(i) == QLatin1Char('\\') && i + 1 < n) {
                i += 2;
                continue;
            }
            if (line.at(i) == QLatin1Char('$') && i + 1 < n && line.at(i + 1) == QLatin1Char('{')) {
                const int close = int(line.indexOf(QLatin1Char('}'), i));
                if (close > i) {
                    add(segment, i - segment, Kind::String);
                    add(i, close - i + 1, Kind::Variable);
                    i = close + 1;
                    segment = i;
                    continue;
                }
            }
            ++i;
        }
        if (i < n) ++i;  // 右引号
        add(segment, i - segment, Kind::String);
        return i;
    };

    bool flowHeader = false;   // flow 名称 "说明" (参数…)：括号里的是参数
    int parenDepth = 0;
    QString previousWord;      // 上一个关键字(local 后面的名字是变量，flow / call / goto 后面的是名称)
    int i = 0;
    while (i < n) {
        const QChar c = line.at(i);
        if (c.isSpace()) {
            ++i;
            continue;
        }
        if (c == QLatin1Char('/') && i + 1 < n && line.at(i + 1) == QLatin1Char('/')) {
            add(i, n - i, Kind::Comment);
            break;
        }
        if (c == QLatin1Char('"')) {
            i = scanString(i);
            previousWord.clear();
            continue;
        }
        if (c == QLatin1Char('@')) {  // @步骤名 或 @"带空格的步骤名"
            int end = i + 1;
            if (end < n && line.at(end) == QLatin1Char('"')) {
                ++end;
                while (end < n && line.at(end) != QLatin1Char('"'))
                    end += line.at(end) == QLatin1Char('\\') ? 2 : 1;
                end = qMin(n, end + 1);
            } else {
                while (end < n && isIdentifierPart(line.at(end)))
                    ++end;
            }
            add(i, end - i, Kind::Label);
            i = end;
            continue;
        }
        if (c.isDigit()) {  // 数字，可以带小数和单位(1000ms、1.5s)
            int end = i;
            while (end < n && (line.at(end).isDigit() || line.at(end) == QLatin1Char('.')))
                ++end;
            while (end < n && line.at(end).isLetter())
                ++end;
            add(i, end - i, Kind::Number);
            i = end;
            previousWord.clear();
            continue;
        }
        if (isIdentifierStart(c)) {
            int end = i;
            while (end < n && isIdentifierPart(line.at(end)))
                ++end;
            const QString word = line.mid(i, end - i);
            int next = end;
            while (next < n && line.at(next).isSpace())
                ++next;
            const QChar after = next < n ? line.at(next) : QChar();
            // expr(…)：括号里整段是 JavaScript 表达式(里面的文本也算表达式，括号可以嵌套)
            if (word == QLatin1String("expr") && after == QLatin1Char('(')) {
                add(i, end - i, Kind::Keyword);
                int depth = 0;
                int j = next;
                QChar quote;
                for (; j < n; ++j) {
                    const QChar ch = line.at(j);
                    if (!quote.isNull()) {
                        if (ch == QLatin1Char('\\')) ++j;
                        else if (ch == quote) quote = QChar();
                        continue;
                    }
                    if (ch == QLatin1Char('"') || ch == QLatin1Char('\'')) quote = ch;
                    else if (ch == QLatin1Char('(')) ++depth;
                    else if (ch == QLatin1Char(')') && --depth == 0) break;
                }
                add(next + 1, qMin(j, n) - next - 1, Kind::Expression);
                i = qMin(n, j + 1);
                previousWord.clear();
                continue;
            }
            const bool assignment = after == QLatin1Char('=') && (next + 1 >= n || line.at(next + 1) != QLatin1Char('='));
            Kind kind = Kind::Keyword;
            bool colored = true;
            if (previousWord == QLatin1String("local") || assignment || (flowHeader && parenDepth > 0))
                kind = Kind::Variable;  // 声明的局部变量、赋值的左边、参数、调用时传的参数名
            else if (previousWord == QLatin1String("flow") || previousWord == QLatin1String("call")
                     || previousWord == QLatin1String("goto"))
                kind = Kind::Label;     // 流程名、跳转目标
            else if (!keywords().contains(word))
                colored = false;        // 其他名字(不认识的写法)用默认颜色
            if (colored)
                add(i, end - i, kind);
            if (word == QLatin1String("flow") && spans.size() == 1)
                flowHeader = true;
            previousWord = colored && kind == Kind::Keyword ? word : QString();
            i = end;
            continue;
        }
        if (c == QLatin1Char('(')) ++parenDepth;
        else if (c == QLatin1Char(')')) parenDepth = qMax(0, parenDepth - 1);
        previousWord.clear();
        ++i;
    }
    return spans;
}

QString FlowCodeHighlighter::colorKey(Kind kind)
{
    switch (kind) {
    case Kind::Keyword: return QStringLiteral("codeKeyword");
    case Kind::String: return QStringLiteral("codeString");
    case Kind::Number: return QStringLiteral("codeNumber");
    case Kind::Variable: return QStringLiteral("codeVariable");
    case Kind::Expression: return QStringLiteral("codeExpression");
    case Kind::Label: return QStringLiteral("codeLabel");
    case Kind::Comment: return QStringLiteral("codeComment");
    }
    return {};
}

FlowCodeHighlighter::FlowCodeHighlighter(QTextDocument *document)
    : QSyntaxHighlighter(document)
{
    connect(Theme::notifier(), &Theme::Notifier::changed, this, &QSyntaxHighlighter::rehighlight);
}

void FlowCodeHighlighter::highlightBlock(const QString &text)
{
    for (const Span &span : classify(text)) {
        QTextCharFormat format;
        format.setForeground(Theme::color(colorKey(span.kind)));
        if (span.kind == Kind::Comment)
            format.setFontItalic(true);
        setFormat(span.start, span.length, format);
    }
}
