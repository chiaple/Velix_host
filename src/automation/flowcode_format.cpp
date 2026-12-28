#include "automation/flowcode.h"
#include "automation/automationstore.h"

#include <QJsonObject>
#include <QStringList>

#include "automation/variables.h"

// 流程代码视图：Flow → 代码文本(排版)。解析在 flowcode_parse.cpp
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

// 文件查找范围(#13)：in "文件夹" subfolders newest refresh no_download
QString formatFileScope(const Step &step)
{
    QString text;
    if (step.fileScoped)
        text += QStringLiteral(" in ") + quote(step.fileFolder);
    if (step.fileSubfolders)
        text += QStringLiteral(" subfolders");
    if (step.fileNewest)
        text += QStringLiteral(" newest");
    if (step.fileRefresh)
        text += QStringLiteral(" refresh");
    if (!step.fileDownload)
        text += QStringLiteral(" no_download");
    return text;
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

// 一组条件：条件 and 条件 …(全部满足)或 条件 or 条件 …(任一满足)；判断变量的条件前面写 var 变量名
QString formatChecks(const Step &step)
{
    QStringList parts;
    for (const Check &check : step.checks()) {
        const QString prefix = check.variable.isEmpty() ? QString() : QStringLiteral("var %1 ").arg(check.variable);
        parts.append(prefix + formatCheck(check.extract, check.condition));
    }
    return parts.join(step.anyCheck ? QStringLiteral(" or ") : QStringLiteral(" and "));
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
                line += formatChecks(step);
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
                return formatChecks(s);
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
            if (step.forEach) {
                head += QStringLiteral("foreach %1 in %2 %3")
                            .arg(step.forEachAs, step.forEachDisk ? QStringLiteral("dir") : QStringLiteral("folder"),
                                 quote(step.forEachFolder));
                if (!step.forEachFilter.isEmpty())
                    head += QStringLiteral(" filter ") + quote(step.forEachFilter);
                if (step.forEachRecursive)
                    head += QStringLiteral(" recursive");
                if (step.forEachSort != QLatin1String("name"))
                    head += QStringLiteral(" sort ") + step.forEachSort;
                if (step.fileRefresh)
                    head += QStringLiteral(" refresh");
            } else if (step.whileMode) {
                head += QStringLiteral("while ");
                if (!step.expression.isEmpty()) {
                    head += QStringLiteral("expr(%1)").arg(step.expression);
                } else {
                    head += formatChecks(step);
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
                        head += formatChecks(step);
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
            line += QLatin1Char(' ') + quote(step.file) + formatFileScope(step);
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

        case Step::Type::Modbus: {
            QString line = prefix;
            if (!step.saveAs.isEmpty())
                line += QStringLiteral("%1 = ").arg(step.saveAs);
            line += QStringLiteral("modbus %1").arg(quote(step.modbusRequest));
            if (step.timeoutMs != Step::kDefaultModbusTimeoutMs)
                line += QStringLiteral(" timeout %1").arg(formatDuration(step.timeoutMs));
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

        case Step::Type::File: {
            const QString &action = step.fileAction;
            QString line = prefix;
            if (!step.saveAs.isEmpty())
                line += step.saveAs + QStringLiteral(" = ");
            if (action == QLatin1String("sync")) {
                line += QStringLiteral("file sync ") + quote(step.fileTo);
                if (step.fileSubfolders)
                    line += QStringLiteral(" subfolders");
            } else {
                line += QStringLiteral("file %1 %2").arg(action, quote(step.file)) + formatFileScope(step);
                if (action == QLatin1String("move") || action == QLatin1String("rename") || action == QLatin1String("import")
                    || action == QLatin1String("upload"))
                    line += QStringLiteral(" to ") + quote(step.fileTo);
            }
            if (step.hasFileImportTo)
                line += QStringLiteral(" import_to ") + quote(step.fileImportTo);
            if (action == QLatin1String("tag")) {
                for (const QString &tag : step.tagsSet)
                    line += QStringLiteral(" set ") + quote(tag);
                for (const QString &tag : step.tagsRemove)
                    line += QStringLiteral(" remove ") + quote(tag);
                if (!step.tagRemovePrefix.isEmpty())
                    line += QStringLiteral(" remove_prefix ") + quote(step.tagRemovePrefix);
                for (const QString &tag : step.tagsAdd)
                    line += QStringLiteral(" add ") + quote(tag);
                if (step.tagsSet.isEmpty() && step.tagsRemove.isEmpty() && step.tagRemovePrefix.isEmpty() && step.tagsAdd.isEmpty())
                    line += QStringLiteral(" clear");
                if (step.tagConflict == Step::TagConflict::Skip)
                    line += QStringLiteral(" on_conflict skip");
                else if (step.tagConflict == Step::TagConflict::Move)
                    line += QStringLiteral(" on_conflict move");
                else if (step.tagConflict == Step::TagConflict::Suffix)
                    line += QStringLiteral(" on_conflict suffix");
            }
            if (step.continueOnFail)
                line += QStringLiteral(" on_fail continue");
            lines.append(line);
            break;
        }

        case Step::Type::Checksum: {
            QString line = prefix;
            if (!step.saveAs.isEmpty() && !step.sizeAs.isEmpty())
                line += QStringLiteral("%1, %2 = ").arg(step.saveAs, step.sizeAs);
            else if (!step.saveAs.isEmpty())
                line += QStringLiteral("%1 = ").arg(step.saveAs);
            else if (!step.sizeAs.isEmpty())
                line += QStringLiteral("_, %1 = ").arg(step.sizeAs);
            line += QStringLiteral("checksum ");
            switch (step.checksumSource) {
            case Step::ChecksumSource::File:
                line += QStringLiteral("file ");
                if (step.fileBy != FileStore::Match::Any)
                    line += FileStore::matchKey(step.fileBy) + QLatin1Char(' ');
                line += quote(step.file) + formatFileScope(step);
                break;
            case Step::ChecksumSource::Path: line += QStringLiteral("path ") + quote(step.checksumInput); break;
            case Step::ChecksumSource::Hex: line += QStringLiteral("hex ") + quote(step.checksumInput); break;
            case Step::ChecksumSource::Text: line += QStringLiteral("text ") + quote(step.checksumInput); break;
            }
            const Checksum::Settings &cs = step.checksum;
            if (!cs.preset.isEmpty()) {
                line += QStringLiteral(" model ") + quote(cs.preset);
            } else {
                const auto hex = [](quint64 v) { return QStringLiteral("\"0x%1\"").arg(QString::number(v, 16).toUpper()); };
                line += QStringLiteral(" spec(width=%1, poly=%2, init=%3, xorOut=%4, refIn=%5, refOut=%6)")
                            .arg(cs.spec.width)
                            .arg(hex(cs.spec.poly), hex(cs.spec.init), hex(cs.spec.xorOut),
                                 cs.spec.refIn ? QStringLiteral("true") : QStringLiteral("false"),
                                 cs.spec.refOut ? QStringLiteral("true") : QStringLiteral("false"));
            }
            if (!cs.range.isWhole()) {
                QStringList parts;
                if (cs.range.start != 0)
                    parts << QStringLiteral("start=%1").arg(cs.range.start);
                if (cs.range.end >= 0)
                    parts << QStringLiteral("end=%1").arg(cs.range.end);
                if (cs.range.excludeTail != 0)
                    parts << QStringLiteral("excludeTail=%1").arg(cs.range.excludeTail);
                line += QStringLiteral(" range(%1)").arg(parts.join(QStringLiteral(", ")));
            }
            if (cs.output.base == Checksum::OutputFormat::Base::Dec)
                line += QStringLiteral(" output dec");
            else if (cs.output.base == Checksum::OutputFormat::Base::Bin)
                line += QStringLiteral(" output bin");
            if (!cs.output.bigEndian)
                line += QStringLiteral(" order little");
            if (cs.output.prefix)
                line += QStringLiteral(" prefix");
            if (!cs.output.uppercase)
                line += QStringLiteral(" lowercase");
            if (!step.expect.isEmpty())
                line += QStringLiteral(" expect ") + quote(step.expect);
            if (step.continueOnFail)
                line += QStringLiteral(" on_fail continue");
            lines.append(line);
            break;
        }

        case Step::Type::Extension: {
            QString line = prefix;
            if (!step.saveAs.isEmpty())
                line += QStringLiteral("%1 = ").arg(step.saveAs);
            line += QStringLiteral("ext %1").arg(quote(step.extensionStep));
            if (!step.extensionArgs.isEmpty()) {
                QStringList args;
                for (const auto &[name, value] : step.extensionArgs)
                    args.append(QStringLiteral("%1 = %2").arg(name, quote(value)));
                line += QStringLiteral("(%1)").arg(args.join(QStringLiteral(", ")));
            }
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

} // namespace

template <typename Input>
static void appendInputAttributes(QString &line, const Input &input)
{
    if (!input.label.isEmpty())
        line += QStringLiteral(" label %1").arg(quote(input.label));
    if (!input.choicesScript.isEmpty()) {
        line += QStringLiteral(" choices_js %1").arg(quote(input.choicesScript));
    } else if (!input.choicesFrom.isEmpty()) {
        line += QStringLiteral(" choices(%1)").arg(choiceSourceCodeName(input.choicesFrom));
    } else if (!input.choices.isEmpty()) {
        QStringList quoted;
        for (const QString &choice : input.choices)
            quoted.append(quote(choice));
        line += QStringLiteral(" choices(%1)").arg(quoted.join(QStringLiteral(", ")));
    }
    if (input.allowCustom)
        line += QStringLiteral(" allow_custom");
}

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
    for (const VariableDecl &decl : flow.variables) {
        QString line = QStringLiteral("    var %1 = %2").arg(decl.name, quote(decl.value));
        if (decl.ask)
            line += QStringLiteral(" ask");
        appendInputAttributes(line, decl);
        if (!decl.caseSensitive)
            line += QStringLiteral(" nocase");
        lines.append(line);
    }
    for (const auto &[lName, init] : flow.locals) {
        lines.append(init.isEmpty() ? QStringLiteral("    local %1").arg(lName)
                                    : QStringLiteral("    local %1 = %2").arg(lName, quote(init)));
    }
    if (flow.runInputs) {
        lines.append(QStringLiteral("    inputs {"));
        for (auto it = flow.runInputs->constBegin(); it != flow.runInputs->constEnd(); ++it) {
            QString line = QStringLiteral("        input ") + it.key();
            const VariableInput &input = it.value();
            appendInputAttributes(line, input);
            if (input.min)
                line += QStringLiteral(" min %1").arg(*input.min, 0, 'g', 17);
            if (input.max)
                line += QStringLiteral(" max %1").arg(*input.max, 0, 'g', 17);
            lines.append(line);
        }
        lines.append(QStringLiteral("    }"));
    }
    if ((flow.runInputs || !flow.locals.isEmpty() || !flow.variables.isEmpty()) && !flow.steps.empty())
        lines.append(QString());
    formatSteps(flow.steps, 1, lines);
    if (!flow.cleanup.empty()) {
        if (!flow.steps.empty() || !flow.locals.isEmpty() || !flow.variables.isEmpty())
            lines.append(QString());
        lines.append(QStringLiteral("    cleanup {"));
        formatSteps(flow.cleanup, 2, lines);
        lines.append(QStringLiteral("    }"));
    }
    lines.append(QStringLiteral("}"));
    return lines.join(QLatin1Char('\n'));
}

} // namespace Automation::FlowCode
