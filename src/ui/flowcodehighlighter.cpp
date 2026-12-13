#include "ui/flowcodehighlighter.h"

#include <QSet>

#include "ui/theme.h"

namespace {

// 代码视图里所有的关键字(语句、选项、比较方式)：跟 FlowCode 的写法一致
const QSet<QString> &keywords()
{
    static const QSet<QString> words = {
        QStringLiteral("flow"),      QStringLiteral("local"),       QStringLiteral("cleanup"),       QStringLiteral("if"),
        QStringLiteral("else"),      QStringLiteral("while"),       QStringLiteral("repeat"),
        QStringLiteral("until"),     QStringLiteral("max"),         QStringLiteral("break"),
        QStringLiteral("continue"),  QStringLiteral("return"),      QStringLiteral("call"),
        QStringLiteral("goto"),      QStringLiteral("send"),        QStringLiteral("wait"),
        QStringLiteral("delay"),     QStringLiteral("log"),         QStringLiteral("notify"),
        QStringLiteral("sound"),     QStringLiteral("transfer"),    QStringLiteral("record"),
        QStringLiteral("run"),       QStringLiteral("http"),        QStringLiteral("script"),
        QStringLiteral("ext"),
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
        QStringLiteral("delim"),     QStringLiteral("extract"),     QStringLiteral("and"),
        QStringLiteral("or"),        QStringLiteral("checksum"),    QStringLiteral("file"),
        QStringLiteral("modbus"),
        QStringLiteral("path"),      QStringLiteral("model"),       QStringLiteral("spec"),
        QStringLiteral("range"),     QStringLiteral("output"),      QStringLiteral("order"),
        QStringLiteral("prefix"),    QStringLiteral("lowercase"),   QStringLiteral("expect"),
        QStringLiteral("foreach"),   QStringLiteral("in"),          QStringLiteral("folder"),
        QStringLiteral("dir"),       QStringLiteral("filter"),      QStringLiteral("recursive"),
        QStringLiteral("add"),       QStringLiteral("remove"),      QStringLiteral("remove_prefix"),
        QStringLiteral("on_conflict"), QStringLiteral("skip"),      QStringLiteral("move"),     QStringLiteral("suffix"),
        QStringLiteral("ask"),       QStringLiteral("label"),       QStringLiteral("choices"),
        QStringLiteral("choices_js"), QStringLiteral("allow_custom"),
        QStringLiteral("inputs"), QStringLiteral("input"),
        QStringLiteral("checksum_models"), QStringLiteral("file_folders"),
        QStringLiteral("subfolders"), QStringLiteral("newest"),     QStringLiteral("oldest"),
        QStringLiteral("refresh"),   QStringLiteral("no_download"), QStringLiteral("sort"),
        QStringLiteral("name_desc"),
        QStringLiteral("to"),
        QStringLiteral("set"),
        QStringLiteral("clear"),
        QStringLiteral("rename"),
        QStringLiteral("favorite"),
        QStringLiteral("unfavorite"),
        QStringLiteral("import"),
        QStringLiteral("upload"),
        QStringLiteral("sync"),
        QStringLiteral("import_to"),
    };
    return words;
}

bool isIdentifierStart(QChar c) { return c.isLetter() || c == QLatin1Char('_'); }
bool isIdentifierPart(QChar c) { return c.isLetterOrNumber() || c == QLatin1Char('_'); }

} // namespace

QList<FlowCodeHighlighter::Span> FlowCodeHighlighter::classify(const QString &line, bool inTripleQuote,
                                                               bool *outInTripleQuote)
{
    QList<Span> spans;
    const int n = int(line.size());
    auto add = [&](int start, int length, Kind kind) {
        if (length > 0)
            spans.append({start, length, kind});
    };

    auto isTripleQuoteAt = [&](int pos) {
        return pos + 2 < n && line.at(pos) == QLatin1Char('"') && line.at(pos + 1) == QLatin1Char('"')
               && line.at(pos + 2) == QLatin1Char('"');
    };
    auto isEscapedTripleQuoteAt = [&](int pos) {
        return pos + 3 < n && line.at(pos) == QLatin1Char('\\') && line.at(pos + 1) == QLatin1Char('"')
               && line.at(pos + 2) == QLatin1Char('"') && line.at(pos + 3) == QLatin1Char('"');
    };

    bool tripleOpen = inTripleQuote;
    int i = 0;

    // 多行脚本块 """...""" 延续行：整段按表达式色着重，遇到未转义的结束 """ 恢复正常扫描
    if (tripleOpen) {
        int j = 0;
        while (j < n) {
            if (isEscapedTripleQuoteAt(j)) {
                j += 4;
                continue;
            }
            if (isTripleQuoteAt(j)) {
                add(0, j, Kind::Expression);
                add(j, 3, Kind::String);
                tripleOpen = false;
                i = j + 3;
                break;
            }
            ++j;
        }
        if (tripleOpen) {
            add(0, n, Kind::Expression);
            if (outInTripleQuote)
                *outInTripleQuote = true;
            return spans;
        }
    }

    // 文本 "…"：里面的 ${变量} 单独标成变量色，且 } 必须落在当前字符串结束引号之前。返回结束位置(右引号之后)
    auto scanString = [&](int pos) {
        const int start = pos++;
        int segment = start;
        while (pos < n && line.at(pos) != QLatin1Char('"')) {
            if (line.at(pos) == QLatin1Char('\\') && pos + 1 < n) {
                pos += 2;
                continue;
            }
            if (line.at(pos) == QLatin1Char('$') && pos + 1 < n && line.at(pos + 1) == QLatin1Char('{')) {
                int close = pos + 2;
                while (close < n && line.at(close) != QLatin1Char('}') && line.at(close) != QLatin1Char('"')) {
                    if (line.at(close) == QLatin1Char('\\') && close + 1 < n)
                        close += 2;
                    else
                        ++close;
                }
                if (close < n && line.at(close) == QLatin1Char('}')) {
                    add(segment, pos - segment, Kind::String);
                    add(pos, close - pos + 1, Kind::Variable);
                    pos = close + 1;
                    segment = pos;
                    continue;
                }
            }
            ++pos;
        }
        if (pos < n) ++pos;  // 右引号
        add(segment, pos - segment, Kind::String);
        return pos;
    };

    bool flowHeader = false;   // flow 名称 "说明" (参数…)：括号里的是参数
    int parenDepth = 0;
    QString previousWord;      // 上一个关键字(local / var 后面的名字是变量，flow / call / goto 后面的是名称)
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
        if (isTripleQuoteAt(i)) {
            add(i, 3, Kind::String);
            int j = i + 3;
            bool closed = false;
            while (j < n) {
                if (isEscapedTripleQuoteAt(j)) {
                    j += 4;
                    continue;
                }
                if (isTripleQuoteAt(j)) {
                    add(i + 3, j - (i + 3), Kind::Expression);
                    add(j, 3, Kind::String);
                    i = j + 3;
                    closed = true;
                    break;
                }
                ++j;
            }
            if (!closed) {
                add(i + 3, n - (i + 3), Kind::Expression);
                tripleOpen = true;
                break;
            }
            previousWord.clear();
            continue;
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
                    if (ch == QLatin1Char('"') || ch == QLatin1Char('\'') || ch == QLatin1Char('`')) quote = ch;
                    else if (ch == QLatin1Char('(')) ++depth;
                    else if (ch == QLatin1Char(')') && --depth == 0) break;
                }
                add(next + 1, qMin(j, n) - next - 1, Kind::Expression);
                i = qMin(n, j + 1);
                previousWord.clear();
                continue;
            }
            bool assignment = after == QLatin1Char('=') && (next + 1 >= n || line.at(next + 1) != QLatin1Char('='));
            // 双变量赋值：OUT, CODE = run ... / http ...；CRC, SIZE = checksum ...
            if (!assignment && after == QLatin1Char(',')) {
                int p = next + 1;
                while (p < n && line.at(p).isSpace()) ++p;
                if (p < n && isIdentifierStart(line.at(p))) {
                    while (p < n && isIdentifierPart(line.at(p))) ++p;
                    while (p < n && line.at(p).isSpace()) ++p;
                    if (p < n && line.at(p) == QLatin1Char('=') && (p + 1 >= n || line.at(p + 1) != QLatin1Char('=')))
                        assignment = true;
                }
            }
            Kind kind = Kind::Keyword;
            bool colored = true;
            if (previousWord == QLatin1String("local") || previousWord == QLatin1String("var")
                || assignment || (flowHeader && parenDepth > 0))
                kind = Kind::Variable;  // 声明的局部变量、var 判断目标、赋值左边、参数、调用实参名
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
    if (outInTripleQuote)
        *outInTripleQuote = tripleOpen;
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
    bool nextTriple = false;
    for (const Span &span : classify(text, previousBlockState() == 1, &nextTriple)) {
        QTextCharFormat format;
        format.setForeground(Theme::color(colorKey(span.kind)));
        if (span.kind == Kind::Comment)
            format.setFontItalic(true);
        setFormat(span.start, span.length, format);
    }
    setCurrentBlockState(nextTriple ? 1 : 0);
}
