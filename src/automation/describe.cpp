#include "automation/describe.h"

#include <QObject>
#include <functional>
#include <QSet>
#include <QFileInfo>

#include <algorithm>

#include "data/commandstore.h"
#include "automation/variables.h"
#include "data/filestore.h"

namespace Automation {

namespace {

// 简单的正则翻成给人看的样子：「已运行 (\d+) 秒」→「已运行 N 秒」。
// 只认最常见的写法(最多一个括号取值、\s 空白、\. 这类转义、.* 任意内容)，
// 别的(字符集、或、量词……)翻不了就返回空，调用的地方照原样显示正则
QString plainPattern(const QString &pattern, bool *hasGroup)
{
    QString p = pattern;
    if (p.startsWith(QLatin1Char('^')))
        p.remove(0, 1);
    if (p.endsWith(QLatin1Char('$')) && !p.endsWith(QLatin1String("\\$")))
        p.chop(1);
    QString out;
    int groups = 0;
    for (int i = 0; i < p.size(); ++i) {
        const QChar c = p.at(i);
        if (c == QLatin1Char('\\') && i + 1 < p.size()) {
            const QChar next = p.at(i + 1);
            if (next == QLatin1Char('s')) {  // 空白：\s、\s+、\s* 都当一个空格
                i += 1;
                if (i + 1 < p.size() && (p.at(i + 1) == QLatin1Char('+') || p.at(i + 1) == QLatin1Char('*')))
                    ++i;
                if (!out.endsWith(QLatin1Char(' ')))
                    out += QLatin1Char(' ');
                continue;
            }
            if (next.isLetterOrNumber())  // \d、\w 这类出现在括号外面：翻不了
                return {};
            out += next;  // \. \: \( 这类：就是那个符号本身
            ++i;
            continue;
        }
        if (c == QLatin1Char('(')) {  // 取值的括号：里面是什么都写成 N，不能有嵌套
            if (++groups > 1 || (i + 1 < p.size() && p.at(i + 1) == QLatin1Char('?')))
                return {};
            const int close = p.indexOf(QLatin1Char(')'), i);
            if (close < 0 || p.mid(i + 1, close - i - 1).contains(QLatin1Char('(')))
                return {};
            out += QLatin1Char('N');
            i = close;
            continue;
        }
        if (c == QLatin1Char('.') && i + 1 < p.size()
            && (p.at(i + 1) == QLatin1Char('*') || p.at(i + 1) == QLatin1Char('+'))) {
            out += QStringLiteral("…");
            ++i;
            continue;
        }
        if (QStringLiteral("[]{}|?*+.^$)").contains(c))
            return {};
        out += c;
    }
    *hasGroup = groups == 1;
    return out.trimmed();
}

}  // namespace

QString stepTypeTitle(Step::Type type)
{
    switch (type) {
    case Step::Type::Send: return QObject::tr("发送");
    case Step::Type::ChannelSend: return QObject::tr("通道发送");
    case Step::Type::Wait: return QObject::tr("等待");
    case Step::Type::Delay: return QObject::tr("延时");
    case Step::Type::If: return QObject::tr("条件判断");
    case Step::Type::Log: return QObject::tr("日志");
    case Step::Type::Return: return QObject::tr("返回");
    case Step::Type::Call: return QObject::tr("调用");
    case Step::Type::Transfer: return QObject::tr("文件传输");
    case Step::Type::Sound: return QObject::tr("提示音");
    case Step::Type::Repeat: return QObject::tr("循环");
    case Step::Type::Goto: return QObject::tr("跳转");
    case Step::Type::Set: return QObject::tr("变量赋值");
    case Step::Type::Notify: return QObject::tr("弹窗提示");
    case Step::Type::Record: return QObject::tr("写入表格");
    case Step::Type::Run: return QObject::tr("执行程序");
    case Step::Type::Http: return QObject::tr("HTTP 请求");
    case Step::Type::Script: return QObject::tr("执行脚本");
    case Step::Type::Break: return QObject::tr("跳出循环");
    case Step::Type::Continue: return QObject::tr("继续循环");
    case Step::Type::Checksum: return QObject::tr("计算校验");
    case Step::Type::File: return QObject::tr("文件操作");
    case Step::Type::Extension: return QObject::tr("扩展步骤(已不再支持)");
    case Step::Type::Modbus: return QObject::tr("Modbus 读写");
    }
    return QString();
}

QStringList builtinSounds()
{
    return {QStringLiteral("done"), QStringLiteral("error"), QStringLiteral("notice"), QStringLiteral("alarm"),
            QStringLiteral("chime")};
}

QString builtinSoundTitle(const QString &sound)
{
    if (sound == QLatin1String("done"))
        return QObject::tr("完成");
    if (sound == QLatin1String("error"))
        return QObject::tr("出错");
    if (sound == QLatin1String("notice"))
        return QObject::tr("提醒");
    if (sound == QLatin1String("alarm"))
        return QObject::tr("警报");
    if (sound == QLatin1String("chime"))
        return QObject::tr("铃声");
    return QString();
}

QString describeExtract(const Extract &extract)
{
    switch (extract.mode) {
    case Extract::Mode::WholeLine:
        return QObject::tr("整行");
    case Extract::Mode::AfterKeyword:
        if (extract.position <= 0)
            return extract.keyword;  // 「INV Flash CRC」本身就说明了取的是它后面的值
        return extract.length < 0
                   ? QObject::tr("%1 后第 %2 位起").arg(extract.keyword).arg(extract.position)
                   : QObject::tr("%1 后第 %2 位起 %3 位").arg(extract.keyword).arg(extract.position).arg(extract.length);
    case Extract::Mode::Split:
        return QObject::tr("按「%1」切开第 %2 段").arg(extract.delimiter).arg(extract.index);
    case Extract::Mode::Fixed:
        return extract.length < 0 ? QObject::tr("第 %1 个字符起到行尾").arg(extract.offset)
                                  : QObject::tr("第 %1 个字符起 %2 个").arg(extract.offset).arg(extract.length);
    case Extract::Mode::Regex:
        return QObject::tr("正则 %1").arg(extract.pattern);
    case Extract::Mode::Json:
        return extract.path;
    case Extract::Mode::Channel:
        return QObject::tr("通道「%1」").arg(extract.channel);
    }
    return QString();
}

QString describeCheck(const Extract &extract, const Condition &condition)
{
    const QString subject = describeExtract(extract);
    // 目标值整个是一个变量时不加引号：界面上会显示成变量名(加了引号像是在跟 "${...}" 这几个字比)
    const QString expected = wholeVariable(condition.expected).isEmpty()
                                 ? QStringLiteral("\"%1\"").arg(condition.expected)
                                 : condition.expected;
    switch (condition.op) {
    case Condition::Op::Equal: return subject + QStringLiteral(" == ") + expected;
    case Condition::Op::NotEqual: return subject + QStringLiteral(" != ") + expected;
    case Condition::Op::Contains: return subject + QObject::tr(" 包含 ") + expected;
    case Condition::Op::NotContains: return subject + QObject::tr(" 不包含 ") + expected;
    case Condition::Op::Greater: return subject + QStringLiteral(" > ") + expected;
    case Condition::Op::Less: return subject + QStringLiteral(" < ") + expected;
    case Condition::Op::GreaterEqual: return subject + QStringLiteral(" >= ") + expected;
    case Condition::Op::LessEqual: return subject + QStringLiteral(" <= ") + expected;
    case Condition::Op::Exists: return subject + QObject::tr(" 存在");
    case Condition::Op::NotExists: return subject + QObject::tr(" 不存在");
    case Condition::Op::Regex: return subject + QObject::tr(" 匹配 ") + expected;
    }
    return subject;
}

QString describeVariableCheck(const QString &variable, const Extract &extract, const Condition &condition,
                              const QString &value)
{
    if (variable.isEmpty())
        return describeCheck(extract, condition);
    const QString name = value.isNull() ? QObject::tr("变量 %1").arg(variable)
                                        : QObject::tr("变量 %1(%2)").arg(variable, value);
    // 整个变量拿来比(取值是「整行」，最常见)：主语就是变量本身，不写「整行」免得误会成在判断设备那一行
    if (extract.mode == Extract::Mode::WholeLine) {
        const QString whole = describeExtract(extract);
        const QString check = describeCheck(extract, condition);
        if (check.startsWith(whole))
            return name + check.mid(whole.size());
    }
    return QObject::tr("%1：%2").arg(name, describeCheck(extract, condition));
}

QString describeChecks(const Step &step, const std::function<QString(const QString &)> &valueOf)
{
    const std::vector<Check> all = step.checks();
    QStringList parts;
    for (const Check &check : all) {
        const QString value = check.variable.isEmpty() || !valueOf ? QString() : valueOf(check.variable);
        parts.append(describeVariableCheck(check.variable, check.extract, check.condition, value));
    }
    if (parts.size() == 1)
        return parts.first();
    return parts.join(step.anyCheck ? QObject::tr(" 或者 ") : QObject::tr(" 并且 "));
}

QString describeRuleChecks(const Rule &rule, bool plain)
{
    auto one = [plain](const Extract &extract, const Condition &condition) {
        return plain ? describeCheckPlain(extract, condition) : describeCheck(extract, condition);
    };
    QStringList parts{one(rule.extract, rule.condition)};
    for (const Check &check : rule.moreChecks)
        parts.append(one(check.extract, check.condition));
    return parts.join(rule.anyCheck ? QObject::tr(" 或者 ") : QObject::tr(" 并且 "));
}

QStringList transferProblems(const QList<Flow> &flows, const QString &flowId, const FileStore &files,
                             const Variables &variables)
{
    // 共享变量("static": true)在加载期延迟代入，这里结合全局变量现值补齐检查；
    // 被任意流程 set/saveAs/codeAs 写入的变量以及当前流程的参数/局部变量仍在运行期才定值，跳过不查。
    QSet<QString> runtimeWritten;
    if (!variables.isEmpty()) {
        for (const Flow &f : flows) {
            const QStringList names = stepVariableNames(f);
            for (const QString &name : names)
                runtimeWritten.insert(name);
        }
    }

    QStringList problems;
    QStringList pending{flowId};
    QSet<QString> visited;
    while (!pending.isEmpty()) {
        const QString id = pending.takeFirst();
        if (visited.contains(id))
            continue;
        visited.insert(id);
        const auto flow = std::find_if(flows.cbegin(), flows.cend(), [&id](const Flow &f) { return f.id == id; });
        if (flow == flows.cend())
            continue;

        Variables resolvable;
        if (!variables.isEmpty()) {
            const QStringList params = flow->paramNames();
            const QStringList locals = flow->localNames();
            for (auto it = variables.cbegin(); it != variables.cend(); ++it) {
                if (!runtimeWritten.contains(it.key()) && !params.contains(it.key()) && !locals.contains(it.key()))
                    resolvable.insert(it.key(), it.value());
            }
        }

        std::function<void(const std::vector<Step> &)> check = [&](const std::vector<Step> &steps) {
            for (const Step &step : steps) {
                if (step.type == Step::Type::Call)
                    pending.append(step.flow);
                // 传输文件、计算校验(文件区的文件)：运行前确认文件找得到、本机有
                const bool usesFile = step.type == Step::Type::Transfer
                                      || (step.type == Step::Type::Checksum
                                          && step.checksumSource == Step::ChecksumSource::File);
                // 先刷新的(在线 / 关联目录)：运行前文件区里可能还没有，不查
                if (usesFile && !step.file.isEmpty() && !step.fileRefresh) {
                    QString target = step.file;
                    if (!resolvable.isEmpty() && hasVariable(target))
                        target = expandVariables(target, resolvable, nullptr).trimmed();
                    QString folder = step.fileFolder;
                    if (!resolvable.isEmpty() && hasVariable(folder))
                        folder = expandVariables(folder, resolvable, nullptr).trimmed();
                    if (!hasVariable(target) && !hasVariable(folder)) {
                        QString reason;
                        if (target.isEmpty()) {
                            reason = QObject::tr("文件名为空");
                        } else {
                            const int found = files.find(target, step.fileBy, step.fileScope(folder), &reason);
                            // 在线文件开着自动下载：运行时会先下载，不算缺
                            const bool willDownload = found >= 0 && step.fileDownload && !files.at(found).remote.isEmpty();
                            if (found >= 0 && !willDownload && !QFileInfo::exists(files.at(found).path))
                                reason = QObject::tr("本机不存在文件「%1」").arg(files.at(found).name);
                        }
                        if (!reason.isEmpty()) {
                            const QString shown = target.isEmpty() ? step.file : target;
                            const QString what = !step.id.isEmpty() ? step.id
                                                 : step.type == Step::Type::Checksum ? QObject::tr("校验「%1」").arg(shown)
                                                                                     : QObject::tr("传「%1」").arg(shown);
                            const QString line = QObject::tr("%1：%2").arg(what, reason);
                            if (!problems.contains(line))
                                problems.append(line);
                        }
                    }
                }
                check(step.thenSteps);
                check(step.elseSteps);
                check(step.repeatSteps);
            }
        };
        check(flow->steps);
        check(flow->cleanup);
    }
    return problems;
}

// 文件查找范围的说明(#13)：「在「固件」(含子文件夹)中 · 取最新 · 先刷新」
static QString describeFileScope(const Step &step)
{
    QStringList parts;
    if (step.fileScoped) {
        const QString folder = step.fileFolder.isEmpty() ? QObject::tr("未分类") : step.fileFolder;
        parts.append(step.fileSubfolders ? QObject::tr("在「%1」(含子文件夹)中").arg(folder)
                                         : QObject::tr("在「%1」中").arg(folder));
    }
    if (step.fileNewest)
        parts.append(QObject::tr("取最新"));
    if (step.fileRefresh)
        parts.append(QObject::tr("先刷新"));
    if (!step.fileDownload)
        parts.append(QObject::tr("不自动下载"));
    return parts.isEmpty() ? QString() : QStringLiteral(" · ") + parts.join(QStringLiteral(" · "));
}

QString describeWait(const Step &step)
{
    if (!step.bytes.isEmpty())
        return QObject::tr("字节 %1").arg(step.bytes);
    if (!step.expression.isEmpty())
        return QObject::tr("表达式 %1").arg(step.expression);
    return describeChecks(step);
}

QString describeCheckPlain(const Extract &extract, const Condition &condition)
{
    QString subject = describeExtract(extract);
    if (extract.mode == Extract::Mode::Regex) {
        bool hasGroup = false;
        const QString plain = plainPattern(extract.pattern, &hasGroup);
        if (!plain.isEmpty()) {
            if (condition.op == Condition::Op::Exists)
                return QObject::tr("收到「%1」").arg(plain);
            if (condition.op == Condition::Op::NotExists)
                return QObject::tr("没收到「%1」").arg(plain);
            subject = hasGroup ? QObject::tr("「%1」里的 N").arg(plain) : QObject::tr("「%1」").arg(plain);
        }
    }
    // 目标值：变量原样(界面上换成变量名和值)，数字不加引号，文字加「」
    bool isNumber = false;
    condition.expected.toDouble(&isNumber);
    const QString expected = !wholeVariable(condition.expected).isEmpty() || isNumber
                                 ? condition.expected
                                 : QObject::tr("「%1」").arg(condition.expected);
    switch (condition.op) {
    case Condition::Op::Equal: return QObject::tr("%1 = %2").arg(subject, expected);
    case Condition::Op::NotEqual: return QObject::tr("%1 ≠ %2").arg(subject, expected);
    case Condition::Op::Contains: return QObject::tr("%1 包含 %2").arg(subject, expected);
    case Condition::Op::NotContains: return QObject::tr("%1 不包含 %2").arg(subject, expected);
    case Condition::Op::Greater: return QObject::tr("%1 > %2").arg(subject, expected);
    case Condition::Op::Less: return QObject::tr("%1 < %2").arg(subject, expected);
    case Condition::Op::GreaterEqual: return QObject::tr("%1 ≥ %2").arg(subject, expected);
    case Condition::Op::LessEqual: return QObject::tr("%1 ≤ %2").arg(subject, expected);
    case Condition::Op::Exists: return QObject::tr("%1 存在").arg(subject);
    case Condition::Op::NotExists: return QObject::tr("%1 不存在").arg(subject);
    case Condition::Op::Regex: return QObject::tr("%1 匹配 %2").arg(subject, expected);
    }
    return subject;
}

QString describeStep(const Step &step, const CommandStore *commands, const QList<Flow> *flows, const FileStore *files)
{
    switch (step.type) {
    case Step::Type::ChannelSend:
        return step.channelAction == QLatin1String("start") ? QObject::tr("启动已配置的通道发送")
             : step.channelAction == QLatin1String("stop") ? QObject::tr("停止通道发送")
                                                            : QObject::tr("发送一次当前通道值");
    case Step::Type::Send: {
        if (!step.command.isEmpty()) {
            const int index = commands ? commands->indexOf(step.command) : -1;
            return index >= 0 ? QObject::tr("指令「%1」").arg(commands->at(index).name)
                              : QObject::tr("指令「%1」(指令台里没有)").arg(step.command);
        }
        const Command &command = step.inlineCommand;
        if (command.format == Command::Format::Hex)
            return QObject::tr("HEX %1").arg(command.content);
        // 文字后面标出行尾，"f" 和 "f\r\n" 对设备来说不一样
        QString ending = QString::fromLatin1(command.lineEnding);
        ending.replace(QLatin1Char('\r'), QStringLiteral("\\r")).replace(QLatin1Char('\n'), QStringLiteral("\\n"));
        return ending.isEmpty() ? command.content : QStringLiteral("%1  %2").arg(command.content, ending);
    }
    case Step::Type::Wait: {
        QStringList parts = {describeWait(step), QObject::tr("%1 ms").arg(step.timeoutMs)};
        if (step.retries > 0)
            parts.append(step.resendOnRetry ? QObject::tr("重发重试 %1 次").arg(step.retries)
                                            : QObject::tr("重试 %1 次").arg(step.retries));
        if (!step.gotoTarget.isEmpty())
            parts.append(QObject::tr("超时跳到「%1」").arg(step.gotoTarget));
        else if (step.continueOnTimeout)
            parts.append(QObject::tr("超时也继续"));
        const QString body = parts.join(QStringLiteral(" · "));
        return step.saveAs.isEmpty() ? body : QStringLiteral("%1 = %2").arg(step.saveAs, body);
    }
    case Step::Type::Delay:
        return QObject::tr("%1 ms").arg(step.ms);
    case Step::Type::If:
        if (!step.expression.isEmpty())
            return QObject::tr("表达式 %1").arg(step.expression);
        // 判断变量时主语是变量：「变量 COUNT >= "3"」
        return describeChecks(step);
    case Step::Type::Log:
        return step.message;
    case Step::Type::Repeat: {
        QStringList parts;
        if (step.forEach) {
            // 「遍历文件区文件夹「固件」(含子文件夹) · *.bin · 变量 F」
            const QString folder = step.forEachDisk || !step.forEachFolder.isEmpty() ? step.forEachFolder : QObject::tr("未分类");
            parts.append(step.forEachDisk ? QObject::tr("遍历电脑上的文件夹「%1」").arg(folder)
                                          : QObject::tr("遍历文件区文件夹「%1」").arg(folder));
            if (step.forEachRecursive)
                parts.last() += QObject::tr("(含子文件夹)");
            if (!step.forEachFilter.isEmpty())
                parts.append(step.forEachFilter);
            if (step.forEachSort == QLatin1String("name_desc"))
                parts.append(QObject::tr("按名称倒序"));
            else if (step.forEachSort == QLatin1String("oldest"))
                parts.append(QObject::tr("先旧后新"));
            else if (step.forEachSort == QLatin1String("newest"))
                parts.append(QObject::tr("先新后旧"));
            if (step.fileRefresh)
                parts.append(QObject::tr("先刷新"));
            parts.append(QObject::tr("变量 %1").arg(step.forEachAs));
            return parts.join(QStringLiteral(" · "));
        }
        if (step.whileMode) {
            const QString cond = !step.expression.isEmpty()
                                     ? QObject::tr("表达式 %1").arg(step.expression)
                                     : describeChecks(step);
            parts.append(QObject::tr("当 %1 满足时循环").arg(cond));
            if (step.times > 0)
                parts.append(QObject::tr("最多 %1 遍").arg(step.times));
            return parts.join(QStringLiteral(" · "));
        }
        if (step.times > 0)
            parts.append(QObject::tr("%1 遍").arg(step.times));
        if (step.hasUntil) {
            if (!step.expression.isEmpty()) {
                parts.append(QObject::tr("直到表达式 %1").arg(step.expression));
            } else {
                parts.append(QObject::tr("直到 %1").arg(describeChecks(step)));
            }
        }
        return parts.join(QStringLiteral(" · "));
    }
    case Step::Type::Break:
        return QObject::tr("跳出当前循环");
    case Step::Type::Continue:
        return QObject::tr("进入下一轮循环");
    case Step::Type::Goto:
        return QObject::tr("跳到「%1」").arg(step.gotoTarget);
    case Step::Type::Set:
        return step.calc ? QObject::tr("%1 = %2(算式)").arg(step.variable, step.value)
                         : QStringLiteral("%1 = %2").arg(step.variable, step.value);
    case Step::Type::Notify:
        return step.waitForUser ? QObject::tr("%1 · 等用户点继续").arg(step.message) : step.message;
    case Step::Type::Run:
    case Step::Type::Http: {
        const QString body = step.type == Step::Type::Run
                                 ? QStringList(QStringList{step.program} + step.arguments).join(QLatin1Char(' '))
                                 : QStringLiteral("%1 %2").arg(step.method, step.url);
        if (!step.saveAs.isEmpty() && !step.codeAs.isEmpty())
            return QStringLiteral("%1, %2 = %3").arg(step.saveAs, step.codeAs, body);
        if (!step.saveAs.isEmpty())
            return QStringLiteral("%1 = %2").arg(step.saveAs, body);
        if (!step.codeAs.isEmpty())
            return QStringLiteral("%1 = %2").arg(step.codeAs, body);
        return body;
    }
    case Step::Type::Extension: {
        // 已移除的扩展步骤：「acme.readReg：地址 = 1(已不再支持)」
        QStringList args;
        for (const auto &[name, value] : step.extensionArgs)
            args.append(QStringLiteral("%1 = %2").arg(name, value));
        QString text = args.isEmpty() ? step.extensionStep
                                      : QObject::tr("%1：%2").arg(step.extensionStep, args.join(QStringLiteral("、")));
        text += QObject::tr("(已不再支持)");
        return step.saveAs.isEmpty() ? text : QStringLiteral("%1 = %2").arg(step.saveAs, text);
    }
    case Step::Type::Script: {
        // 第一行不空的代码，太长截掉
        QString first;
        for (const QString &codeLine : step.code.split(QLatin1Char('\n'))) {
            if (!codeLine.trimmed().isEmpty()) { first = codeLine.trimmed(); break; }
        }
        if (first.size() > 40) first = first.left(40) + QStringLiteral("…");
        return step.saveAs.isEmpty() ? first : QStringLiteral("%1 = %2").arg(step.saveAs, first);
    }
    case Step::Type::Record: {
        QStringList names;
        for (const auto &column : step.columns)
            names.append(column.first);
        return QObject::tr("%1：%2").arg(step.file, names.join(QStringLiteral("、")));
    }
    case Step::Type::Sound: {
        const QString name = builtinSoundTitle(step.sound);
        const QString shown = name.isEmpty() ? QStringLiteral("「%1」").arg(step.sound) : name;
        return step.durationMs > 0 ? QObject::tr("%1 · 循环 %2 秒").arg(shown).arg(step.durationMs / 1000.0)
                                   : QObject::tr("%1 · 播放一次").arg(shown);
    }
    case Step::Type::Return: {
        QString text = step.success ? QObject::tr("成功") : QObject::tr("失败");
        if (!step.message.isEmpty())
            text = QStringLiteral("%1：%2").arg(text, step.message);
        if (!step.value.isEmpty())
            text += QObject::tr(" · 返回值 %1").arg(step.value);
        return text;
    }
    case Step::Type::Call: {
        QString name = step.flow;
        for (int i = 0; flows && i < flows->size(); ++i) {
            if (flows->at(i).id == step.flow)
                name = flows->at(i).name;
        }
        QString text = QObject::tr("「%1」").arg(name);
        if (!step.callArgs.isEmpty()) {
            QStringList args;
            for (const auto &[k, v] : step.callArgs)
                args.append(QStringLiteral("%1=%2").arg(k, v));
            text += QStringLiteral("(%1)").arg(args.join(QStringLiteral(", ")));
        }
        if (step.continueOnFail)
            text = QObject::tr("%1· 失败也继续").arg(text);
        return step.saveAs.isEmpty() ? text : QStringLiteral("%1 = %2").arg(step.saveAs, text);
    }
    case Step::Type::Transfer: {
        // 文件区里找得到就显示名字和它设好的传输方式。file 可以写编号、名字、标签，也可以是变量
        const FileEntry *entry = nullptr;
        QString text;
        if (hasVariable(step.file) || hasVariable(step.fileFolder) || step.fileScoped || step.fileNewest
            || FileStore::isWildcard(step.file)) {
            // 运行时才知道是哪个文件(变量、限定文件夹、通配符)：照写的显示
            const bool plainVariable = hasVariable(step.file) && describeFileScope(step).isEmpty();
            text = plainVariable ? step.file : QObject::tr("「%1」").arg(step.file) + describeFileScope(step);
        } else {
            QString error;
            const int index = files ? files->find(step.file, step.fileBy, step.fileScope(step.fileFolder), &error) : -1;
            entry = index >= 0 ? &files->at(index) : nullptr;
            if (!entry)
                text = files ? QObject::tr("「%1」(%2)").arg(step.file, error) : QObject::tr("「%1」").arg(step.file);
            else if (entry->id == step.file || entry->name == step.file)
                text = QObject::tr("「%1」").arg(entry->name);
            else
                text = QObject::tr("标签「%1」→「%2」").arg(step.file, entry->name);
        }
        if (step.ownTransferOptions)
            text += QStringLiteral(" · ") + step.transferOptions.describe();
        else if (entry)  // 老流程没设传输方式：用老版本在文件上设的(没有就是默认的)
            text += QStringLiteral(" · ") + entry->legacyOptions.describe();
        if (step.continueOnFail)
            text += QObject::tr(" · 失败也继续");
        return text;
    }
    case Step::Type::File: {
        // 「「${F}」 · 移除 CRC: 开头的 · 添加 CRC:${CRC} · 冲突时转移」
        const QString &action = step.fileAction;
        const QString target = QObject::tr("「%1」").arg(step.file) + describeFileScope(step);
        const QString folderName = step.fileTo.isEmpty() ? QObject::tr("顶层") : QObject::tr("「%1」").arg(step.fileTo);
        QStringList parts;
        if (action == QLatin1String("sync")) {
            parts.append(QObject::tr("同步文件夹「%1」").arg(step.fileTo)
                         + (step.fileSubfolders ? QObject::tr("(含子文件夹)") : QString()));
        } else if (action == QLatin1String("move")) {
            parts.append(QObject::tr("将%1移到%2").arg(target, folderName));
        } else if (action == QLatin1String("rename")) {
            parts.append(QObject::tr("将%1改名为「%2」").arg(target, step.fileTo));
        } else if (action == QLatin1String("favorite")) {
            parts.append(QObject::tr("收藏%1").arg(target));
        } else if (action == QLatin1String("unfavorite")) {
            parts.append(QObject::tr("取消收藏%1").arg(target));
        } else if (action == QLatin1String("remove")) {
            parts.append(QObject::tr("从文件区移除%1").arg(target));
        } else if (action == QLatin1String("import")) {
            parts.append(QObject::tr("将%1导入到%2").arg(target, folderName));
        } else if (action == QLatin1String("upload")) {
            parts.append(QObject::tr("将%1上传到「%2」").arg(target, step.fileTo));
        } else {
            parts.append(target);
        }
        if (action == QLatin1String("tag") && step.tagsSet.isEmpty() && step.tagsAdd.isEmpty() && step.tagsRemove.isEmpty()
            && step.tagRemovePrefix.isEmpty())
            parts.append(QObject::tr("清空全部标签"));
        if (!step.tagsSet.isEmpty())
            parts.append(QObject::tr("标签设为 %1").arg(step.tagsSet.join(QStringLiteral("、"))));
        if (step.hasFileImportTo)
            parts.append(QObject::tr("不在文件区时先导入到「%1」").arg(step.fileImportTo));
        if (!step.saveAs.isEmpty())
            parts.append(QObject::tr("编号存入 ${%1}").arg(step.saveAs));
        if (!step.tagsRemove.isEmpty())
            parts.append(QObject::tr("移除标签 %1").arg(step.tagsRemove.join(QStringLiteral("、"))));
        if (!step.tagRemovePrefix.isEmpty())
            parts.append(QObject::tr("移除 %1 开头的标签").arg(step.tagRemovePrefix));
        if (!step.tagsAdd.isEmpty())
            parts.append(QObject::tr("添加标签 %1").arg(step.tagsAdd.join(QStringLiteral("、"))));
        if (step.tagConflict == Step::TagConflict::Skip)
            parts.append(QObject::tr("冲突时跳过"));
        else if (step.tagConflict == Step::TagConflict::Move)
            parts.append(QObject::tr("冲突时转移"));
        else if (step.tagConflict == Step::TagConflict::Suffix)
            parts.append(QObject::tr("冲突时加编号"));
        if (step.continueOnFail)
            parts.append(QObject::tr("失败也继续"));
        return parts.join(QStringLiteral(" · "));
    }
    case Step::Type::Modbus: {
        // 「V = R03 40001 2 · 超时 3 s · 失败也继续」
        QStringList parts = {step.saveAs.isEmpty() ? step.modbusRequest
                                                    : QStringLiteral("%1 = %2").arg(step.saveAs, step.modbusRequest)};
        if (step.timeoutMs != Step::kDefaultModbusTimeoutMs)
            parts.append(QObject::tr("超时 %1 ms").arg(step.timeoutMs));
        if (step.continueOnFail)
            parts.append(QObject::tr("失败也继续"));
        return parts.join(QStringLiteral(" · "));
    }
    case Step::Type::Checksum: {
        // 「CRC = CRC-16/MODBUS(HEX AA 55 01) · 期望 ${E}」
        QString input;
        switch (step.checksumSource) {
        case Step::ChecksumSource::File:
            input = (step.fileBy == FileStore::Match::Tag ? QObject::tr("标签「%1」").arg(step.file)
                                                          : QObject::tr("「%1」").arg(step.file))
                    + describeFileScope(step);
            break;
        case Step::ChecksumSource::Path: input = step.checksumInput; break;
        case Step::ChecksumSource::Hex: input = QObject::tr("HEX %1").arg(step.checksumInput); break;
        case Step::ChecksumSource::Text: input = QObject::tr("文本「%1」").arg(step.checksumInput); break;
        }
        const QString model = step.checksum.preset.isEmpty() ? QObject::tr("自定义 CRC") : step.checksum.preset;
        QString text = QStringLiteral("%1(%2)").arg(model, input);
        if (!step.expect.isEmpty())
            text += QObject::tr(" · 期望 %1").arg(step.expect);
        if (step.continueOnFail)
            text += QObject::tr(" · 失败也继续");
        QStringList names;
        if (!step.saveAs.isEmpty())
            names << step.saveAs;
        if (!step.sizeAs.isEmpty())
            names << (step.saveAs.isEmpty() ? QObject::tr("字节数 %1").arg(step.sizeAs) : step.sizeAs);
        return names.isEmpty() ? text : QStringLiteral("%1 = %2").arg(names.join(QStringLiteral(", ")), text);
    }
    }
    return QString();
}

// 流程(连同调用的子流程、各分支、清理步骤)里有没有一步满足 pred
static bool flowHasStep(const QList<Flow> &flows, const QString &flowId, const std::function<bool(const Step &)> &pred)
{
    QSet<QString> visited;
    std::function<bool(const QString &)> flowHas;
    std::function<bool(const std::vector<Step> &)> stepsHave = [&](const std::vector<Step> &steps) {
        for (const Step &step : steps) {
            if (pred(step))
                return true;
            if (step.type == Step::Type::Call && flowHas(step.flow))
                return true;
            if (stepsHave(step.thenSteps) || stepsHave(step.elseSteps) || stepsHave(step.repeatSteps))
                return true;
        }
        return false;
    };
    flowHas = [&](const QString &id) {
        if (visited.contains(id))
            return false;
        visited.insert(id);
        for (const Flow &flow : flows) {
            if (flow.id == id)
                return stepsHave(flow.steps) || stepsHave(flow.cleanup);
        }
        return false;
    };
    return flowHas(flowId);
}

bool flowNeedsDevice(const QList<Flow> &flows, const QString &flowId)
{
    return flowHasStep(flows, flowId, [](const Step &step) {
        return step.type == Step::Type::Send || step.type == Step::Type::Wait || step.type == Step::Type::Transfer
               || step.type == Step::Type::ChannelSend || step.type == Step::Type::Modbus;
    });
}

bool flowUsesFileArea(const QList<Flow> &flows, const QString &flowId)
{
    return flowHasStep(flows, flowId, [](const Step &step) {
        return step.type == Step::Type::Transfer || step.type == Step::Type::File || step.type == Step::Type::Checksum
               || (step.type == Step::Type::Repeat && step.forEach && !step.forEachDisk);
    });
}

} // namespace Automation
