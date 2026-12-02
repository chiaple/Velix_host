#include "automation/flowcode.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QStringList>

#include <cmath>

#include "automation/variables.h"

namespace Automation::FlowCode {

namespace {

// ==================== 格式化（Flow → 代码） ====================

QString quote(const QString &text)
{
    QString out;
    out.reserve(text.size() + 2);
    out += QLatin1Char('"');
    for (QChar c : text) {
        if (c == QLatin1Char('\\')) out += QStringLiteral("\\\\");
        else if (c == QLatin1Char('"')) out += QStringLiteral("\\\"");
        else if (c == QLatin1Char('\n')) out += QStringLiteral("\\n");
        else if (c == QLatin1Char('\r')) out += QStringLiteral("\\r");
        else if (c == QLatin1Char('\t')) out += QStringLiteral("\\t");
        else out += c;
    }
    out += QLatin1Char('"');
    return out;
}

QString formatIdPrefix(const QString &id)
{
    if (id.isEmpty())
        return {};
    if (isValidVariableName(id))
        return QStringLiteral("@%1 ").arg(id);
    return QStringLiteral("@%1 ").arg(quote(id));
}

QString formatDuration(int ms)
{
    return QStringLiteral("%1ms").arg(ms);
}

QString formatExtract(const Extract &ext)
{
    switch (ext.mode) {
    case Extract::Mode::WholeLine:
        return {};
    case Extract::Mode::AfterKeyword: {
        QStringList args{quote(ext.keyword)};
        if (ext.position != 1 || ext.length >= 0 || !ext.delimiter.isEmpty() || !ext.caseSensitive) {
            args.append(QString::number(ext.position));
            if (ext.length >= 0)
                args.append(QString::number(ext.length));
        }
        if (!ext.delimiter.isEmpty())
            args.append(QStringLiteral("delim=%1").arg(quote(ext.delimiter)));
        if (!ext.caseSensitive)
            args.append(QStringLiteral("nocase"));
        return QStringLiteral("after(%1)").arg(args.join(QStringLiteral(", ")));
    }
    case Extract::Mode::Split:
        return QStringLiteral("split(%1, %2)").arg(quote(ext.delimiter)).arg(ext.index);
    case Extract::Mode::Fixed:
        return ext.length >= 0 ? QStringLiteral("fixed(%1, %2)").arg(ext.offset).arg(ext.length)
                               : QStringLiteral("fixed(%1)").arg(ext.offset);
    case Extract::Mode::Regex:
        return QStringLiteral("regex(%1)").arg(quote(ext.pattern));
    case Extract::Mode::Json:
        return QStringLiteral("json(%1)").arg(quote(ext.path));
    case Extract::Mode::Channel:
        return QStringLiteral("channel(%1)").arg(quote(ext.channel));
    }
    return {};
}

QString formatCheck(const Extract &ext, const Condition &cond)
{
    QStringList parts;
    const QString subject = formatExtract(ext);
    if (!subject.isEmpty())
        parts.append(subject);

    switch (cond.op) {
    case Condition::Op::Equal: parts << QStringLiteral("==") << quote(cond.expected); break;
    case Condition::Op::NotEqual: parts << QStringLiteral("!=") << quote(cond.expected); break;
    case Condition::Op::Contains: parts << QStringLiteral("contains") << quote(cond.expected); break;
    case Condition::Op::NotContains: parts << QStringLiteral("not_contains") << quote(cond.expected); break;
    case Condition::Op::Greater: parts << QStringLiteral(">") << quote(cond.expected); break;
    case Condition::Op::Less: parts << QStringLiteral("<") << quote(cond.expected); break;
    case Condition::Op::GreaterEqual: parts << QStringLiteral(">=") << quote(cond.expected); break;
    case Condition::Op::LessEqual: parts << QStringLiteral("<=") << quote(cond.expected); break;
    case Condition::Op::Exists: parts << QStringLiteral("exists"); break;
    case Condition::Op::NotExists: parts << QStringLiteral("not_exists"); break;
    case Condition::Op::Regex: parts << QStringLiteral("matches") << quote(cond.expected); break;
    }

    if (cond.compare == Condition::Compare::Number)
        parts.append(QStringLiteral("number"));
    else if (cond.compare == Condition::Compare::Text)
        parts.append(QStringLiteral("text"));
    if (!cond.caseSensitive)
        parts.append(QStringLiteral("nocase"));
    return parts.join(QLatin1Char(' '));
}

QString formatTransferOptions(const TransferOptions &opt)
{
    const QJsonObject json = opt.toJson();
    const QString protocol = json.value(QStringLiteral("protocol")).toString();
    QStringList kv;
    const QStringList keys = json.keys();
    for (const QString &key : keys) {
        if (key == QLatin1String("protocol"))
            continue;
        const QJsonValue v = json.value(key);
        if (v.isBool())
            kv.append(QStringLiteral("%1=%2").arg(key, v.toBool() ? QStringLiteral("true") : QStringLiteral("false")));
        else if (v.isDouble())
            kv.append(QStringLiteral("%1=%2").arg(key, QString::number(v.toDouble(), 'g', 15)));
        else if (v.isString())
            kv.append(QStringLiteral("%1=%2").arg(key, quote(v.toString())));
    }
    if (kv.isEmpty())
        return QStringLiteral("with %1").arg(protocol);
    return QStringLiteral("with %1(%2)").arg(protocol, kv.join(QStringLiteral(", ")));
}

void formatSteps(const std::vector<Step> &steps, int indent, QStringList &lines)
{
    const QString pad(indent * 4, QLatin1Char(' '));
    for (const Step &step : steps) {
        const QString prefix = pad + formatIdPrefix(step.id);
        switch (step.type) {
        case Step::Type::Set:
            lines.append(step.calc ? QStringLiteral("%1%2 = calc %3").arg(prefix, step.variable, quote(step.value))
                                   : QStringLiteral("%1%2 = %3").arg(prefix, step.variable, quote(step.value)));
            break;

        case Step::Type::Send: {
            if (!step.command.isEmpty()) {
                lines.append(QStringLiteral("%1send cmd %2").arg(prefix, quote(step.command)));
            } else if (step.inlineCommand.format == Command::Format::Hex) {
                lines.append(QStringLiteral("%1send hex %2").arg(prefix, quote(step.inlineCommand.content)));
            } else {
                const QString ending = QString::fromLatin1(step.inlineCommand.lineEnding);
                if (ending == QLatin1String("\r\n"))
                    lines.append(QStringLiteral("%1send %2").arg(prefix, quote(step.inlineCommand.content)));
                else
                    lines.append(QStringLiteral("%1send %2 ending %3")
                                     .arg(prefix, quote(step.inlineCommand.content), quote(ending)));
            }
            break;
        }

        case Step::Type::ChannelSend: {
            QString line = QStringLiteral("%1channel_send %2").arg(prefix, step.channelAction);
            if (!step.channelProfile.isEmpty())
                line += QStringLiteral(" profile %1").arg(quote(step.channelProfile));
            lines.append(line);
            break;
        }

        case Step::Type::Delay:
            lines.append(QStringLiteral("%1delay %2").arg(prefix, formatDuration(step.ms)));
            break;

        case Step::Type::Wait: {
            QString line = prefix;
            if (!step.saveAs.isEmpty())
                line += QStringLiteral("%1 = ").arg(step.saveAs);
            line += QStringLiteral("wait ");
            if (!step.bytes.isEmpty()) {
                line += QStringLiteral("bytes %1").arg(quote(step.bytes));
            } else if (!step.expression.isEmpty()) {
                line += QStringLiteral("expr(%1)").arg(step.expression);
                const QString ext = formatExtract(step.extract);
                if (!ext.isEmpty())
                    line += QStringLiteral(" extract %1").arg(ext);
            } else {
                line += formatCheck(step.extract, step.condition);
            }
            line += QStringLiteral(" timeout %1").arg(formatDuration(step.timeoutMs));
            if (step.retries > 0) {
                line += QStringLiteral(" retries %1").arg(step.retries);
                if (step.resendOnRetry)
                    line += QStringLiteral(" resend");
            }
            if (!step.gotoTarget.isEmpty())
                line += QStringLiteral(" on_timeout goto %1").arg(quote(step.gotoTarget));
            else if (step.continueOnTimeout)
                line += QStringLiteral(" on_timeout continue");
            lines.append(line);
            break;
        }

        case Step::Type::If: {
            auto formatIfCond = [](const Step &s) {
                if (!s.expression.isEmpty())
                    return QStringLiteral("expr(%1)").arg(s.expression);
                QString cond;
                if (!s.variable.isEmpty())
                    cond += QStringLiteral("var %1 ").arg(s.variable);
                cond += formatCheck(s.extract, s.condition);
                return cond;
            };
            lines.append(QStringLiteral("%1if %2 {").arg(prefix, formatIfCond(step)));
            formatSteps(step.thenSteps, indent + 1, lines);
            const Step *cur = &step;
            while (cur->elseSteps.size() == 1 && cur->elseSteps[0].type == Step::Type::If
                   && cur->elseSteps[0].id.isEmpty()) {
                cur = &cur->elseSteps[0];
                lines.append(QStringLiteral("%1} else if %2 {").arg(pad, formatIfCond(*cur)));
                formatSteps(cur->thenSteps, indent + 1, lines);
            }
            if (cur->elseSteps.empty()) {
                lines.append(pad + QStringLiteral("}"));
            } else {
                lines.append(pad + QStringLiteral("} else {"));
                formatSteps(cur->elseSteps, indent + 1, lines);
                lines.append(pad + QStringLiteral("}"));
            }
            break;
        }

        case Step::Type::Repeat: {
            QString head = prefix;
            if (step.whileMode) {
                head += QStringLiteral("while ");
                if (!step.expression.isEmpty()) {
                    head += QStringLiteral("expr(%1)").arg(step.expression);
                } else {
                    if (!step.variable.isEmpty())
                        head += QStringLiteral("var %1 ").arg(step.variable);
                    head += formatCheck(step.extract, step.condition);
                }
                if (step.times > 0)
                    head += QStringLiteral(" max %1").arg(step.times);
            } else {
                head += QStringLiteral("repeat");
                if (step.times > 0)
                    head += QStringLiteral(" %1").arg(step.times);
                if (step.hasUntil) {
                    head += QStringLiteral(" until ");
                    if (!step.expression.isEmpty()) {
                        head += QStringLiteral("expr(%1)").arg(step.expression);
                    } else {
                        if (!step.variable.isEmpty())
                            head += QStringLiteral("var %1 ").arg(step.variable);
                        head += formatCheck(step.extract, step.condition);
                    }
                }
            }
            head += QStringLiteral(" {");
            lines.append(head);
            formatSteps(step.repeatSteps, indent + 1, lines);
            lines.append(pad + QStringLiteral("}"));
            break;
        }

        case Step::Type::Break:
            lines.append(prefix + QStringLiteral("break"));
            break;

        case Step::Type::Continue:
            lines.append(prefix + QStringLiteral("continue"));
            break;

        case Step::Type::Goto:
            lines.append(QStringLiteral("%1goto %2").arg(prefix, quote(step.gotoTarget)));
            break;

        case Step::Type::Log: {
            QString line = QStringLiteral("%1log %2").arg(prefix, quote(step.message));
            if (!step.level.isEmpty())
                line += QStringLiteral(" level %1").arg(quote(step.level));
            lines.append(line);
            break;
        }

        case Step::Type::Return: {
            QString line = QStringLiteral("%1return %2").arg(prefix, step.success ? QStringLiteral("ok") : QStringLiteral("fail"));
            if (!step.message.isEmpty())
                line += QLatin1Char(' ') + quote(step.message);
            if (!step.value.isEmpty())
                line += QStringLiteral(" value %1").arg(quote(step.value));
            lines.append(line);
            break;
        }

        case Step::Type::Call: {
            QString line = prefix;
            if (!step.saveAs.isEmpty())
                line += QStringLiteral("%1 = ").arg(step.saveAs);
            line += QStringLiteral("call %1").arg(step.flow);
            if (!step.callArgs.isEmpty()) {
                QStringList args;
                for (const auto &[k, v] : step.callArgs)
                    args.append(QStringLiteral("%1=%2").arg(k, quote(v)));
                line += QStringLiteral("(%1)").arg(args.join(QStringLiteral(", ")));
            }
            if (step.continueOnFail)
                line += QStringLiteral(" on_fail continue");
            lines.append(line);
            break;
        }

        case Step::Type::Transfer: {
            QString line = prefix + QStringLiteral("transfer");
            if (step.fileBy != FileStore::Match::Any)
                line += QLatin1Char(' ') + FileStore::matchKey(step.fileBy);
            line += QLatin1Char(' ') + quote(step.file);
            if (step.ownTransferOptions)
                line += QLatin1Char(' ') + formatTransferOptions(step.transferOptions);
            if (step.continueOnFail)
                line += QStringLiteral(" on_fail continue");
            lines.append(line);
            break;
        }

        case Step::Type::Sound: {
            QString line = QStringLiteral("%1sound %2").arg(prefix, quote(step.sound));
            if (step.durationMs > 0)
                line += QStringLiteral(" duration %1").arg(formatDuration(step.durationMs));
            lines.append(line);
            break;
        }

        case Step::Type::Notify: {
            QString line = QStringLiteral("%1notify %2").arg(prefix, quote(step.message));
            if (step.waitForUser)
                line += QStringLiteral(" wait");
            lines.append(line);
            break;
        }

        case Step::Type::Record: {
            QStringList cols;
            for (const auto &[k, v] : step.columns)
                cols.append(QStringLiteral("%1 = %2").arg(quote(k), quote(v)));
            QString line = QStringLiteral("%1record %2 { %3 }").arg(prefix, quote(step.file), cols.join(QStringLiteral(", ")));
            if (!step.recordTime)
                line += QStringLiteral(" no_time");
            if (step.continueOnFail)
                line += QStringLiteral(" on_fail continue");
            lines.append(line);
            break;
        }

        case Step::Type::Run: {
            QString line = prefix;
            if (!step.saveAs.isEmpty() && !step.codeAs.isEmpty())
                line += QStringLiteral("%1, %2 = ").arg(step.saveAs, step.codeAs);
            else if (!step.saveAs.isEmpty())
                line += QStringLiteral("%1 = ").arg(step.saveAs);
            else if (!step.codeAs.isEmpty())
                line += QStringLiteral("_, %1 = ").arg(step.codeAs);
            line += QStringLiteral("run %1").arg(quote(step.program));
            if (!step.arguments.isEmpty()) {
                QStringList args;
                for (const QString &a : step.arguments)
                    args.append(quote(a));
                line += QStringLiteral(" [%1]").arg(args.join(QStringLiteral(", ")));
            }
            if (step.timeoutMs != 10000)
                line += QStringLiteral(" timeout %1").arg(formatDuration(step.timeoutMs));
            if (step.continueOnFail)
                line += QStringLiteral(" on_fail continue");
            lines.append(line);
            break;
        }

        case Step::Type::Http: {
            QString line = prefix;
            if (!step.saveAs.isEmpty() && !step.codeAs.isEmpty())
                line += QStringLiteral("%1, %2 = ").arg(step.saveAs, step.codeAs);
            else if (!step.saveAs.isEmpty())
                line += QStringLiteral("%1 = ").arg(step.saveAs);
            else if (!step.codeAs.isEmpty())
                line += QStringLiteral("_, %1 = ").arg(step.codeAs);
            line += QStringLiteral("http %1 %2").arg(step.method, quote(step.url));
            if (!step.headers.isEmpty()) {
                QStringList hdrs;
                for (const auto &[k, v] : step.headers)
                    hdrs.append(QStringLiteral("%1: %2").arg(quote(k), quote(v)));
                line += QStringLiteral(" headers { %1 }").arg(hdrs.join(QStringLiteral(", ")));
            }
            if (!step.body.isEmpty())
                line += QStringLiteral(" body %1").arg(quote(step.body));
            if (step.timeoutMs != 10000)
                line += QStringLiteral(" timeout %1").arg(formatDuration(step.timeoutMs));
            if (step.continueOnFail)
                line += QStringLiteral(" on_fail continue");
            lines.append(line);
            break;
        }

        case Step::Type::Script: {
            QString head = prefix;
            if (!step.saveAs.isEmpty())
                head += QStringLiteral("%1 = ").arg(step.saveAs);
            head += QStringLiteral("script");
            if (step.continueOnFail)
                head += QStringLiteral(" on_fail continue");
            if (!step.code.contains(QLatin1Char('\n')) && !step.code.contains(QLatin1String("\"\"\""))) {
                lines.append(QStringLiteral("%1 %2").arg(head, quote(step.code)));
            } else {
                // 使用三引号块，安全容纳任意 JS 代码（反斜杠/引号/花括号无需转义）
                QString body = step.code;
                body.replace(QStringLiteral("\"\"\""), QStringLiteral("\\\"\"\""));
                lines.append(head + QStringLiteral(" \"\"\""));
                for (const QString &codeLine : body.split(QLatin1Char('\n')))
                    lines.append(codeLine);
                lines.append(pad + QStringLiteral("\"\"\""));
            }
            break;
        }
        }
    }
}

// ==================== 词法 + 语法解析（代码 → Flow） ====================

struct Token
{
    enum class Kind {
        Eof,
        Ident,
        String,
        Number,
        Symbol,
        Expr,
    };
    Kind kind = Kind::Eof;
    QString text;
    int line = 1;
};

class Parser
{
public:
    explicit Parser(const QString &src)
        : m_src(src)
    {}

    bool parseFlow(Flow *out)
    {
        if (!tokenize())
            return false;
        if (!expectIdent(QStringLiteral("flow")))
            return false;
        Flow flow;
        if (!readIdentOrString(&flow.id, QObject::tr("流程编号")))
            return false;
        if (peek().kind == Token::Kind::String)
            flow.name = next().text;
        else
            flow.name = flow.id;

        if (consumeSymbol(QStringLiteral("("))) {
            if (!consumeSymbol(QStringLiteral(")"))) {
                for (;;) {
                    QString pName;
                    if (!readIdent(&pName, QObject::tr("参数名")))
                        return false;
                    QString def;
                    if (consumeSymbol(QStringLiteral("="))) {
                        if (!readScalar(&def))
                            return false;
                    }
                    flow.params.append({pName, def});
                    if (consumeSymbol(QStringLiteral(","))) {
                        if (peekSymbol(QStringLiteral(")"))) {
                            next();
                            break;
                        }
                        continue;
                    }
                    if (!expectSymbol(QStringLiteral(")")))
                        return false;
                    break;
                }
            }
        }

        if (!expectSymbol(QStringLiteral("{")))
            return false;

        while (peek().kind == Token::Kind::Ident && peek().text == QLatin1String("local")) {
            next();
            QString lName;
            if (!readIdent(&lName, QObject::tr("局部变量名")))
                return false;
            QString init;
            if (consumeSymbol(QStringLiteral("="))) {
                if (!readScalar(&init))
                    return false;
            }
            flow.locals.append({lName, init});
        }

        if (!parseBlock(flow.steps))
            return false;
        if (peek().kind != Token::Kind::Eof)
            return fail(peek().line, QObject::tr("流程结束括号后存在多余内容「%1」").arg(peek().text));

        // 复用引擎的 Flow::fromJson 做完整的字段合法性校验
        QString validationError;
        Flow validated;
        if (!Flow::fromJson(flow.toJson(), validated, &validationError))
            return fail(1, validationError);
        *out = std::move(validated);
        return true;
    }

    QString error() const { return m_error; }
    int errorLine() const { return m_errorLine; }

private:
    bool fail(int line, const QString &message)
    {
        if (m_error.isEmpty()) {
            m_errorLine = line;
            m_error = QObject::tr("第 %1 行：%2").arg(line).arg(message);
        }
        return false;
    }

    bool tokenize()
    {
        int i = 0;
        const int n = m_src.size();
        int line = 1;
        while (i < n) {
            const QChar c = m_src.at(i);
            if (c == QLatin1Char('\n')) { ++line; ++i; continue; }
            if (c.isSpace() || c == QLatin1Char(';')) { ++i; continue; }
            if (c == QLatin1Char('/') && i + 1 < n && m_src.at(i + 1) == QLatin1Char('/')) {
                while (i < n && m_src.at(i) != QLatin1Char('\n')) ++i;
                continue;
            }
            // 三引号多行文本（脚本块）
            if (c == QLatin1Char('"') && i + 2 < n && m_src.at(i + 1) == QLatin1Char('"') && m_src.at(i + 2) == QLatin1Char('"')) {
                const int startLine = line;
                i += 3;
                if (i < n && m_src.at(i) == QLatin1Char('\r')) ++i;
                if (i < n && m_src.at(i) == QLatin1Char('\n')) { ++i; ++line; }
                QString text;
                bool closed = false;
                while (i < n) {
                    if (m_src.at(i) == QLatin1Char('\\') && i + 3 < n && m_src.mid(i + 1, 3) == QLatin1String("\"\"\"")) {
                        text += QStringLiteral("\"\"\"");
                        i += 4;
                        continue;
                    }
                    if (m_src.at(i) == QLatin1Char('"') && i + 2 < n
                        && m_src.at(i + 1) == QLatin1Char('"') && m_src.at(i + 2) == QLatin1Char('"')) {
                        i += 3;
                        closed = true;
                        break;
                    }
                    if (m_src.at(i) == QLatin1Char('\n')) ++line;
                    text += m_src.at(i++);
                }
                if (!closed)
                    return fail(startLine, QObject::tr("多行脚本块缺少结束的 \"\"\""));
                // 去掉末尾紧贴结束三引号前那一行缩进与换行
                const qsizetype lastNl = text.lastIndexOf(QLatin1Char('\n'));
                if (lastNl >= 0 && text.mid(lastNl + 1).trimmed().isEmpty())
                    text.truncate(lastNl);
                m_tokens.append(Token{Token::Kind::String, text, startLine});
                continue;
            }
            // 普通双引号字符串
            if (c == QLatin1Char('"')) {
                const int startLine = line;
                ++i;
                QString text;
                bool closed = false;
                while (i < n) {
                    const QChar ch = m_src.at(i++);
                    if (ch == QLatin1Char('"')) { closed = true; break; }
                    if (ch == QLatin1Char('\n'))
                        return fail(startLine, QObject::tr("字符串未闭合"));
                    if (ch == QLatin1Char('\\') && i < n) {
                        const QChar esc = m_src.at(i++);
                        if (esc == QLatin1Char('n')) text += QLatin1Char('\n');
                        else if (esc == QLatin1Char('r')) text += QLatin1Char('\r');
                        else if (esc == QLatin1Char('t')) text += QLatin1Char('\t');
                        else if (esc == QLatin1Char('"')) text += QLatin1Char('"');
                        else if (esc == QLatin1Char('\\')) text += QLatin1Char('\\');
                        else { text += QLatin1Char('\\'); text += esc; }
                    } else {
                        text += ch;
                    }
                }
                if (!closed)
                    return fail(startLine, QObject::tr("字符串未闭合"));
                m_tokens.append(Token{Token::Kind::String, text, startLine});
                continue;
            }
            // 数字（支持负号、小数、0x 十六进制及后缀 ms / s）
            if (c.isDigit() || (c == QLatin1Char('-') && i + 1 < n && m_src.at(i + 1).isDigit())) {
                const int start = i;
                if (m_src.at(i) == QLatin1Char('-')) ++i;
                while (i < n && (m_src.at(i).isLetterOrNumber() || m_src.at(i) == QLatin1Char('.'))) ++i;
                m_tokens.append(Token{Token::Kind::Number, m_src.mid(start, i - start), line});
                continue;
            }
            // 标识符（特殊识别 expr(...) 原始 JS 表达式块）
            if (c.isLetter() || c == QLatin1Char('_')) {
                const int start = i;
                while (i < n && (m_src.at(i).isLetterOrNumber() || m_src.at(i) == QLatin1Char('_') || m_src.at(i) == QLatin1Char('-')))
                    ++i;
                const QString word = m_src.mid(start, i - start);
                if (word == QLatin1String("expr") && i < n && m_src.at(i) == QLatin1Char('(')) {
                    const int startLine = line;
                    ++i;  // skip '('
                    int depth = 1;
                    const int bodyStart = i;
                    QChar quoteChar;
                    while (i < n && depth > 0) {
                        const QChar ch = m_src.at(i);
                        if (ch == QLatin1Char('\n'))
                            ++line;
                        if (!quoteChar.isNull()) {
                            if (ch == QLatin1Char('\\') && i + 1 < n) {
                                i += 2;
                                continue;
                            }
                            if (ch == quoteChar)
                                quoteChar = QChar();
                            ++i;
                            continue;
                        }
                        if (ch == QLatin1Char('"') || ch == QLatin1Char('\'') || ch == QLatin1Char('`')) {
                            quoteChar = ch;
                        } else if (ch == QLatin1Char('(')) {
                            ++depth;
                        } else if (ch == QLatin1Char(')')) {
                            --depth;
                            if (depth == 0)
                                break;
                        }
                        ++i;
                    }
                    if (depth != 0)
                        return fail(startLine, QObject::tr("expr(...) 缺少结束括号「)」"));
                    const QString body = m_src.mid(bodyStart, i - bodyStart).trimmed();
                    ++i;  // skip ')'
                    m_tokens.append(Token{Token::Kind::Expr, body, startLine});
                    continue;
                }
                m_tokens.append(Token{Token::Kind::Ident, word, line});
                continue;
            }
            // 双字符运算符
            if (i + 1 < n) {
                const QString two = m_src.mid(i, 2);
                if (two == QLatin1String("==") || two == QLatin1String("!=")
                    || two == QLatin1String(">=") || two == QLatin1String("<=")) {
                    m_tokens.append(Token{Token::Kind::Symbol, two, line});
                    i += 2;
                    continue;
                }
            }
            // 单字符符号
            if (QStringLiteral("{}()[],:=@<>").contains(c)) {
                m_tokens.append(Token{Token::Kind::Symbol, QString(c), line});
                ++i;
                continue;
            }
            return fail(line, QObject::tr("无法识别的字符「%1」").arg(c));
        }
        m_tokens.append(Token{Token::Kind::Eof, QString(), line});
        return true;
    }

    const Token &peek(int offset = 0) const
    {
        const int idx = m_pos + offset;
        return idx < m_tokens.size() ? m_tokens.at(idx) : m_tokens.last();
    }
    const Token &next() { return m_pos < m_tokens.size() ? m_tokens.at(m_pos++) : m_tokens.last(); }

    bool peekSymbol(const QString &sym, int offset = 0) const
    {
        const Token &t = peek(offset);
        return t.kind == Token::Kind::Symbol && t.text == sym;
    }
    bool consumeSymbol(const QString &sym)
    {
        if (!peekSymbol(sym)) return false;
        next();
        return true;
    }
    bool expectSymbol(const QString &sym)
    {
        if (consumeSymbol(sym)) return true;
        return fail(peek().line, QObject::tr("此处应为「%1」，实际为「%2」").arg(sym, peek().text));
    }
    bool peekIdent(const QString &word, int offset = 0) const
    {
        const Token &t = peek(offset);
        return t.kind == Token::Kind::Ident && t.text == word;
    }
    bool consumeIdent(const QString &word)
    {
        if (!peekIdent(word)) return false;
        next();
        return true;
    }
    bool expectIdent(const QString &word)
    {
        if (consumeIdent(word)) return true;
        return fail(peek().line, QObject::tr("此处应为关键字「%1」，实际为「%2」").arg(word, peek().text));
    }

    bool readIdent(QString *out, const QString &what)
    {
        if (peek().kind != Token::Kind::Ident)
            return fail(peek().line, QObject::tr("缺少%1").arg(what));
        *out = next().text;
        return true;
    }

    bool readIdentOrString(QString *out, const QString &what)
    {
        if (peek().kind != Token::Kind::Ident && peek().kind != Token::Kind::String)
            return fail(peek().line, QObject::tr("缺少%1").arg(what));
        *out = next().text;
        return true;
    }

    bool readString(QString *out, const QString &what)
    {
        if (peek().kind != Token::Kind::String)
            return fail(peek().line, QObject::tr("缺少%1（需用双引号括起）").arg(what));
        *out = next().text;
        return true;
    }

    bool readScalar(QString *out)
    {
        if (peek().kind == Token::Kind::String || peek().kind == Token::Kind::Number) {
            *out = next().text;
            return true;
        }
        if (peek().kind == Token::Kind::Ident && (peek().text == QLatin1String("true") || peek().text == QLatin1String("false"))) {
            *out = next().text;
            return true;
        }
        return fail(peek().line, QObject::tr("此处应为字符串、数字或布尔值，实际为「%1」").arg(peek().text));
    }

    bool readInt(int *out, const QString &what)
    {
        if (peek().kind != Token::Kind::Number)
            return fail(peek().line, QObject::tr("缺少整数%1").arg(what));
        bool ok = false;
        const int line = peek().line;
        const QString raw = next().text;
        const int value = raw.toInt(&ok);
        if (!ok)
            return fail(line, QObject::tr("%1「%2」不是有效整数").arg(what, raw));
        *out = value;
        return true;
    }

    bool readDurationMs(int *out, const QString &what)
    {
        if (peek().kind != Token::Kind::Number)
            return fail(peek().line, QObject::tr("缺少%1（例如 2000ms）").arg(what));
        const int line = peek().line;
        const QString raw = next().text;
        if (raw.endsWith(QLatin1String("ms"), Qt::CaseInsensitive)) {
            bool ok = false;
            const double val = raw.left(raw.size() - 2).toDouble(&ok);
            if (!ok) return fail(line, QObject::tr("时长格式不正确：%1").arg(raw));
            *out = int(std::llround(val));
            return true;
        }
        if (raw.endsWith(QLatin1Char('s'), Qt::CaseInsensitive)) {
            bool ok = false;
            const double val = raw.left(raw.size() - 1).toDouble(&ok);
            if (!ok) return fail(line, QObject::tr("时长格式不正确：%1").arg(raw));
            *out = int(std::llround(val * 1000.0));
            return true;
        }
        bool ok = false;
        const int val = raw.toInt(&ok);
        if (!ok) return fail(line, QObject::tr("时长格式不正确：%1").arg(raw));
        *out = val;
        return true;
    }

    bool parseBlock(std::vector<Step> &steps)
    {
        while (!peekSymbol(QStringLiteral("}"))) {
            if (peek().kind == Token::Kind::Eof)
                return fail(peek().line, QObject::tr("缺少结束括号「}」"));
            Step step;
            if (!parseStep(&step))
                return false;
            steps.push_back(std::move(step));
        }
        next();  // '}'
        return true;
    }

    bool parseExtract(Extract *ext)
    {
        *ext = Extract{};
        if (consumeIdent(QStringLiteral("after"))) {
            ext->mode = Extract::Mode::AfterKeyword;
            if (!expectSymbol(QStringLiteral("("))) return false;
            if (!readString(&ext->keyword, QObject::tr("关键字"))) return false;
            int positional = 0;
            while (consumeSymbol(QStringLiteral(","))) {
                if (peekIdent(QStringLiteral("nocase"))) {
                    next();
                    ext->caseSensitive = false;
                } else if (peekIdent(QStringLiteral("delim")) && peekSymbol(QStringLiteral("="), 1)) {
                    next(); next();
                    if (!readString(&ext->delimiter, QObject::tr("分隔符"))) return false;
                } else if (positional == 0) {
                    if (!readInt(&ext->position, QObject::tr("起始位置"))) return false;
                    ++positional;
                } else if (positional == 1) {
                    if (!readInt(&ext->length, QObject::tr("长度"))) return false;
                    ++positional;
                } else {
                    return fail(peek().line, QObject::tr("after() 中存在多余参数「%1」").arg(peek().text));
                }
            }
            return expectSymbol(QStringLiteral(")"));
        }
        if (consumeIdent(QStringLiteral("split"))) {
            ext->mode = Extract::Mode::Split;
            if (!expectSymbol(QStringLiteral("("))) return false;
            if (!readString(&ext->delimiter, QObject::tr("分隔符"))) return false;
            if (!expectSymbol(QStringLiteral(","))) return false;
            if (!readInt(&ext->index, QObject::tr("段索引"))) return false;
            return expectSymbol(QStringLiteral(")"));
        }
        if (consumeIdent(QStringLiteral("fixed"))) {
            ext->mode = Extract::Mode::Fixed;
            if (!expectSymbol(QStringLiteral("("))) return false;
            if (!readInt(&ext->offset, QObject::tr("起始偏移"))) return false;
            if (consumeSymbol(QStringLiteral(","))) {
                if (!readInt(&ext->length, QObject::tr("长度"))) return false;
            }
            return expectSymbol(QStringLiteral(")"));
        }
        if (consumeIdent(QStringLiteral("regex"))) {
            ext->mode = Extract::Mode::Regex;
            if (!expectSymbol(QStringLiteral("("))) return false;
            if (!readString(&ext->pattern, QObject::tr("正则表达式"))) return false;
            return expectSymbol(QStringLiteral(")"));
        }
        if (consumeIdent(QStringLiteral("json"))) {
            ext->mode = Extract::Mode::Json;
            if (!expectSymbol(QStringLiteral("("))) return false;
            if (!readString(&ext->path, QObject::tr("JSON 路径"))) return false;
            return expectSymbol(QStringLiteral(")"));
        }
        if (consumeIdent(QStringLiteral("channel"))) {
            ext->mode = Extract::Mode::Channel;
            if (!expectSymbol(QStringLiteral("("))) return false;
            if (!readString(&ext->channel, QObject::tr("通道名"))) return false;
            return expectSymbol(QStringLiteral(")"));
        }
        return true;
    }

    bool parseCheck(Extract *ext, Condition *cond)
    {
        if (!parseExtract(ext))
            return false;
        *cond = Condition{};
        const Token &opTok = peek();
        if (consumeSymbol(QStringLiteral("=="))) {
            cond->op = Condition::Op::Equal;
            if (!readScalar(&cond->expected)) return false;
        } else if (consumeSymbol(QStringLiteral("!="))) {
            cond->op = Condition::Op::NotEqual;
            if (!readScalar(&cond->expected)) return false;
        } else if (consumeSymbol(QStringLiteral(">"))) {
            cond->op = Condition::Op::Greater;
            if (!readScalar(&cond->expected)) return false;
        } else if (consumeSymbol(QStringLiteral("<"))) {
            cond->op = Condition::Op::Less;
            if (!readScalar(&cond->expected)) return false;
        } else if (consumeSymbol(QStringLiteral(">="))) {
            cond->op = Condition::Op::GreaterEqual;
            if (!readScalar(&cond->expected)) return false;
        } else if (consumeSymbol(QStringLiteral("<="))) {
            cond->op = Condition::Op::LessEqual;
            if (!readScalar(&cond->expected)) return false;
        } else if (consumeIdent(QStringLiteral("contains"))) {
            cond->op = Condition::Op::Contains;
            if (!readScalar(&cond->expected)) return false;
        } else if (consumeIdent(QStringLiteral("not_contains"))) {
            cond->op = Condition::Op::NotContains;
            if (!readScalar(&cond->expected)) return false;
        } else if (consumeIdent(QStringLiteral("exists"))) {
            cond->op = Condition::Op::Exists;
        } else if (consumeIdent(QStringLiteral("not_exists"))) {
            cond->op = Condition::Op::NotExists;
        } else if (consumeIdent(QStringLiteral("matches")) || consumeIdent(QStringLiteral("regex"))) {
            cond->op = Condition::Op::Regex;
            if (!readString(&cond->expected, QObject::tr("匹配正则"))) return false;
        } else {
            return fail(opTok.line, QObject::tr("缺少条件运算符（如 ==、!=、contains、exists），实际为「%1」").arg(opTok.text));
        }

        for (;;) {
            if (consumeIdent(QStringLiteral("number")))
                cond->compare = Condition::Compare::Number;
            else if (consumeIdent(QStringLiteral("text")))
                cond->compare = Condition::Compare::Text;
            else if (consumeIdent(QStringLiteral("nocase")))
                cond->caseSensitive = false;
            else
                break;
        }
        return true;
    }

    bool parseOnFail(bool *continueOnFail)
    {
        if (!consumeIdent(QStringLiteral("on_fail")))
            return true;
        if (consumeIdent(QStringLiteral("continue"))) {
            *continueOnFail = true;
            return true;
        }
        if (consumeIdent(QStringLiteral("fail"))) {
            *continueOnFail = false;
            return true;
        }
        return fail(peek().line, QObject::tr("on_fail 后只能写 continue 或 fail"));
    }

    bool parseTransferOptions(TransferOptions *opt)
    {
        QString proto;
        if (!readIdent(&proto, QObject::tr("传输协议")))
            return false;
        QJsonObject obj{{QStringLiteral("protocol"), proto}};
        if (consumeSymbol(QStringLiteral("("))) {
            if (!consumeSymbol(QStringLiteral(")"))) {
                for (;;) {
                    QString key;
                    if (!readIdent(&key, QObject::tr("传输选项名")))
                        return false;
                    if (!expectSymbol(QStringLiteral("=")))
                        return false;
                    const Token &valTok = peek();
                    if (valTok.kind == Token::Kind::String) {
                        obj.insert(key, next().text);
                    } else if (valTok.kind == Token::Kind::Number) {
                        bool ok = false;
                        const QString raw = next().text;
                        const double num = raw.toDouble(&ok);
                        obj.insert(key, ok ? QJsonValue(num) : QJsonValue(raw));
                    } else if (valTok.kind == Token::Kind::Ident
                               && (valTok.text == QLatin1String("true") || valTok.text == QLatin1String("false"))) {
                        obj.insert(key, next().text == QLatin1String("true"));
                    } else {
                        return fail(valTok.line, QObject::tr("传输选项「%1」的值格式不正确").arg(key));
                    }
                    if (consumeSymbol(QStringLiteral(","))) {
                        if (peekSymbol(QStringLiteral(")"))) { next(); break; }
                        continue;
                    }
                    if (!expectSymbol(QStringLiteral(")")))
                        return false;
                    break;
                }
            }
        }
        QString err;
        if (!TransferOptions::fromJson(obj, *opt, &err))
            return fail(peek().line, err);
        return true;
    }

    bool parseWaitStep(Step *step, const QString &saveAs)
    {
        step->type = Step::Type::Wait;
        step->saveAs = saveAs;
        if (consumeIdent(QStringLiteral("bytes"))) {
            if (!readString(&step->bytes, QObject::tr("等待字节模式")))
                return false;
        } else if (peek().kind == Token::Kind::Expr) {
            step->expression = next().text;
            if (consumeIdent(QStringLiteral("extract"))) {
                if (!parseExtract(&step->extract))
                    return false;
            }
        } else {
            if (!parseCheck(&step->extract, &step->condition))
                return false;
        }
        for (;;) {
            if (consumeIdent(QStringLiteral("timeout"))) {
                if (!readDurationMs(&step->timeoutMs, QObject::tr("超时时间")))
                    return false;
            } else if (consumeIdent(QStringLiteral("retries"))) {
                if (!readInt(&step->retries, QObject::tr("重试次数")))
                    return false;
                if (consumeIdent(QStringLiteral("resend")))
                    step->resendOnRetry = true;
            } else if (consumeIdent(QStringLiteral("on_timeout"))) {
                if (consumeIdent(QStringLiteral("continue"))) {
                    step->continueOnTimeout = true;
                } else if (consumeIdent(QStringLiteral("goto"))) {
                    if (!readIdentOrString(&step->gotoTarget, QObject::tr("跳转目标")))
                        return false;
                } else if (consumeIdent(QStringLiteral("fail"))) {
                    step->continueOnTimeout = false;
                    step->gotoTarget.clear();
                } else {
                    return fail(peek().line, QObject::tr("on_timeout 后只能写 continue、fail 或 goto"));
                }
            } else {
                break;
            }
        }
        return true;
    }

    bool parseRunStep(Step *step, const QString &saveAs, const QString &codeAs)
    {
        step->type = Step::Type::Run;
        step->saveAs = saveAs;
        step->codeAs = codeAs;
        step->timeoutMs = 10000;
        if (!readString(&step->program, QObject::tr("程序路径")))
            return false;
        if (consumeSymbol(QStringLiteral("["))) {
            if (!consumeSymbol(QStringLiteral("]"))) {
                for (;;) {
                    QString arg;
                    if (!readString(&arg, QObject::tr("程序参数")))
                        return false;
                    step->arguments.append(arg);
                    if (consumeSymbol(QStringLiteral(","))) {
                        if (peekSymbol(QStringLiteral("]"))) { next(); break; }
                        continue;
                    }
                    if (!expectSymbol(QStringLiteral("]")))
                        return false;
                    break;
                }
            }
        }
        for (;;) {
            if (consumeIdent(QStringLiteral("timeout"))) {
                if (!readDurationMs(&step->timeoutMs, QObject::tr("超时时间")))
                    return false;
            } else if (peekIdent(QStringLiteral("on_fail"))) {
                if (!parseOnFail(&step->continueOnFail))
                    return false;
            } else {
                break;
            }
        }
        return true;
    }

    bool parseHttpStep(Step *step, const QString &saveAs, const QString &codeAs)
    {
        step->type = Step::Type::Http;
        step->saveAs = saveAs;
        step->codeAs = codeAs;
        step->timeoutMs = 10000;
        if (!readIdent(&step->method, QObject::tr("HTTP 方法")))
            return false;
        step->method = step->method.toUpper();
        if (!readString(&step->url, QObject::tr("请求地址")))
            return false;
        for (;;) {
            if (consumeIdent(QStringLiteral("headers"))) {
                if (!expectSymbol(QStringLiteral("{"))) return false;
                if (!consumeSymbol(QStringLiteral("}"))) {
                    for (;;) {
                        QString k, v;
                        if (!readString(&k, QObject::tr("请求头名称"))) return false;
                        if (!expectSymbol(QStringLiteral(":"))) return false;
                        if (!readString(&v, QObject::tr("请求头值"))) return false;
                        step->headers.append({k, v});
                        if (consumeSymbol(QStringLiteral(","))) {
                            if (peekSymbol(QStringLiteral("}"))) { next(); break; }
                            continue;
                        }
                        if (!expectSymbol(QStringLiteral("}"))) return false;
                        break;
                    }
                }
            } else if (consumeIdent(QStringLiteral("body"))) {
                if (!readString(&step->body, QObject::tr("请求内容")))
                    return false;
            } else if (consumeIdent(QStringLiteral("timeout"))) {
                if (!readDurationMs(&step->timeoutMs, QObject::tr("超时时间")))
                    return false;
            } else if (peekIdent(QStringLiteral("on_fail"))) {
                if (!parseOnFail(&step->continueOnFail))
                    return false;
            } else {
                break;
            }
        }
        return true;
    }

    bool parseScriptStep(Step *step, const QString &saveAs)
    {
        step->type = Step::Type::Script;
        step->saveAs = saveAs;
        if (!parseOnFail(&step->continueOnFail))
            return false;
        if (!readString(&step->code, QObject::tr("脚本代码")))
            return false;
        return parseOnFail(&step->continueOnFail);
    }

    bool parseCallStep(Step *step, const QString &saveAs)
    {
        step->type = Step::Type::Call;
        step->saveAs = saveAs;
        if (!readIdentOrString(&step->flow, QObject::tr("子流程编号")))
            return false;
        if (consumeSymbol(QStringLiteral("("))) {
            if (!consumeSymbol(QStringLiteral(")"))) {
                for (;;) {
                    QString argName, argVal;
                    if (!readIdent(&argName, QObject::tr("参数名")))
                        return false;
                    if (!expectSymbol(QStringLiteral("=")))
                        return false;
                    if (!readScalar(&argVal))
                        return false;
                    step->callArgs.append({argName, argVal});
                    if (consumeSymbol(QStringLiteral(","))) {
                        if (peekSymbol(QStringLiteral(")"))) { next(); break; }
                        continue;
                    }
                    if (!expectSymbol(QStringLiteral(")")))
                        return false;
                    break;
                }
            }
        }
        return parseOnFail(&step->continueOnFail);
    }

    bool parseIfStep(Step *step)
    {
        step->type = Step::Type::If;
        if (peek().kind == Token::Kind::Expr) {
            step->expression = next().text;
        } else {
            if (consumeIdent(QStringLiteral("var"))) {
                if (!readIdent(&step->variable, QObject::tr("变量名")))
                    return false;
            }
            if (!parseCheck(&step->extract, &step->condition))
                return false;
        }
        if (!expectSymbol(QStringLiteral("{")))
            return false;
        if (!parseBlock(step->thenSteps))
            return false;
        if (consumeIdent(QStringLiteral("else"))) {
            if (consumeIdent(QStringLiteral("if"))) {
                Step nested;
                if (!parseIfStep(&nested))
                    return false;
                step->elseSteps.push_back(std::move(nested));
            } else {
                if (!expectSymbol(QStringLiteral("{")))
                    return false;
                if (!parseBlock(step->elseSteps))
                    return false;
            }
        }
        return true;
    }

    bool parseStep(Step *step)
    {
        if (consumeSymbol(QStringLiteral("@"))) {
            if (!readIdentOrString(&step->id, QObject::tr("步骤备注名")))
                return false;
        }

        // 左值赋值前缀：
        //   VAR = wait ... / call ... / run ... / http ... / script ... / calc "..." / "..."
        //   OUT, CODE = run ... / http ...
        if (peek().kind == Token::Kind::Ident
            && (peekSymbol(QStringLiteral("="), 1)
                || (peekSymbol(QStringLiteral(","), 1) && peek(2).kind == Token::Kind::Ident && peekSymbol(QStringLiteral("="), 3)))) {
            const QString first = next().text;
            QString second;
            if (consumeSymbol(QStringLiteral(",")))
                second = next().text;
            next();  // '='
            const QString saveAs = first == QLatin1String("_") ? QString() : first;
            if (consumeIdent(QStringLiteral("wait"))) {
                if (!second.isEmpty())
                    return fail(peek().line, QObject::tr("wait 语句只能赋值给一个变量"));
                return parseWaitStep(step, saveAs);
            }
            if (consumeIdent(QStringLiteral("call"))) {
                if (!second.isEmpty())
                    return fail(peek().line, QObject::tr("call 语句只能赋值给一个变量"));
                return parseCallStep(step, saveAs);
            }
            if (consumeIdent(QStringLiteral("run")))
                return parseRunStep(step, saveAs, second);
            if (consumeIdent(QStringLiteral("http")))
                return parseHttpStep(step, saveAs, second);
            if (consumeIdent(QStringLiteral("script"))) {
                if (!second.isEmpty())
                    return fail(peek().line, QObject::tr("script 语句只能赋值给一个变量"));
                return parseScriptStep(step, saveAs);
            }
            if (!second.isEmpty())
                return fail(peek().line, QObject::tr("普通赋值只能赋值给一个变量"));
            step->type = Step::Type::Set;
            step->variable = first;
            if (consumeIdent(QStringLiteral("calc"))) {
                step->calc = true;
                return readString(&step->value, QObject::tr("表达式"));
            }
            return readScalar(&step->value);
        }

        const Token &kw = peek();
        if (consumeIdent(QStringLiteral("wait")))
            return parseWaitStep(step, QString());
        if (consumeIdent(QStringLiteral("call")))
            return parseCallStep(step, QString());
        if (consumeIdent(QStringLiteral("run")))
            return parseRunStep(step, QString(), QString());
        if (consumeIdent(QStringLiteral("http")))
            return parseHttpStep(step, QString(), QString());
        if (consumeIdent(QStringLiteral("script")))
            return parseScriptStep(step, QString());

        if (consumeIdent(QStringLiteral("send"))) {
            step->type = Step::Type::Send;
            if (consumeIdent(QStringLiteral("cmd"))) {
                return readString(&step->command, QObject::tr("指令编号"));
            }
            if (consumeIdent(QStringLiteral("hex"))) {
                step->inlineCommand.format = Command::Format::Hex;
                return readString(&step->inlineCommand.content, QObject::tr("十六进制内容"));
            }
            step->inlineCommand.format = Command::Format::Text;
            step->inlineCommand.lineEnding = "\r\n";
            if (!readString(&step->inlineCommand.content, QObject::tr("发送内容")))
                return false;
            if (consumeIdent(QStringLiteral("ending"))) {
                QString ending;
                if (!readString(&ending, QObject::tr("行尾")))
                    return false;
                step->inlineCommand.lineEnding = ending.toLatin1();
            }
            return true;
        }

        if (consumeIdent(QStringLiteral("channel_send"))) {
            step->type = Step::Type::ChannelSend;
            if (!readIdent(&step->channelAction, QObject::tr("通道发送动作")))
                return false;
            if (consumeIdent(QStringLiteral("profile"))) {
                if (!readString(&step->channelProfile, QObject::tr("发送配置编号")))
                    return false;
            }
            return true;
        }

        if (consumeIdent(QStringLiteral("delay"))) {
            step->type = Step::Type::Delay;
            return readDurationMs(&step->ms, QObject::tr("延时时长"));
        }

        if (consumeIdent(QStringLiteral("if")))
            return parseIfStep(step);

        if (consumeIdent(QStringLiteral("while"))) {
            step->type = Step::Type::Repeat;
            step->whileMode = true;
            if (peek().kind == Token::Kind::Expr) {
                step->expression = next().text;
            } else {
                if (consumeIdent(QStringLiteral("var"))) {
                    if (!readIdent(&step->variable, QObject::tr("变量名")))
                        return false;
                }
                if (!parseCheck(&step->extract, &step->condition))
                    return false;
            }
            if (consumeIdent(QStringLiteral("max"))) {
                if (!readInt(&step->times, QObject::tr("最大循环次数")))
                    return false;
            }
            if (!expectSymbol(QStringLiteral("{")))
                return false;
            return parseBlock(step->repeatSteps);
        }

        if (consumeIdent(QStringLiteral("repeat"))) {
            step->type = Step::Type::Repeat;
            if (peek().kind == Token::Kind::Number) {
                if (!readInt(&step->times, QObject::tr("循环次数")))
                    return false;
            }
            if (consumeIdent(QStringLiteral("until"))) {
                step->hasUntil = true;
                if (peek().kind == Token::Kind::Expr) {
                    step->expression = next().text;
                } else {
                    if (consumeIdent(QStringLiteral("var"))) {
                        if (!readIdent(&step->variable, QObject::tr("变量名")))
                            return false;
                    }
                    if (!parseCheck(&step->extract, &step->condition))
                        return false;
                }
            }
            if (!expectSymbol(QStringLiteral("{")))
                return false;
            return parseBlock(step->repeatSteps);
        }

        if (consumeIdent(QStringLiteral("break"))) {
            step->type = Step::Type::Break;
            return true;
        }

        if (consumeIdent(QStringLiteral("continue"))) {
            step->type = Step::Type::Continue;
            return true;
        }

        if (consumeIdent(QStringLiteral("goto"))) {
            step->type = Step::Type::Goto;
            return readIdentOrString(&step->gotoTarget, QObject::tr("跳转目标"));
        }

        if (consumeIdent(QStringLiteral("log"))) {
            step->type = Step::Type::Log;
            if (!readString(&step->message, QObject::tr("日志内容")))
                return false;
            if (consumeIdent(QStringLiteral("level"))) {
                if (!readString(&step->level, QObject::tr("日志颜色")))
                    return false;
            }
            return true;
        }

        if (consumeIdent(QStringLiteral("return"))) {
            step->type = Step::Type::Return;
            if (consumeIdent(QStringLiteral("ok")) || consumeIdent(QStringLiteral("success")))
                step->success = true;
            else if (consumeIdent(QStringLiteral("fail")))
                step->success = false;
            else
                return fail(peek().line, QObject::tr("return 后应写 ok 或 fail"));
            if (peek().kind == Token::Kind::String)
                step->message = next().text;
            if (consumeIdent(QStringLiteral("value"))) {
                if (!readScalar(&step->value))
                    return false;
            }
            return true;
        }

        if (consumeIdent(QStringLiteral("transfer"))) {
            step->type = Step::Type::Transfer;
            if (consumeIdent(QStringLiteral("name")))
                step->fileBy = FileStore::Match::Name;
            else if (consumeIdent(QStringLiteral("tag")))
                step->fileBy = FileStore::Match::Tag;
            if (!readString(&step->file, QObject::tr("文件名或标签")))
                return false;
            if (consumeIdent(QStringLiteral("with"))) {
                step->ownTransferOptions = true;
                if (!parseTransferOptions(&step->transferOptions))
                    return false;
            }
            return parseOnFail(&step->continueOnFail);
        }

        if (consumeIdent(QStringLiteral("sound"))) {
            step->type = Step::Type::Sound;
            if (!readString(&step->sound, QObject::tr("提示音名称")))
                return false;
            if (consumeIdent(QStringLiteral("duration"))) {
                if (!readDurationMs(&step->durationMs, QObject::tr("播放时长")))
                    return false;
            }
            return true;
        }

        if (consumeIdent(QStringLiteral("notify"))) {
            step->type = Step::Type::Notify;
            if (!readString(&step->message, QObject::tr("提示内容")))
                return false;
            if (consumeIdent(QStringLiteral("wait")))
                step->waitForUser = true;
            return true;
        }

        if (consumeIdent(QStringLiteral("record"))) {
            step->type = Step::Type::Record;
            if (!readString(&step->file, QObject::tr("表格文件名")))
                return false;
            if (!expectSymbol(QStringLiteral("{")))
                return false;
            if (!consumeSymbol(QStringLiteral("}"))) {
                for (;;) {
                    QString col, val;
                    if (!readString(&col, QObject::tr("列名"))) return false;
                    if (!expectSymbol(QStringLiteral("="))) return false;
                    if (!readString(&val, QObject::tr("列值"))) return false;
                    step->columns.append({col, val});
                    if (consumeSymbol(QStringLiteral(","))) {
                        if (peekSymbol(QStringLiteral("}"))) { next(); break; }
                        continue;
                    }
                    if (!expectSymbol(QStringLiteral("}"))) return false;
                    break;
                }
            }
            for (;;) {
                if (consumeIdent(QStringLiteral("no_time")))
                    step->recordTime = false;
                else if (peekIdent(QStringLiteral("on_fail"))) {
                    if (!parseOnFail(&step->continueOnFail)) return false;
                } else {
                    break;
                }
            }
            return true;
        }

        return fail(kw.line, QObject::tr("无法识别的语句「%1」").arg(kw.text));
    }

    QString m_src;
    QList<Token> m_tokens;
    int m_pos = 0;
    QString m_error;
    int m_errorLine = 0;
};

} // namespace

QString format(const Flow &flow)
{
    QString head = QStringLiteral("flow %1").arg(isValidVariableName(flow.id) ? flow.id : quote(flow.id));
    if (!flow.name.isEmpty() && flow.name != flow.id)
        head += QLatin1Char(' ') + quote(flow.name);
    if (!flow.params.isEmpty()) {
        QStringList ps;
        for (const auto &[pName, def] : flow.params) {
            ps.append(def.isEmpty() ? pName : QStringLiteral("%1 = %2").arg(pName, quote(def)));
        }
        head += QStringLiteral(" (%1)").arg(ps.join(QStringLiteral(", ")));
    }
    head += QStringLiteral(" {");

    QStringList lines{head};
    for (const auto &[lName, init] : flow.locals) {
        lines.append(init.isEmpty() ? QStringLiteral("    local %1").arg(lName)
                                    : QStringLiteral("    local %1 = %2").arg(lName, quote(init)));
    }
    if (!flow.locals.isEmpty() && !flow.steps.empty())
        lines.append(QString());
    formatSteps(flow.steps, 1, lines);
    lines.append(QStringLiteral("}"));
    return lines.join(QLatin1Char('\n'));
}

bool parse(const QString &code, Flow *out, QString *error, int *errorLine)
{
    Parser parser(code);
    Flow flow;
    if (!parser.parseFlow(&flow)) {
        if (error) *error = parser.error();
        if (errorLine) *errorLine = parser.errorLine();
        return false;
    }
    if (out)
        *out = std::move(flow);
    return true;
}

} // namespace Automation::FlowCode
