#include "automation/flowcode.h"
#include "automation/automationstore.h"

#include <type_traits>
#include <QJsonObject>
#include <QObject>
#include <QStringList>

#include <cmath>

// 流程代码视图：代码文本 → Flow(词法 + 语法解析)。排版在 flowcode_format.cpp
namespace Automation::FlowCode {

namespace {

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

        while (peekIdent(QStringLiteral("local")) || peekIdent(QStringLiteral("var")) || peekIdent(QStringLiteral("inputs"))) {
            if (consumeIdent(QStringLiteral("inputs"))) {
                if (flow.runInputs)
                    return fail(peek().line, QObject::tr("一个流程只能有一个 inputs 块"));
                if (!readRunInputs(flow))
                    return false;
                continue;
            }
            if (peek().text == QLatin1String("var")) {
                // var NAME = "值" [ask] [label "说明"] [choices("A", "B")]：方案变量
                const int line = next().line;
                VariableDecl decl;
                if (!readIdent(&decl.name, QObject::tr("变量名")))
                    return false;
                if (consumeSymbol(QStringLiteral("="))) {
                    if (!readScalar(&decl.value))
                        return false;
                }
                if (!readInputAttributes(decl, line))
                    return false;
                for (const VariableDecl &other : std::as_const(flow.variables)) {
                    if (other.name == decl.name)
                        return fail(line, QObject::tr("变量 %1 重复声明").arg(decl.name));
                }
                if (!decl.choicesScript.isEmpty() && (!decl.choicesFrom.isEmpty() || !decl.choices.isEmpty()))
                    return fail(line, QObject::tr("choices_js 和 choices 只能写一种"));
                if (!decl.allowCustom && decl.choicesFrom == QLatin1String("checksumModels") && !decl.value.isEmpty()
                    && !choiceSourceValues(decl.choicesFrom).contains(decl.value))
                    return fail(line, QObject::tr("变量 %1 的值「%2」不在可选值中").arg(decl.name, decl.value));
                if (!decl.allowCustom && !decl.choices.isEmpty() && !decl.value.isEmpty() && !decl.choices.contains(decl.value))
                    return fail(line, QObject::tr("变量 %1 的值「%2」不在可选值中").arg(decl.name, decl.value));
                flow.variables.append(decl);
                continue;
            }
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

        // 正常步骤，最后可以跟一个 cleanup { ... }：失败、超时或被停止时执行的收尾步骤
        while (!peekSymbol(QStringLiteral("}"))) {
            if (peek().kind == Token::Kind::Eof)
                return fail(peek().line, QObject::tr("缺少结束括号「}」"));
            if (peekIdent(QStringLiteral("cleanup")) && peekSymbol(QStringLiteral("{"), 1)) {
                const int line = next().line;
                next();  // '{'
                if (!flow.cleanup.empty())
                    return fail(line, QObject::tr("一个流程只能有一个 cleanup 收尾块"));
                if (!parseBlock(flow.cleanup))
                    return false;
                if (flow.cleanup.empty())
                    return fail(line, QObject::tr("cleanup 收尾块里没有步骤"));
                if (!peekSymbol(QStringLiteral("}")))
                    return fail(peek().line, QObject::tr("cleanup 收尾块要写在流程的最后"));
                continue;
            }
            Step step;
            if (!parseStep(&step))
                return false;
            flow.steps.push_back(std::move(step));
        }
        next();  // '}'
        if (peek().kind != Token::Kind::Eof)
            return fail(peek().line, QObject::tr("流程结束括号后存在多余内容「%1」").arg(peek().text));

        // 复用引擎的 Flow::fromJson 做完整的字段合法性校验
        QString validationError;
        Flow validated;
        if (!Flow::fromJson(flow.toJson(), validated, &validationError))
            return fail(1, validationError);
        for (const VariableDecl &decl : std::as_const(flow.variables)) {
            if (flow.paramNames().contains(decl.name) || flow.localNames().contains(decl.name))
                return fail(1, QObject::tr("变量 %1 已是参数或局部变量，不能再用 var 声明").arg(decl.name));
        }
        validated.variables = flow.variables;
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

    template <typename Input>
    bool readInputAttributes(Input &input, int line)
    {
        while (true) {
            if (consumeIdent(QStringLiteral("ask"))) {
                input.ask = true;
            } else if (consumeIdent(QStringLiteral("label"))) {
                if (!readScalar(&input.label))
                    return false;
            } else if (std::is_same_v<Input, VariableDecl> && consumeIdent(QStringLiteral("nocase"))) {
                input.caseSensitive = false;
            } else if (consumeIdent(QStringLiteral("allow_custom"))) {
                input.allowCustom = true;
            } else if (consumeIdent(QStringLiteral("choices_js"))) {
                if (!readString(&input.choicesScript, QObject::tr("候选值表达式")))
                    return false;
                if (input.choicesScript.trimmed().isEmpty())
                    return fail(line, QObject::tr("choices_js 需要非空的 JavaScript"));
            } else if (consumeIdent(QStringLiteral("choices"))) {
                if (!expectSymbol(QStringLiteral("(")))
                    return false;
                if (peek().kind == Token::Kind::Ident) {
                    // choices(checksum_models)：可选值由程序生成
                    const Token source = next();
                    input.choicesFrom = choiceSourceFromCodeName(source.text);
                    if (input.choicesFrom.isEmpty())
                        return fail(source.line, QObject::tr("不认识的可选值来源 %1(可写 checksum_models 全部校验模型、file_folders 文件区的文件夹)").arg(source.text));
                    if (!expectSymbol(QStringLiteral(")")))
                        return false;
                    continue;
                }
                while (!consumeSymbol(QStringLiteral(")"))) {
                    QString choice;
                    if (!readScalar(&choice))
                        return false;
                    if (!choice.isEmpty() && !input.choices.contains(choice))
                        input.choices.append(choice);
                    if (!consumeSymbol(QStringLiteral(","))) {
                        if (!expectSymbol(QStringLiteral(")")))
                            return false;
                        break;
                    }
                }
            } else {
                break;
            }
        }
        return true;
    }

    bool readRunInputs(Flow &flow)
    {
        if (!expectSymbol(QStringLiteral("{")))
            return false;
        flow.runInputs.emplace();
        while (!consumeSymbol(QStringLiteral("}"))) {
            const int line = peek().line;
            QString name;
            if (!expectIdent(QStringLiteral("input")) || !readIdent(&name, QObject::tr("运行参数名")))
                return false;
            if (flow.runInputs->contains(name))
                return fail(line, QObject::tr("运行参数 %1 重复声明").arg(name));
            VariableInput input;
            input.ask = true;
            if (!readInputAttributes(input, line))
                return false;
            while (peekIdent(QStringLiteral("min")) || peekIdent(QStringLiteral("max"))) {
                const bool minimum = next().text == QLatin1String("min");
                QString text;
                if (!readScalar(&text))
                    return false;
                bool ok = false;
                const double value = text.toDouble(&ok);
                if (!ok || !std::isfinite(value))
                    return fail(line, QObject::tr("运行参数 %1 的范围必须为数字").arg(name));
                (minimum ? input.min : input.max) = value;
            }
            if (!input.choicesScript.isEmpty() && (!input.choicesFrom.isEmpty() || !input.choices.isEmpty()))
                return fail(line, QObject::tr("choices_js 和 choices 只能写一种"));
            flow.runInputs->insert(name, input);
        }
        return true;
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

    // 一组条件：条件 [and 条件 ...] 或 条件 [or 条件 ...]。allowVariable：每个条件前可写 var 变量名
    bool parseChecks(Step *step, bool allowVariable)
    {
        QString joiner;
        int count = 0;
        for (;;) {
            Check check;
            if (allowVariable && consumeIdent(QStringLiteral("var"))) {
                if (!readIdent(&check.variable, QObject::tr("变量名")))
                    return false;
            }
            if (!parseCheck(&check.extract, &check.condition))
                return false;
            if (++count > Step::kMaxChecks)
                return fail(peek().line, QObject::tr("一组条件最多 %1 个").arg(Step::kMaxChecks));
            if (count == 1) {
                step->variable = check.variable;
                step->extract = check.extract;
                step->condition = check.condition;
            } else {
                step->moreChecks.push_back(std::move(check));
            }
            QString word;
            if (peekIdent(QStringLiteral("and")))
                word = QStringLiteral("and");
            else if (peekIdent(QStringLiteral("or")))
                word = QStringLiteral("or");
            else
                break;
            if (!joiner.isEmpty() && word != joiner)
                return fail(peek().line, QObject::tr("同一组条件里 and 和 or 不能混用，请改用嵌套的判断"));
            next();
            joiner = word;
        }
        step->anyCheck = joiner == QLatin1String("or");
        return true;
    }

    // 文件查找范围(#13)：in "文件夹" [subfolders] [newest] [refresh] [no_download]，任意顺序。
    // 认出一项 *handled 为 true；出错返回 false
    bool parseFileScopeOption(Step *step, bool *handled)
    {
        *handled = true;
        if (consumeIdent(QStringLiteral("in"))) {
            step->fileScoped = true;
            return readString(&step->fileFolder, QObject::tr("文件夹"));
        }
        if (consumeIdent(QStringLiteral("subfolders"))) {
            step->fileSubfolders = true;
            return true;
        }
        if (consumeIdent(QStringLiteral("newest"))) {
            step->fileNewest = true;
            return true;
        }
        if (consumeIdent(QStringLiteral("refresh"))) {
            step->fileRefresh = true;
            return true;
        }
        if (consumeIdent(QStringLiteral("no_download"))) {
            step->fileDownload = false;
            return true;
        }
        *handled = false;
        return true;
    }

    // 文件操作(#13)：
    //   file tag "${F}" [set "a"]… [remove "旧"] [remove_prefix "CRC:"] [add "CRC:${CRC}"] [clear] [on_conflict fail|skip|move]
    //   file move "X" to "文件夹" / file rename "X" to "新名称" / file favorite|unfavorite|remove "X"
    //   ID = file import "D:/out/app.bin" to "文件夹" / file upload "log.csv" to "在线文件夹" / file sync "文件夹" [subfolders]
    //   通用：查找范围(in … subfolders newest refresh no_download)、import_to "文件夹"、on_fail continue
    bool parseFileStep(Step *step, const QString &saveAs)
    {
        step->type = Step::Type::File;
        step->saveAs = saveAs;
        const int line = peek().line;
        if (!readIdent(&step->fileAction, QObject::tr("文件操作")))
            return false;
        if (!Step::fileActions().contains(step->fileAction))
            return fail(line, QObject::tr("文件操作只能是 %1").arg(Step::fileActions().join(QStringLiteral("、"))));
        const QString action = step->fileAction;
        const bool sync = action == QLatin1String("sync");
        if (!readString(sync ? &step->fileTo : &step->file, sync ? QObject::tr("文件夹") : QObject::tr("文件")))
            return false;
        bool clear = false;
        bool hasTo = false;
        for (;;) {
            QString text;
            bool handled = false;
            if (!sync) {
                if (!parseFileScopeOption(step, &handled))
                    return false;
                if (handled)
                    continue;
            } else if (consumeIdent(QStringLiteral("subfolders"))) {
                step->fileSubfolders = true;
                continue;
            }
            if (!sync && consumeIdent(QStringLiteral("to"))) {
                hasTo = true;
                if (!readString(&step->fileTo, action == QLatin1String("rename") ? QObject::tr("新名称") : QObject::tr("目标文件夹")))
                    return false;
            } else if (consumeIdent(QStringLiteral("import_to"))) {
                step->hasFileImportTo = true;
                if (!readString(&step->fileImportTo, QObject::tr("导入到的文件夹")))
                    return false;
            } else if (consumeIdent(QStringLiteral("add"))) {
                if (!readString(&text, QObject::tr("要添加的标签")))
                    return false;
                step->tagsAdd.append(text);
            } else if (consumeIdent(QStringLiteral("set"))) {
                if (!readString(&text, QObject::tr("标签")))
                    return false;
                step->tagsSet.append(text);
            } else if (consumeIdent(QStringLiteral("clear"))) {
                clear = true;
            } else if (consumeIdent(QStringLiteral("remove"))) {
                if (!readString(&text, QObject::tr("要移除的标签")))
                    return false;
                step->tagsRemove.append(text);
            } else if (consumeIdent(QStringLiteral("remove_prefix"))) {
                if (!readString(&step->tagRemovePrefix, QObject::tr("要移除的标签前缀")))
                    return false;
            } else if (consumeIdent(QStringLiteral("on_conflict"))) {
                if (consumeIdent(QStringLiteral("fail")))
                    step->tagConflict = Step::TagConflict::Fail;
                else if (consumeIdent(QStringLiteral("skip")))
                    step->tagConflict = Step::TagConflict::Skip;
                else if (consumeIdent(QStringLiteral("move")))
                    step->tagConflict = Step::TagConflict::Move;
                else if (consumeIdent(QStringLiteral("suffix")))
                    step->tagConflict = Step::TagConflict::Suffix;
                else
                    return fail(peek().line, QObject::tr("on_conflict 后只能写 fail、skip、move 或 suffix"));
            } else if (peekIdent(QStringLiteral("on_fail"))) {
                if (!parseOnFail(&step->continueOnFail))
                    return false;
            } else {
                break;
            }
        }
        const bool tagging = !step->tagsAdd.isEmpty() || !step->tagsRemove.isEmpty() || !step->tagRemovePrefix.isEmpty()
                             || !step->tagsSet.isEmpty() || clear;
        if (action == QLatin1String("tag") && !tagging)
            return fail(line, QObject::tr("file tag 至少要写 add、remove、remove_prefix、set 或 clear 中的一项"));
        if (action != QLatin1String("tag") && tagging)
            return fail(line, QObject::tr("add、remove、remove_prefix、set、clear 只用于 file tag"));
        if (clear && !step->tagsSet.isEmpty())
            return fail(line, QObject::tr("clear(清空全部标签)不能与 set 同时使用"));
        const bool needsTo = action == QLatin1String("move") || action == QLatin1String("rename")
                             || action == QLatin1String("import") || action == QLatin1String("upload");
        if (needsTo && !hasTo)
            return fail(line, action == QLatin1String("rename") ? QObject::tr("file rename 须写 to \"新名称\"")
                                                                 : QObject::tr("file %1 须写 to \"目标文件夹\"(顶层写 to \"\")").arg(action));
        if (action == QLatin1String("rename") && step->fileTo.isEmpty())
            return fail(line, QObject::tr("新名称不能为空"));
        if (action == QLatin1String("upload") && step->fileTo.isEmpty())
            return fail(line, QObject::tr("file upload 须写要上传到的在线文件夹"));
        if (sync && step->fileTo.isEmpty())
            return fail(line, QObject::tr("file sync 须写要同步的文件夹"));
        if (!needsTo && !sync && hasTo)
            return fail(line, QObject::tr("to 只用于 move、rename、import、upload"));
        return sync || checkFileScope(*step);
    }

    bool checkFileScope(const Step &step)
    {
        if (step.fileSubfolders && !step.fileScoped)
            return fail(peek().line, QObject::tr("subfolders 须与 in \"文件夹\" 一起使用"));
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

    // (键 = 值, ...)：值可以是字符串、数字、true / false。读成 JSON 对象，交给对应的 fromJson 检查
    bool parseKeyValues(QJsonObject *obj, const QString &what)
    {
        if (!expectSymbol(QStringLiteral("(")))
            return false;
        if (consumeSymbol(QStringLiteral(")")))
            return true;
        for (;;) {
            QString key;
            if (!readIdent(&key, what))
                return false;
            if (!expectSymbol(QStringLiteral("=")))
                return false;
            const Token &valTok = peek();
            if (valTok.kind == Token::Kind::String) {
                obj->insert(key, next().text);
            } else if (valTok.kind == Token::Kind::Number) {
                bool ok = false;
                const QString raw = next().text;
                const double num = raw.toDouble(&ok);
                obj->insert(key, ok ? QJsonValue(num) : QJsonValue(raw));
            } else if (valTok.kind == Token::Kind::Ident
                       && (valTok.text == QLatin1String("true") || valTok.text == QLatin1String("false"))) {
                obj->insert(key, next().text == QLatin1String("true"));
            } else {
                return fail(valTok.line, QObject::tr("「%1」的值格式不正确").arg(key));
            }
            if (consumeSymbol(QStringLiteral(","))) {
                if (peekSymbol(QStringLiteral(")"))) { next(); break; }
                continue;
            }
            if (!expectSymbol(QStringLiteral(")")))
                return false;
            break;
        }
        return true;
    }

    // checksum file [name|tag] "固件" | path "…" | hex "…" | text "…"
    //   [model "CRC-16/MODBUS" | spec(width=16, poly="0x8005", …)] [range(start=0, end=100, excludeTail=4)]
    //   [output hex|dec|bin] [order big|little] [prefix] [lowercase] [expect "…"] [on_fail continue]
    // 先拼成 JSON 再交给 Step::fromJson，检查规则跟 JSON 配置完全一样
    bool parseChecksumStep(Step *step, const QString &saveAs, const QString &sizeAs)
    {
        const int line = peek().line;
        QJsonObject json{{QStringLiteral("type"), QStringLiteral("checksum")}};
        QString source;
        if (!readIdent(&source, QObject::tr("输入来源(file、path、hex、text)")))
            return false;
        if (source != QLatin1String("file") && source != QLatin1String("path") && source != QLatin1String("hex")
            && source != QLatin1String("text"))
            return fail(line, QObject::tr("checksum 后应写输入来源 file、path、hex 或 text"));
        if (source == QLatin1String("file")) {
            if (consumeIdent(QStringLiteral("name")))
                json.insert(QStringLiteral("fileBy"), QStringLiteral("name"));
            else if (consumeIdent(QStringLiteral("tag")))
                json.insert(QStringLiteral("fileBy"), QStringLiteral("tag"));
        }
        QString input;
        if (!readString(&input, QObject::tr("校验输入")))
            return false;
        json.insert(source, input);
        QJsonObject output;
        Step scope;
        for (;;) {
            bool handled = false;
            if (source == QLatin1String("file") && !parseFileScopeOption(&scope, &handled))
                return false;
            if (handled)
                continue;
            if (consumeIdent(QStringLiteral("model"))) {
                QString model;
                if (!readString(&model, QObject::tr("校验模型")))
                    return false;
                json.insert(QStringLiteral("model"), model);
            } else if (consumeIdent(QStringLiteral("spec"))) {
                QJsonObject spec;
                if (!parseKeyValues(&spec, QObject::tr("CRC 参数名")))
                    return false;
                json.insert(QStringLiteral("spec"), spec);
            } else if (consumeIdent(QStringLiteral("range"))) {
                QJsonObject range;
                if (!parseKeyValues(&range, QObject::tr("字节区间参数名")))
                    return false;
                json.insert(QStringLiteral("range"), range);
            } else if (consumeIdent(QStringLiteral("output"))) {
                QString base;
                if (!readIdent(&base, QObject::tr("输出进制(hex、dec、bin)")))
                    return false;
                output.insert(QStringLiteral("base"), base);
            } else if (consumeIdent(QStringLiteral("order"))) {
                QString order;
                if (!readIdent(&order, QObject::tr("字节序(big、little)")))
                    return false;
                output.insert(QStringLiteral("order"), order);
            } else if (consumeIdent(QStringLiteral("prefix"))) {
                output.insert(QStringLiteral("prefix"), true);
            } else if (consumeIdent(QStringLiteral("lowercase"))) {
                output.insert(QStringLiteral("uppercase"), false);
            } else if (consumeIdent(QStringLiteral("expect"))) {
                QString expect;
                if (!readString(&expect, QObject::tr("期望值")))
                    return false;
                json.insert(QStringLiteral("expect"), expect);
            } else if (peekIdent(QStringLiteral("on_fail"))) {
                bool continueOnFail = false;
                if (!parseOnFail(&continueOnFail))
                    return false;
                json.insert(QStringLiteral("onFail"), continueOnFail ? QStringLiteral("continue") : QStringLiteral("fail"));
            } else {
                break;
            }
        }
        if (!output.isEmpty())
            json.insert(QStringLiteral("output"), output);
        if (!saveAs.isEmpty())
            json.insert(QStringLiteral("saveAs"), saveAs);
        if (!sizeAs.isEmpty())
            json.insert(QStringLiteral("sizeAs"), sizeAs);
        const QString id = step->id;
        QString error;
        if (!Step::fromJson(json, *step, QString(), &error)) {
            // fromJson 出错信息前面带「(checksum)：」，代码视图里已经标了行号，去掉
            const qsizetype colon = error.indexOf(QStringLiteral("："));
            return fail(line, colon >= 0 && error.startsWith(QLatin1Char('(')) ? error.mid(colon + 1) : error);
        }
        step->id = id;
        step->fileScoped = scope.fileScoped;
        step->fileFolder = scope.fileFolder;
        step->fileSubfolders = scope.fileSubfolders;
        step->fileNewest = scope.fileNewest;
        step->fileRefresh = scope.fileRefresh;
        step->fileDownload = scope.fileDownload;
        return checkFileScope(*step);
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
            if (!parseChecks(step, false))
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

    // [VAR =] modbus "W06 40101 ${x}" [timeout 3s] [on_fail continue]
    bool parseModbusStep(Step *step, const QString &saveAs)
    {
        step->type = Step::Type::Modbus;
        step->saveAs = saveAs;
        step->timeoutMs = Step::kDefaultModbusTimeoutMs;
        const int line = peek().line;
        if (!readString(&step->modbusRequest, QObject::tr("Modbus 命令")))
            return false;
        step->modbusRequest = step->modbusRequest.trimmed();
        QString problem;
        if (!Step::checkModbusRequest(step->modbusRequest, &problem))
            return fail(line, problem);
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
        if (!parseArgs(&step->callArgs))
            return false;
        return parseOnFail(&step->continueOnFail);
    }

    // 可选的 (名字 = 值, ...)
    bool parseArgs(QList<QPair<QString, QString>> *args)
    {
        if (!consumeSymbol(QStringLiteral("(")))
            return true;
        if (consumeSymbol(QStringLiteral(")")))
            return true;
        for (;;) {
            QString argName, argVal;
            if (!readIdent(&argName, QObject::tr("参数名")))
                return false;
            if (!expectSymbol(QStringLiteral("=")))
                return false;
            if (!readScalar(&argVal))
                return false;
            args->append({argName, argVal});
            if (consumeSymbol(QStringLiteral(","))) {
                if (peekSymbol(QStringLiteral(")"))) { next(); break; }
                continue;
            }
            if (!expectSymbol(QStringLiteral(")")))
                return false;
            break;
        }
        return true;
    }

    // ext "acme.readReg"(address = 1, mode = "RTU") on_fail continue
    bool parseExtensionStep(Step *step, const QString &saveAs)
    {
        step->type = Step::Type::Extension;
        step->saveAs = saveAs;
        if (!readString(&step->extensionStep, QObject::tr("扩展步骤类型")))
            return false;
        if (!parseArgs(&step->extensionArgs))
            return false;
        return parseOnFail(&step->continueOnFail);
    }

    bool parseIfStep(Step *step)
    {
        step->type = Step::Type::If;
        if (peek().kind == Token::Kind::Expr) {
            step->expression = next().text;
        } else {
            if (!parseChecks(step, true))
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
        //   VAR = wait ... / call ... / run ... / http ... / script ... / ext ... / calc "..." / "..."
        //   OUT, CODE = run ... / http ...；CRC, SIZE = checksum ...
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
            if (consumeIdent(QStringLiteral("checksum")))
                return parseChecksumStep(step, saveAs, second);
            if (consumeIdent(QStringLiteral("modbus"))) {
                if (!second.isEmpty())
                    return fail(peek().line, QObject::tr("modbus 语句只能赋值给一个变量"));
                return parseModbusStep(step, saveAs);
            }
            if (consumeIdent(QStringLiteral("file"))) {
                if (!second.isEmpty())
                    return fail(peek().line, QObject::tr("file 语句只能赋值给一个变量"));
                return parseFileStep(step, saveAs);
            }
            if (consumeIdent(QStringLiteral("script"))) {
                if (!second.isEmpty())
                    return fail(peek().line, QObject::tr("script 语句只能赋值给一个变量"));
                return parseScriptStep(step, saveAs);
            }
            if (consumeIdent(QStringLiteral("ext"))) {
                if (!second.isEmpty())
                    return fail(peek().line, QObject::tr("ext 语句只能赋值给一个变量"));
                return parseExtensionStep(step, saveAs);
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
        if (consumeIdent(QStringLiteral("checksum")))
            return parseChecksumStep(step, QString(), QString());
        if (consumeIdent(QStringLiteral("modbus")))
            return parseModbusStep(step, QString());
        if (consumeIdent(QStringLiteral("script")))
            return parseScriptStep(step, QString());
        if (consumeIdent(QStringLiteral("ext")))
            return parseExtensionStep(step, QString());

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
                if (!parseChecks(step, true))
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

        // foreach F in folder "固件" [filter "*.bin"] [recursive] { ... } / foreach F in dir "${BUILD_DIR}" ...
        if (consumeIdent(QStringLiteral("foreach"))) {
            step->type = Step::Type::Repeat;
            step->forEach = true;
            if (!readIdent(&step->forEachAs, QObject::tr("循环变量名")))
                return false;
            if (!consumeIdent(QStringLiteral("in")))
                return fail(peek().line, QObject::tr("foreach 的变量名后应写 in"));
            if (consumeIdent(QStringLiteral("dir")))
                step->forEachDisk = true;
            else if (!consumeIdent(QStringLiteral("folder")))
                return fail(peek().line, QObject::tr("in 后应写 folder(文件区的文件夹)或 dir(电脑上的文件夹)"));
            if (!readString(&step->forEachFolder, QObject::tr("文件夹")))
                return false;
            for (;;) {
                if (consumeIdent(QStringLiteral("filter"))) {
                    if (!readString(&step->forEachFilter, QObject::tr("文件名过滤")))
                        return false;
                } else if (consumeIdent(QStringLiteral("recursive"))) {
                    step->forEachRecursive = true;
                } else if (consumeIdent(QStringLiteral("sort"))) {
                    if (!readIdent(&step->forEachSort, QObject::tr("排序方式")))
                        return false;
                    static const QStringList sorts{QStringLiteral("name"), QStringLiteral("name_desc"),
                                                   QStringLiteral("oldest"), QStringLiteral("newest")};
                    if (!sorts.contains(step->forEachSort))
                        return fail(peek().line, QObject::tr("sort 后只能写 name、name_desc、oldest 或 newest"));
                } else if (consumeIdent(QStringLiteral("refresh"))) {
                    if (step->forEachDisk)
                        return fail(peek().line, QObject::tr("refresh 只用于文件区的文件夹(folder)"));
                    step->fileRefresh = true;
                } else {
                    break;
                }
            }
            if (!expectSymbol(QStringLiteral("{")))
                return false;
            return parseBlock(step->repeatSteps);
        }

        if (consumeIdent(QStringLiteral("file")))
            return parseFileStep(step, QString());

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
                    if (!parseChecks(step, true))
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
            for (bool handled = true; handled;) {
                if (!parseFileScopeOption(step, &handled))
                    return false;
            }
            if (!checkFileScope(*step))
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
