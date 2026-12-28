#include "automation/flow.h"

#include <QRegularExpression>

#include <QObject>
#include <QUrl>

#include "automation/bytepattern.h"
#include "automation/variables.h"
#include "data/hexvalue.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace Automation {

namespace {

struct TypeName
{
    Step::Type type;
    const char *name;
};

constexpr TypeName kTypeNames[] = {
    {Step::Type::Send, "send"},     {Step::Type::Wait, "wait"},     {Step::Type::Delay, "delay"},
    {Step::Type::If, "if"},         {Step::Type::Log, "log"},       {Step::Type::Return, "return"},
    {Step::Type::Call, "call"},     {Step::Type::Transfer, "transfer"}, {Step::Type::Sound, "sound"},
    {Step::Type::Repeat, "repeat"}, {Step::Type::Goto, "goto"},     {Step::Type::Set, "set"},
    {Step::Type::Notify, "notify"},
    {Step::Type::ChannelSend, "channelSend"},
    {Step::Type::Record, "record"},
    {Step::Type::Run, "run"},
    {Step::Type::Http, "http"},
    {Step::Type::Script, "script"},
    {Step::Type::Break, "break"},
    {Step::Type::Continue, "continue"},
    {Step::Type::File, "file"},
    {Step::Type::Checksum, "checksum"},
    {Step::Type::Modbus, "modbus"},
    {Step::Type::Extension, "extension"},
};

// 读一串步骤(流程的 steps，或者 if 的 then / else)
bool stepsFromJson(const QJsonArray &array, std::vector<Step> &out, const QString &where, QString *error)
{
    out.clear();
    for (int i = 0; i < array.size(); ++i) {
        Step step;
        const QString stepWhere = QObject::tr("%1第 %2 步").arg(where).arg(i + 1);
        if (!Step::fromJson(array.at(i).toObject(), step, stepWhere, error))
            return false;
        out.push_back(std::move(step));
    }
    return true;
}

QJsonArray stepsToJson(const std::vector<Step> &steps)
{
    QJsonArray array;
    for (const Step &step : steps)
        array.append(step.toJson());
    return array;
}

void collectRuntimeNames(const std::vector<Step> &steps, QStringList &names)
{
    for (const Step &step : steps) {
        const QString name = step.type == Step::Type::Set ? step.variable
                             : (step.type == Step::Type::Wait || step.type == Step::Type::Run
                                || step.type == Step::Type::Http || step.type == Step::Type::Call
                                || step.type == Step::Type::Modbus) ? step.saveAs
                                                                                                    : QString();
        if (!name.isEmpty() && !names.contains(name))
            names.append(name);
        if (!step.codeAs.isEmpty() && !names.contains(step.codeAs))
            names.append(step.codeAs);  // 运行程序的退出码、HTTP 的状态码
        if (step.type == Step::Type::Repeat && step.forEach) {
            for (const QString &n : step.forEachVariables()) {
                if (!names.contains(n))
                    names.append(n);
            }
        }
        if (step.type == Step::Type::Checksum) {
            for (const QString &n : {step.saveAs, step.sizeAs}) {
                if (!n.isEmpty() && !names.contains(n))
                    names.append(n);
            }
        }
        if (step.type == Step::Type::Extension && !step.saveAs.isEmpty() && !names.contains(step.saveAs))
            names.append(step.saveAs);
        if (step.type == Step::Type::Script) {
            // 脚本里 vars.名字 = / ++ / -- / 复合赋值、vars["名字"] = 及 return 存进的 saveAs
            static const QRegularExpression dotAssigned(
                QStringLiteral(R"((?:\+\+|--)\s*vars\.([A-Za-z_][A-Za-z0-9_]*)\b|\bvars\.([A-Za-z_][A-Za-z0-9_]*)\s*(?:\+\+|--|\*\*=|<<=|>>=|>>>=|[-+*/%&|^]?=(?!=)))"));
            auto it = dotAssigned.globalMatch(step.code);
            while (it.hasNext()) {
                const QRegularExpressionMatch m = it.next();
                const QString changed = m.captured(1).isEmpty() ? m.captured(2) : m.captured(1);
                if (!changed.isEmpty() && !names.contains(changed))
                    names.append(changed);
            }
            static const QRegularExpression bracketAssigned(
                QStringLiteral(R"(\bvars\s*\[\s*['"]([A-Za-z_][A-Za-z0-9_]*)['"]\s*\]\s*(?:\+\+|--|\*\*=|<<=|>>=|>>>=|[-+*/%&|^]?=(?!=)))"));
            auto bit = bracketAssigned.globalMatch(step.code);
            while (bit.hasNext()) {
                const QString changed = bit.next().captured(1);
                if (!names.contains(changed))
                    names.append(changed);
            }
            if (!step.saveAs.isEmpty() && !names.contains(step.saveAs))
                names.append(step.saveAs);
        }
        if (step.type == Step::Type::Wait) {  // 按字节等：${变量:类型} 等到了会存进变量
            for (const QString &captured : BytePattern::variableNames(step.bytes))
                if (!names.contains(captured)) names.append(captured);
        }
        collectRuntimeNames(step.thenSteps, names);
        collectRuntimeNames(step.elseSteps, names);
        collectRuntimeNames(step.repeatSteps, names);
    }
}

} // namespace

QStringList runtimeVariableNames(const std::vector<Step> &steps)
{
    QStringList names{kTriggerLine, kTriggerValue};
    collectRuntimeNames(steps, names);
    return names;
}

QString stepTypeName(Step::Type type)
{
    for (const TypeName &item : kTypeNames) {
        if (item.type == type)
            return QLatin1String(item.name);
    }
    return QString();
}

QStringList logLevels()
{
    return {QStringLiteral("success"), QStringLiteral("error"), QStringLiteral("warning"), QStringLiteral("blue"),
            QStringLiteral("cyan"), QStringLiteral("purple"), QStringLiteral("pink"), QStringLiteral("gray")};
}

bool isValidLogLevel(const QString &level)
{
    if (level.isEmpty() || logLevels().contains(level))
        return true;
    // 自定义颜色：#rrggbb
    static const QRegularExpression hex(QStringLiteral("^#[0-9A-Fa-f]{6}$"));
    return hex.match(level).hasMatch();
}

// 文件查找范围(#13)：folder / subfolders / pick / refresh / download
static bool readFileScope(const QJsonObject &json, Step &step, QString *detail)
{
    if (json.contains("folder")) {
        if (!json.value("folder").isString()) {
            *detail = QObject::tr("folder 应为文件区的文件夹路径(空字符串表示未分类)");
            return false;
        }
        step.fileScoped = true;
        step.fileFolder = json.value("folder").toString().trimmed();
    }
    step.fileSubfolders = json.value("subfolders").toBool(false);
    const QString pick = json.value("pick").toString();
    if (!pick.isEmpty() && pick != QLatin1String("newest") && pick != QLatin1String("unique")) {
        *detail = QObject::tr("pick 只能是 newest(匹配到多个时取最新)或 unique(只允许一个，默认)");
        return false;
    }
    step.fileNewest = pick == QLatin1String("newest");
    step.fileRefresh = json.value("refresh").toBool(false);
    step.fileDownload = json.value("download").toBool(true);
    if (step.fileSubfolders && !step.fileScoped) {
        *detail = QObject::tr("subfolders 须与 folder 一起使用");
        return false;
    }
    return true;
}

static void writeFileScope(const Step &step, QJsonObject &json)
{
    if (step.fileScoped)
        json.insert("folder", step.fileFolder);
    if (step.fileSubfolders)
        json.insert("subfolders", true);
    if (step.fileNewest)
        json.insert("pick", "newest");
    if (step.fileRefresh)
        json.insert("refresh", true);
    if (!step.fileDownload)
        json.insert("download", false);
}

bool Step::checkModbusRequest(const QString &request, QString *error)
{
    if (request.trimmed().isEmpty()) {
        *error = QObject::tr("缺少 Modbus 命令 request，例如 W06 40101 ${value} 或 R03 40001 2");
        return false;
    }
    static const QRegularExpression head(QStringLiteral("^(W(05|06|15|16)?|R(01|02|03|04)?|RAW)(\\s|$)"),
                                         QRegularExpression::CaseInsensitiveOption);
    const QStringList tokens = request.trimmed().split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    if (!head.match(request.trimmed()).hasMatch() || tokens.size() < 2) {
        *error = QObject::tr("Modbus 命令「%1」无法识别：应以 W、W05、W06、W15、W16、R01~R04 或 RAW 开头，后接目标")
                     .arg(request.trimmed());
        return false;
    }
    return true;
}

bool Step::fromJson(const QJsonObject &json, Step &out, const QString &where, QString *error)
{
    const QJsonObject &json_ = json;  // readCheck 里的 json 可能是子对象，这个名字始终指整个步骤
    const QString typeText = json.value("type").toString();
    auto fail = [&](const QString &message) {
        if (error)
            *error = QObject::tr("%1(%2)：%3").arg(where, typeText, message);
        return false;
    };

    Step step;
    const auto found = std::find_if(std::begin(kTypeNames), std::end(kTypeNames),
                                    [&](const TypeName &item) { return typeText == QLatin1String(item.name); });
    if (found == std::end(kTypeNames))
        return fail(QObject::tr("步骤类型不认识，可以用 send、wait、delay、if、log、return、call、transfer、sound、"
                                "repeat、goto、set、notify、channelSend"));
    step.type = found->type;
    step.id = json.value("id").toString();

    QString detail;
    // wait 和 if 都要"提取 + 条件"。wait 可以简写成 "match": "C"，意思是"整行包含 C"
    // source：从哪个对象里读(repeat 的 until 是一个子对象)。allowVariable：可以写 variable 判断变量
    auto readCheck = [&](bool allowMatch, const QJsonObject &source = {}, bool allowVariable = false) {
        const QJsonObject &json = source.isEmpty() ? json_ : source;
        if (json.contains("expr")) {
            step.expression = json.value("expr").toString().trimmed();
            if (step.expression.isEmpty())
                return fail(QObject::tr("表达式 expr 不能为空"));
            if (json.contains("extract")) {
                if (!Extract::fromJson(json.value("extract").toObject(), step.extract, &detail))
                    return fail(QObject::tr("提取方式：%1").arg(detail));
                // 表达式只按文本行求值，按通道判断时会被忽略：不允许混用
                if (step.extract.isChannel())
                    return fail(QObject::tr("表达式 expr 不能与「通道数值」取值同时使用；判断通道请在表达式中使用 ch(\"通道名\")"));
            }
            if (json.contains("and") || json.contains("or"))
                return fail(QObject::tr("expr 不能与 and / or 同时使用"));
            return true;
        }
        Check first;
        if (!Check::fromJson(json, first, allowMatch, allowVariable, &detail))
            return fail(detail);
        step.variable = first.variable;
        step.extract = first.extract;
        step.condition = first.condition;
        // 组合条件："and": [...](全部满足) 或 "or": [...](任一满足)，每一项的写法跟上面这个条件一样
        if (!readMoreChecks(json, &step.moreChecks, &step.anyCheck, allowMatch, allowVariable, &detail))
            return fail(detail);
        return true;
    };

    switch (step.type) {
    case Type::ChannelSend:
        step.channelAction = json.value("action").toString();
        step.channelProfile = json.value("profile").toString();
        if (step.channelAction != QLatin1String("start") && step.channelAction != QLatin1String("stop")
            && step.channelAction != QLatin1String("once"))
            return fail(QObject::tr("action 只能是 start、stop 或 once"));
        break;
    case Type::Send: {
        step.command = json.value("command").toString();
        if (!step.command.isEmpty())
            break;
        step.inlineCommand.content = json.value("data").toString();
        step.inlineCommand.format = json.value("format").toString() == QLatin1String("hex") ? Command::Format::Hex
                                                                                          : Command::Format::Text;
        step.inlineCommand.lineEnding = json.value("lineEnding").toString(QStringLiteral("\r\n")).toLatin1();
        if (step.inlineCommand.content.isEmpty())
            return fail(QObject::tr("缺少发送内容：command(指令编号)或 data"));
        bool ok = false;
        step.inlineCommand.payload(&ok);
        if (!ok && !hasVariable(step.inlineCommand.content))  // 有 ${变量} 的换完再查
            return fail(QObject::tr("十六进制 \"%1\" 写错了").arg(step.inlineCommand.content));
        QString problem;  // ${变量:i16le} 这种：值要到运行时才有，先查类型写得对不对
        if (step.inlineCommand.format == Command::Format::Hex && !HexValue::check(step.inlineCommand.content, &problem, true))
            return fail(problem);
        break;
    }
    case Type::Wait: {
        if (json.contains("bytes")) {  // 按字节等：不看 match、extract、condition、expr
            if (json.contains("match") || json.contains("condition") || json.contains("expr") || json.contains("and")
                || json.contains("or"))
                return fail(QObject::tr("bytes(按字节等)和 match / condition / expr / and / or(按行等)只能写一种"));
            step.bytes = json.value("bytes").toString().trimmed();
            // 有不带类型的 ${变量}(按文字换的)：运行到这一步换完再查
            if (!BytePattern::hasUntypedVariable(step.bytes) && !BytePattern::parse(step.bytes, nullptr, &detail))
                return fail(QObject::tr("bytes：%1").arg(detail));
        } else if (!readCheck(true)) {
            return false;
        }
        step.timeoutMs = json.value("timeoutMs").toInt(1000);
        step.retries = json.value("retries").toInt(0);
        step.resendOnRetry = json.value("resend").toBool(false);
        const QString onTimeout = json.value("onTimeout").toString(QStringLiteral("fail"));
        if (onTimeout != QLatin1String("fail") && onTimeout != QLatin1String("continue")
            && onTimeout != QLatin1String("goto"))
            return fail(QObject::tr("onTimeout 只能是 fail、continue 或 goto"));
        step.continueOnTimeout = onTimeout != QLatin1String("fail");
        if (onTimeout == QLatin1String("goto")) {
            step.gotoTarget = json.value("goto").toString().trimmed();
            if (step.gotoTarget.isEmpty())
                return fail(QObject::tr("onTimeout 为 goto 时须指定跳转目标 goto(步骤的 id)"));
        }
        step.saveAs = json.value("saveAs").toString().trimmed();
        if (!step.saveAs.isEmpty() && !isValidVariableName(step.saveAs))
            return fail(QObject::tr("saveAs「%1」只能用字母、数字、下划线，不能以数字开头").arg(step.saveAs));
        if (step.timeoutMs <= 0)
            return fail(QObject::tr("timeoutMs 要大于 0"));
        if (step.retries < 0)
            return fail(QObject::tr("retries 不能是负数"));
        break;
    }
    case Type::Delay:
        step.ms = json.value("ms").toInt(-1);
        if (step.ms < 0)
            return fail(QObject::tr("缺少延时时长 ms(毫秒)"));
        break;
    case Type::If:
        if (!readCheck(false, {}, true))
            return false;
        if (!stepsFromJson(json.value("then").toArray(), step.thenSteps, where + QObject::tr(" → then "), error))
            return false;
        if (!stepsFromJson(json.value("else").toArray(), step.elseSteps, where + QObject::tr(" → else "), error))
            return false;
        break;
    case Type::Log:
        step.message = json.value("message").toString();
        step.level = json.value("level").toString();
        if (!isValidLogLevel(step.level))
            return fail(QObject::tr("level 只能是 %1，或者 \"#rrggbb\" 这样的颜色，或者不写")
                            .arg(QStringLiteral("\"") + logLevels().join(QStringLiteral("\"、\"")) + QStringLiteral("\"")));
        break;
    case Type::Repeat: {
        if (json.contains("forEach")) {
            // 遍历文件夹：{"folder": "固件"} 或 {"dir": "${BUILD_DIR}"}，可加 filter、recursive、as
            if (json.contains("times") || json.contains("until") || json.contains("while"))
                return fail(QObject::tr("forEach 不能与 times、until、while 同时使用"));
            const QJsonObject each = json.value("forEach").toObject();
            if (each.contains("folder") == each.contains("dir"))
                return fail(QObject::tr("forEach 须写且只写 folder(文件区的文件夹)或 dir(电脑上的文件夹)其中一个"));
            step.forEach = true;
            step.forEachDisk = each.contains("dir");
            step.forEachFolder = each.value(step.forEachDisk ? "dir" : "folder").toString().trimmed();
            if (step.forEachDisk && step.forEachFolder.isEmpty())
                return fail(QObject::tr("forEach.dir 不能为空"));
            step.forEachFilter = each.value("filter").toString().trimmed();
            step.forEachRecursive = each.value("recursive").toBool(false);
            step.forEachAs = each.value("as").toString(QStringLiteral("F")).trimmed();
            step.forEachSort = each.value("sort").toString(QStringLiteral("name"));
            static const QStringList sorts{QStringLiteral("name"), QStringLiteral("name_desc"), QStringLiteral("oldest"),
                                           QStringLiteral("newest")};
            if (!sorts.contains(step.forEachSort))
                return fail(QObject::tr("forEach.sort 只能是 name、name_desc、oldest 或 newest"));
            step.fileRefresh = each.value("refresh").toBool(false);
            if (step.fileRefresh && step.forEachDisk)
                return fail(QObject::tr("forEach.refresh 只用于文件区的文件夹(folder)"));
            if (!isValidVariableName(step.forEachAs))
                return fail(QObject::tr("变量名「%1」只能用字母、数字、下划线，不能以数字开头").arg(step.forEachAs));
            if (!stepsFromJson(json.value("steps").toArray(), step.repeatSteps, where + QObject::tr(" → 循环 "), error))
                return false;
            break;
        }
        step.times = json.value("times").toInt(0);
        if (step.times < 0 || step.times > Step::kMaxRepeat)
            return fail(QObject::tr("times 要在 0 ~ %1 之间(0 表示不限次数，要配 until 或 while)").arg(Step::kMaxRepeat));
        if (json.contains("until") && json.contains("while"))
            return fail(QObject::tr("until 和 while 只能写一种"));
        if (json.contains("until")) {
            step.hasUntil = true;
            if (!readCheck(false, json.value("until").toObject(), true))
                return false;
        } else if (json.contains("while")) {
            step.whileMode = true;
            if (!readCheck(false, json.value("while").toObject(), true))
                return false;
        }
        if (step.times == 0 && !step.hasUntil && !step.whileMode)
            return fail(QObject::tr("缺少循环次数 times 或条件 until / while"));
        if (!stepsFromJson(json.value("steps").toArray(), step.repeatSteps, where + QObject::tr(" → 循环 "), error))
            return false;
        break;
    }
    case Type::Break:
    case Type::Continue:
        break;
    case Type::Goto:
        step.gotoTarget = json.value("target").toString().trimmed();
        if (step.gotoTarget.isEmpty())
            return fail(QObject::tr("缺少跳转目标 target(步骤的 id)"));
        break;
    case Type::Set:
        step.variable = json.value("name").toString().trimmed();
        if (!isValidVariableName(step.variable))
            return fail(QObject::tr("变量名 name「%1」只能用字母、数字、下划线，不能以数字开头").arg(step.variable));
        step.value = json.value("value").toString();
        step.calc = json.value("calc").toBool(false);
        if (step.calc && step.value.trimmed().isEmpty())
            return fail(QObject::tr("算式 value 不能是空的"));
        break;
    case Type::Record: {
        step.file = json.value("file").toString().trimmed();
        if (step.file.isEmpty())
            return fail(QObject::tr("缺少记录文件 file(例如 \"测试记录.csv\")"));
        for (const QJsonValue &value : json.value("columns").toArray()) {
            const QJsonObject column = value.toObject();
            const QString name = column.value("name").toString().trimmed();
            if (name.isEmpty())
                return fail(QObject::tr("columns 中每一列都须填写列名 name"));
            step.columns.append({name, column.value("value").toString()});
        }
        if (step.columns.isEmpty())
            return fail(QObject::tr("缺少记录列 columns，例如 [{\"name\": \"序列号\", \"value\": \"${SN}\"}]"));
        step.recordTime = json.value("time").toBool(true);
        step.continueOnFail = json.value("onFail").toString() == QLatin1String("continue");
        break;
    }
    case Type::Run:
    case Type::Http: {
        if (step.type == Type::Run) {
            step.program = json.value("program").toString().trimmed();
            if (step.program.isEmpty())
                return fail(QObject::tr("缺少要运行的程序 program(例如 \"python3\"、\"C:/tools/check.exe\")"));
            for (const QJsonValue &argument : json.value("arguments").toArray())
                step.arguments.append(argument.toString());
            step.timeoutMs = json.value("timeoutMs").toInt(60000);
        } else {
            step.method = json.value("method").toString(QStringLiteral("GET")).trimmed().toUpper();
            static const QStringList methods{QStringLiteral("GET"), QStringLiteral("POST"), QStringLiteral("PUT"),
                                             QStringLiteral("PATCH"), QStringLiteral("DELETE")};
            if (!methods.contains(step.method))
                return fail(QObject::tr("method 只能是 GET、POST、PUT、PATCH、DELETE"));
            step.url = json.value("url").toString().trimmed();
            if (step.url.isEmpty())
                return fail(QObject::tr("缺少请求地址 url"));
            if (!hasVariable(step.url) && !QUrl(step.url).isValid())
                return fail(QObject::tr("url「%1」写得不对").arg(step.url));
            const QJsonObject headers = json.value("headers").toObject();
            for (auto it = headers.begin(); it != headers.end(); ++it)
                step.headers.append({it.key(), it.value().toString()});
            step.body = json.value("body").toString();
            step.timeoutMs = json.value("timeoutMs").toInt(10000);
        }
        if (step.timeoutMs < 0)
            return fail(QObject::tr("timeoutMs 不能是负数(0 是不限)"));
        step.saveAs = json.value("saveAs").toString().trimmed();
        step.codeAs = json.value("codeAs").toString().trimmed();
        for (const QString &name : {step.saveAs, step.codeAs}) {
            if (!name.isEmpty() && !isValidVariableName(name))
                return fail(QObject::tr("变量名「%1」只能用字母、数字、下划线，不能以数字开头").arg(name));
        }
        step.continueOnFail = json.value("onFail").toString() == QLatin1String("continue");
        break;
    }
    case Type::Script:
        step.code = json.value("code").toString();
        if (step.code.trimmed().isEmpty())
            return fail(QObject::tr("缺少脚本 code"));
        step.saveAs = json.value("saveAs").toString().trimmed();
        if (!step.saveAs.isEmpty() && !isValidVariableName(step.saveAs))
            return fail(QObject::tr("变量名「%1」只能用字母、数字、下划线，不能以数字开头").arg(step.saveAs));
        step.continueOnFail = json.value("onFail").toString() == QLatin1String("continue");
        break;
    case Type::Extension: {
        step.extensionStep = json.value("step").toString().trimmed();
        if (step.extensionStep.isEmpty())
            return fail(QObject::tr("缺少扩展步骤类型 step"));
        const QJsonValue args = json.value("args");
        if (!args.isUndefined() && !args.isObject())
            return fail(QObject::tr("args 应为对象(参数名: 值)"));
        const QJsonObject object = args.toObject();
        for (auto it = object.begin(); it != object.end(); ++it) {
            const QJsonValue value = it.value();
            if (!isValidVariableName(it.key()))
                return fail(QObject::tr("参数名「%1」只能用字母、数字、下划线，不能以数字开头").arg(it.key()));
            if (value.isString())
                step.extensionArgs.append({it.key(), value.toString()});
            else if (value.isDouble() || value.isBool())
                step.extensionArgs.append({it.key(), value.toVariant().toString()});
            else
                return fail(QObject::tr("参数 %1 应为文本、数字或 true / false").arg(it.key()));
        }
        step.saveAs = json.value("saveAs").toString().trimmed();
        if (!step.saveAs.isEmpty() && !isValidVariableName(step.saveAs))
            return fail(QObject::tr("变量名「%1」只能用字母、数字、下划线，不能以数字开头").arg(step.saveAs));
        step.continueOnFail = json.value("onFail").toString() == QLatin1String("continue");
        break;
    }
    case Type::Modbus: {
        step.modbusRequest = json.value("request").toString().trimmed();
        if (!checkModbusRequest(step.modbusRequest, &detail))
            return fail(detail);
        step.timeoutMs = json.value("timeoutMs").toInt(Step::kDefaultModbusTimeoutMs);
        if (step.timeoutMs < 1 || step.timeoutMs > 3600000)
            return fail(QObject::tr("timeoutMs 要在 1 ~ 3600000 之间"));
        step.saveAs = json.value("saveAs").toString().trimmed();
        if (!step.saveAs.isEmpty() && !isValidVariableName(step.saveAs))
            return fail(QObject::tr("变量名「%1」只能用字母、数字、下划线，不能以数字开头").arg(step.saveAs));
        const QString onFail = json.value("onFail").toString(QStringLiteral("fail"));
        if (onFail != QLatin1String("fail") && onFail != QLatin1String("continue"))
            return fail(QObject::tr("onFail 只能是 fail 或 continue"));
        step.continueOnFail = onFail == QLatin1String("continue");
        break;
    }
    case Type::Notify:
        step.message = json.value("message").toString();
        if (step.message.isEmpty())
            return fail(QObject::tr("缺少提示内容 message"));
        step.waitForUser = json.value("wait").toBool(false);
        break;
    case Type::Sound:
        // 写了不存在的声音(比如导入的文件被删了)不算配置错：运行时放不出来就退回系统提示音，日志里写一笔
        step.sound = json.value("sound").toString(QStringLiteral("done"));
        if (step.sound.isEmpty())
            return fail(QObject::tr("sound 不能是空的"));
        step.durationMs = json.value("durationMs").toInt(0);
        if (step.durationMs < 0 || step.durationMs > Step::kMaxSoundMs)
            return fail(QObject::tr("durationMs 要在 0 ~ %1 之间(0 表示放一遍)").arg(Step::kMaxSoundMs));
        break;
    case Type::Return: {
        const QString result = json.value("result").toString(QStringLiteral("success"));
        if (result != QLatin1String("success") && result != QLatin1String("fail"))
            return fail(QObject::tr("result 只能是 success 或 fail"));
        step.success = result == QLatin1String("success");
        step.message = json.value("message").toString();
        step.value = json.value("value").toString();
        break;
    }
    case Type::Call: {
        step.flow = json.value("flow").toString();
        if (step.flow.isEmpty())
            return fail(QObject::tr("缺少要调用的流程 flow"));
        if (json.contains("args")) {
            if (!json.value("args").isObject())
                return fail(QObject::tr("args 应为对象"));
            const QJsonObject args = json.value("args").toObject();
            for (auto it = args.begin(); it != args.end(); ++it) {
                if (!isValidVariableName(it.key()))
                    return fail(QObject::tr("参数名「%1」格式不正确").arg(it.key()));
                QString val;
                if (it.value().isString())
                    val = it.value().toString();
                else if (it.value().isDouble())
                    val = QString::number(it.value().toDouble(), 'g', 15);
                else if (it.value().isBool())
                    val = it.value().toBool() ? QStringLiteral("true") : QStringLiteral("false");
                else
                    return fail(QObject::tr("参数「%1」的值应为文本、数字或布尔值").arg(it.key()));
                step.callArgs.append({it.key(), val});
            }
        }
        step.saveAs = json.value("saveAs").toString().trimmed();
        if (!step.saveAs.isEmpty() && !isValidVariableName(step.saveAs))
            return fail(QObject::tr("saveAs「%1」只能用字母、数字、下划线，不能以数字开头").arg(step.saveAs));
        const QString onFail = json.value("onFail").toString(QStringLiteral("fail"));
        if (onFail != QLatin1String("fail") && onFail != QLatin1String("continue"))
            return fail(QObject::tr("onFail 只能是 fail 或 continue"));
        step.continueOnFail = onFail == QLatin1String("continue");
        break;
    }
    case Type::Transfer: {
        step.file = json.value("file").toString().trimmed();
        if (step.file.isEmpty())
            return fail(QObject::tr("缺少要传输的文件 file(文件区中的文件)"));
        if (!FileStore::matchFromKey(json.value("fileBy").toString(), &step.fileBy))
            return fail(QObject::tr("fileBy 只能是 name(按名字找)或 tag(按标签找)，不写就两种都找"));
        if (!readFileScope(json, step, &detail))
            return fail(detail);
        if (json.contains("transfer")) {  // 老流程没写：用老版本在文件上设的(见 FileEntry::legacyOptions)
            step.ownTransferOptions = true;
            if (!TransferOptions::fromJson(json.value("transfer").toObject(), step.transferOptions, &detail))
                return fail(detail);
        }
        const QString onFail = json.value("onFail").toString(QStringLiteral("fail"));
        if (onFail != QLatin1String("fail") && onFail != QLatin1String("continue"))
            return fail(QObject::tr("onFail 只能是 fail 或 continue"));
        step.continueOnFail = onFail == QLatin1String("continue");
        break;
    }
    case Type::File: {
        step.fileAction = json.value("action").toString(QStringLiteral("tag"));
        if (!Step::fileActions().contains(step.fileAction))
            return fail(QObject::tr("action 只能是 %1").arg(Step::fileActions().join(QStringLiteral("、"))));
        const QString action = step.fileAction;
        step.file = json.value("file").toString().trimmed();
        if (step.file.isEmpty() && action != QLatin1String("sync"))
            return fail(QObject::tr("缺少要处理的文件 file(文件区中文件的名称、标签，或循环变量 ${F})"));
        step.fileTo = json.value("to").toString().trimmed();
        const bool needsTo = action == QLatin1String("move") || action == QLatin1String("rename")
                             || action == QLatin1String("import") || action == QLatin1String("upload")
                             || action == QLatin1String("sync");
        if (needsTo && !json.contains("to"))
            return fail(action == QLatin1String("rename") ? QObject::tr("rename 须写新名称 to")
                                                          : QObject::tr("%1 须写目标文件夹 to").arg(action));
        if (action == QLatin1String("rename") && step.fileTo.isEmpty())
            return fail(QObject::tr("新名称 to 不能为空"));
        if ((action == QLatin1String("upload") || action == QLatin1String("sync")) && step.fileTo.isEmpty())
            return fail(QObject::tr("目标文件夹 to 不能为空"));
        if (json.contains("importTo")) {
            step.hasFileImportTo = true;
            step.fileImportTo = json.value("importTo").toString().trimmed();
        }
        const auto strings = [&](const char *key, QStringList *out) {
            const QJsonValue v = json.value(QLatin1String(key));
            if (v.isString()) {
                if (!v.toString().trimmed().isEmpty())
                    out->append(v.toString().trimmed());
                return true;
            }
            if (!v.isUndefined() && !v.isArray())
                return false;
            for (const QJsonValue &item : v.toArray()) {
                if (!item.isString())
                    return false;
                if (!item.toString().trimmed().isEmpty())
                    out->append(item.toString().trimmed());
            }
            return true;
        };
        if (!strings("add", &step.tagsAdd) || !strings("remove", &step.tagsRemove) || !strings("set", &step.tagsSet))
            return fail(QObject::tr("add、remove、set 应为标签文字或标签列表"));
        step.tagRemovePrefix = json.value("removePrefix").toString().trimmed();
        if (action == QLatin1String("tag") && step.tagsAdd.isEmpty() && step.tagsRemove.isEmpty()
            && step.tagRemovePrefix.isEmpty() && !json.contains("set"))
            return fail(QObject::tr("至少要写一项：add(添加标签)、remove(移除标签)、removePrefix(移除此前缀开头的标签)或 set(覆盖全部标签)"));
        if (action == QLatin1String("sync"))
            step.fileSubfolders = json.value("subfolders").toBool(false);  // 同步时是「连同子文件夹」，不是查找范围
        else if (!readFileScope(json, step, &detail))
            return fail(detail);
        const QString conflict = json.value("onConflict").toString(QStringLiteral("fail"));
        if (conflict == QLatin1String("fail"))
            step.tagConflict = Step::TagConflict::Fail;
        else if (conflict == QLatin1String("skip"))
            step.tagConflict = Step::TagConflict::Skip;
        else if (conflict == QLatin1String("move"))
            step.tagConflict = Step::TagConflict::Move;
        else if (conflict == QLatin1String("suffix"))
            step.tagConflict = Step::TagConflict::Suffix;
        else
            return fail(QObject::tr("onConflict 只能是 fail(报错)、skip(跳过该标签)、move(从原文件转移到此文件)或 suffix(自动加编号)"));
        step.saveAs = json.value("saveAs").toString().trimmed();
        if (!step.saveAs.isEmpty() && !isValidVariableName(step.saveAs))
            return fail(QObject::tr("变量名「%1」只能用字母、数字、下划线，不能以数字开头").arg(step.saveAs));
        const QString onFail = json.value("onFail").toString(QStringLiteral("fail"));
        if (onFail != QLatin1String("fail") && onFail != QLatin1String("continue"))
            return fail(QObject::tr("onFail 只能是 fail 或 continue"));
        step.continueOnFail = onFail == QLatin1String("continue");
        break;
    }
    case Type::Checksum: {
        // 输入来源：file(文件区) / path / hex / text，只能写一个
        static const char *const sourceKeys[] = {"file", "path", "hex", "text"};
        int sources = 0;
        for (int i = 0; i < 4; ++i) {
            if (json.contains(QLatin1String(sourceKeys[i]))) {
                ++sources;
                step.checksumSource = Step::ChecksumSource(i);
            }
        }
        if (sources != 1)
            return fail(QObject::tr("须写且只写一个输入来源：file(文件区中的文件)、path(电脑上的路径)、hex(十六进制字节)或 text(文本)"));
        const QString input = json.value(QLatin1String(sourceKeys[int(step.checksumSource)])).toString();
        if (step.checksumSource == Step::ChecksumSource::File) {
            step.file = input.trimmed();
            if (step.file.isEmpty())
                return fail(QObject::tr("文件 file 不能为空"));
            if (!FileStore::matchFromKey(json.value("fileBy").toString(), &step.fileBy))
                return fail(QObject::tr("fileBy 只能是 name(按名字找)或 tag(按标签找)，不写就两种都找"));
            if (!readFileScope(json, step, &detail))
                return fail(detail);
        } else {
            step.checksumInput = step.checksumSource == Step::ChecksumSource::Path ? input.trimmed() : input;
            if (step.checksumSource == Step::ChecksumSource::Path && step.checksumInput.isEmpty())
                return fail(QObject::tr("路径 path 不能为空"));
            if (step.checksumSource == Step::ChecksumSource::Hex && !hasVariable(input)) {
                QByteArray bytes;
                if (!Checksum::parseHexBytes(input, &bytes, &detail))
                    return fail(QObject::tr("十六进制字节 hex：%1").arg(detail));
            }
        }
        // 算法：model(预设名，不写是 CRC-32)或 spec(自定义参数)
        if (json.contains("spec")) {
            if (json.contains("model"))
                return fail(QObject::tr("model 和 spec 只能写一个"));
            step.checksum.preset.clear();
            if (!Checksum::specFromJson(json.value("spec").toObject(), &step.checksum.spec, &detail))
                return fail(detail);
        } else {
            const QString model = json.value("model").toString(QStringLiteral("CRC-32")).trimmed();
            if (model.contains(QLatin1String("${"))) {
                // 写变量(如 ${CRC_MODEL})：运行时按变量的值找预设
                step.checksum.preset = model;
            } else if (!Checksum::findPreset(model, &step.checksum.spec))
                return fail(QObject::tr("不认识的校验模型 model「%1」").arg(model));
            else {
                step.checksum.preset = Checksum::presetName(step.checksum.spec);
                if (step.checksum.preset.isEmpty())
                    step.checksum.preset = model;
            }
        }
        const QJsonObject range = json.value("range").toObject();
        for (const char *key : {"start", "end", "excludeTail"}) {
            const QJsonValue v = range.value(QLatin1String(key));
            if (!v.isUndefined() && (!v.isDouble() || v.toDouble() < 0 || v.toDouble() != std::floor(v.toDouble())))
                return fail(QObject::tr("range.%1 应为不小于 0 的整数").arg(QLatin1String(key)));
        }
        step.checksum.range = Checksum::ByteRange::fromJson(range);
        const QJsonObject output = json.value("output").toObject();
        const QString base = output.value("base").toString(QStringLiteral("hex"));
        if (base != QLatin1String("hex") && base != QLatin1String("dec") && base != QLatin1String("bin"))
            return fail(QObject::tr("output.base 只能是 hex、dec 或 bin"));
        const QString order = output.value("order").toString(QStringLiteral("big"));
        if (order != QLatin1String("big") && order != QLatin1String("little"))
            return fail(QObject::tr("output.order 只能是 big(高字节在前)或 little(低字节在前)"));
        step.checksum.output = Checksum::OutputFormat::fromJson(output);
        step.expect = json.value("expect").toString().trimmed();
        step.saveAs = json.value("saveAs").toString().trimmed();
        step.sizeAs = json.value("sizeAs").toString().trimmed();
        for (const QString &name : {step.saveAs, step.sizeAs}) {
            if (!name.isEmpty() && !isValidVariableName(name))
                return fail(QObject::tr("变量名「%1」只能用字母、数字、下划线，不能以数字开头").arg(name));
        }
        const QString onFail = json.value("onFail").toString(QStringLiteral("fail"));
        if (onFail != QLatin1String("fail") && onFail != QLatin1String("continue"))
            return fail(QObject::tr("onFail 只能是 fail 或 continue"));
        step.continueOnFail = onFail == QLatin1String("continue");
        break;
    }
    }

    out = std::move(step);
    return true;
}

QStringList Step::forEachVariables() const
{
    return {forEachAs,
            forEachAs + QStringLiteral("_NAME"),
            forEachAs + QStringLiteral("_PATH"),
            forEachAs + QStringLiteral("_SIZE"),
            forEachAs + QStringLiteral("_INDEX"),
            forEachAs + QStringLiteral("_EXT"),
            forEachAs + QStringLiteral("_MTIME")};
}

QStringList Step::fileActions()
{
    return {QStringLiteral("tag"),       QStringLiteral("move"),   QStringLiteral("rename"),
            QStringLiteral("favorite"),  QStringLiteral("unfavorite"), QStringLiteral("remove"),
            QStringLiteral("import"),    QStringLiteral("upload"), QStringLiteral("sync")};
}

FileStore::Scope Step::fileScope(const QString &expandedFolder) const
{
    FileStore::Scope scope;
    scope.scoped = fileScoped;
    QString folder = expandedFolder.trimmed();
    while (folder.endsWith(QLatin1Char('/')))
        folder.chop(1);
    scope.folder = folder;
    scope.subfolders = fileSubfolders;
    scope.newest = fileNewest;
    scope.caseSensitive = fileCaseSensitive;
    return scope;
}

std::vector<Check> Step::checks() const
{
    std::vector<Check> all;
    all.reserve(moreChecks.size() + 1);
    all.push_back(Check{variable, extract, condition});
    all.insert(all.end(), moreChecks.begin(), moreChecks.end());
    return all;
}

bool Step::hasLineCheck() const
{
    if (variable.isEmpty() && !extract.isChannel())
        return true;
    return std::any_of(moreChecks.begin(), moreChecks.end(), [](const Check &c) { return c.isLine(); });
}

bool Step::hasChannelCheck() const
{
    if (variable.isEmpty() && extract.isChannel())
        return true;
    return std::any_of(moreChecks.begin(), moreChecks.end(), [](const Check &c) { return c.isChannel(); });
}

void Step::writeMoreChecks(QJsonObject &json) const
{
    Automation::writeMoreChecks(json, moreChecks, anyCheck);
}

QJsonObject Step::toJson() const
{
    QJsonObject json{{"type", stepTypeName(type)}};
    if (!id.isEmpty())
        json.insert("id", id);

    switch (type) {
    case Type::ChannelSend:
        json.insert("action", channelAction);
        if (!channelProfile.isEmpty()) json.insert("profile", channelProfile);
        break;
    case Type::Send:
        if (!command.isEmpty()) {
            json.insert("command", command);
        } else {
            json.insert("data", inlineCommand.content);
            if (inlineCommand.format == Command::Format::Hex)
                json.insert("format", "hex");
            else
                json.insert("lineEnding", QString::fromLatin1(inlineCommand.lineEnding));
        }
        break;
    case Type::Wait:
        if (!bytes.isEmpty()) {
            json.insert("bytes", bytes);
        } else if (!expression.isEmpty()) {
            json.insert("expr", expression);
            if (extract.mode != Extract::Mode::WholeLine)
                json.insert("extract", extract.toJson());
        } else {
            json.insert("extract", extract.toJson());
            json.insert("condition", condition.toJson());
            writeMoreChecks(json);
        }
        json.insert("timeoutMs", timeoutMs);
        if (retries > 0)
            json.insert("retries", retries);
        if (resendOnRetry)
            json.insert("resend", true);
        if (!gotoTarget.isEmpty()) {
            json.insert("onTimeout", "goto");
            json.insert("goto", gotoTarget);
        } else if (continueOnTimeout) {
            json.insert("onTimeout", "continue");
        }
        if (!saveAs.isEmpty())
            json.insert("saveAs", saveAs);
        break;
    case Type::Delay:
        json.insert("ms", ms);
        break;
    case Type::If:
        if (!expression.isEmpty()) {
            json.insert("expr", expression);
        } else {
            if (!variable.isEmpty())
                json.insert("variable", variable);
            json.insert("extract", extract.toJson());
            json.insert("condition", condition.toJson());
            writeMoreChecks(json);
        }
        json.insert("then", stepsToJson(thenSteps));
        json.insert("else", stepsToJson(elseSteps));
        break;
    case Type::Log:
        json.insert("message", message);
        if (!level.isEmpty())
            json.insert("level", level);
        break;
    case Type::Repeat:
        if (forEach) {
            QJsonObject each{{forEachDisk ? "dir" : "folder", forEachFolder}};
            if (!forEachFilter.isEmpty())
                each.insert("filter", forEachFilter);
            if (forEachRecursive)
                each.insert("recursive", true);
            if (forEachAs != QLatin1String("F"))
                each.insert("as", forEachAs);
            if (forEachSort != QLatin1String("name"))
                each.insert("sort", forEachSort);
            if (fileRefresh)
                each.insert("refresh", true);
            json.insert("forEach", each);
            json.insert("steps", stepsToJson(repeatSteps));
            break;
        }
        if (times > 0)
            json.insert("times", times);
        if (hasUntil || whileMode) {
            QJsonObject cond;
            if (!expression.isEmpty()) {
                cond.insert("expr", expression);
            } else {
                cond.insert("extract", extract.toJson());
                cond.insert("condition", condition.toJson());
                if (!variable.isEmpty())
                    cond.insert("variable", variable);
                writeMoreChecks(cond);
            }
            json.insert(whileMode ? "while" : "until", cond);
        }
        json.insert("steps", stepsToJson(repeatSteps));
        break;
    case Type::Break:
    case Type::Continue:
        break;
    case Type::Goto:
        json.insert("target", gotoTarget);
        break;
    case Type::Set:
        json.insert("name", variable);
        json.insert("value", value);
        if (calc)
            json.insert("calc", true);
        break;
    case Type::Record: {
        json.insert("file", file);
        QJsonArray list;
        for (const auto &[name, value] : columns)
            list.append(QJsonObject{{"name", name}, {"value", value}});
        json.insert("columns", list);
        if (!recordTime)
            json.insert("time", false);
        if (continueOnFail)
            json.insert("onFail", "continue");
        break;
    }
    case Type::Run:
    case Type::Http:
        if (type == Type::Run) {
            json.insert("program", program);
            if (!arguments.isEmpty())
                json.insert("arguments", QJsonArray::fromStringList(arguments));
        } else {
            json.insert("method", method);
            json.insert("url", url);
            if (!headers.isEmpty()) {
                QJsonObject object;
                for (const auto &[name, value] : headers)
                    object.insert(name, value);
                json.insert("headers", object);
            }
            if (!body.isEmpty())
                json.insert("body", body);
        }
        json.insert("timeoutMs", timeoutMs);
        if (!saveAs.isEmpty())
            json.insert("saveAs", saveAs);
        if (!codeAs.isEmpty())
            json.insert("codeAs", codeAs);
        if (continueOnFail)
            json.insert("onFail", "continue");
        break;
    case Type::Script:
        json.insert("code", code);
        if (!saveAs.isEmpty())
            json.insert("saveAs", saveAs);
        if (continueOnFail)
            json.insert("onFail", "continue");
        break;
    case Type::Extension: {
        json.insert("step", extensionStep);
        QJsonObject object;
        for (const auto &[name, value] : extensionArgs)
            object.insert(name, value);
        if (!object.isEmpty())
            json.insert("args", object);
        if (!saveAs.isEmpty())
            json.insert("saveAs", saveAs);
        if (continueOnFail)
            json.insert("onFail", "continue");
        break;
    }
    case Type::File: {
        if (!file.isEmpty() || fileAction != QLatin1String("sync"))
            json.insert("file", file);
        json.insert("action", fileAction);
        if (!fileTo.isEmpty() || fileAction == QLatin1String("move") || fileAction == QLatin1String("import"))
            json.insert("to", fileTo);
        if (hasFileImportTo)
            json.insert("importTo", fileImportTo);
        if (!tagsSet.isEmpty() || (fileAction == QLatin1String("tag") && tagsAdd.isEmpty() && tagsRemove.isEmpty()
                                   && tagRemovePrefix.isEmpty()))
            json.insert("set", QJsonArray::fromStringList(tagsSet));
        if (!saveAs.isEmpty())
            json.insert("saveAs", saveAs);
        if (!tagsAdd.isEmpty())
            json.insert("add", QJsonArray::fromStringList(tagsAdd));
        if (!tagsRemove.isEmpty())
            json.insert("remove", QJsonArray::fromStringList(tagsRemove));
        if (!tagRemovePrefix.isEmpty())
            json.insert("removePrefix", tagRemovePrefix);
        if (tagConflict != TagConflict::Fail)
            json.insert("onConflict", tagConflict == TagConflict::Skip     ? "skip"
                                      : tagConflict == TagConflict::Move   ? "move"
                                                                           : "suffix");
        writeFileScope(*this, json);
        if (continueOnFail)
            json.insert("onFail", "continue");
        break;
    }
    case Type::Checksum: {
        static const char *const sourceKeys[] = {"file", "path", "hex", "text"};
        const bool fromFile = checksumSource == ChecksumSource::File;
        json.insert(QLatin1String(sourceKeys[int(checksumSource)]), fromFile ? file : checksumInput);
        if (fromFile && fileBy != FileStore::Match::Any)
            json.insert("fileBy", FileStore::matchKey(fileBy));
        if (fromFile)
            writeFileScope(*this, json);
        if (!checksum.preset.isEmpty())
            json.insert("model", checksum.preset);
        else
            json.insert("spec", Checksum::specToJson(checksum.spec));
        if (!checksum.range.isWhole())
            json.insert("range", checksum.range.toJson());
        if (checksum.output != Checksum::OutputFormat{})
            json.insert("output", checksum.output.toJson());
        if (!expect.isEmpty())
            json.insert("expect", expect);
        if (!saveAs.isEmpty())
            json.insert("saveAs", saveAs);
        if (!sizeAs.isEmpty())
            json.insert("sizeAs", sizeAs);
        if (continueOnFail)
            json.insert("onFail", "continue");
        break;
    }
    case Type::Modbus:
        json.insert("request", modbusRequest);
        if (timeoutMs != Step::kDefaultModbusTimeoutMs)
            json.insert("timeoutMs", timeoutMs);
        if (!saveAs.isEmpty())
            json.insert("saveAs", saveAs);
        if (continueOnFail)
            json.insert("onFail", "continue");
        break;
    case Type::Notify:
        json.insert("message", message);
        if (waitForUser)
            json.insert("wait", true);
        break;
    case Type::Sound:
        json.insert("sound", sound);
        if (durationMs > 0)
            json.insert("durationMs", durationMs);
        break;
    case Type::Return:
        json.insert("result", success ? "success" : "fail");
        if (!message.isEmpty())
            json.insert("message", message);
        if (!value.isEmpty())
            json.insert("value", value);
        break;
    case Type::Call:
        json.insert("flow", flow);
        if (!callArgs.isEmpty()) {
            QJsonObject args;
            for (const auto &[name, val] : callArgs)
                args.insert(name, val);
            json.insert("args", args);
        }
        if (!saveAs.isEmpty())
            json.insert("saveAs", saveAs);
        if (continueOnFail)
            json.insert("onFail", "continue");
        break;
    case Type::Transfer:
        json.insert("file", file);
        if (fileBy != FileStore::Match::Any)
            json.insert("fileBy", FileStore::matchKey(fileBy));
        writeFileScope(*this, json);
        if (ownTransferOptions)
            json.insert("transfer", transferOptions.toJson());
        if (continueOnFail)
            json.insert("onFail", "continue");
        break;
    }
    return json;
}

QStringList Flow::paramNames() const
{
    QStringList names;
    names.reserve(params.size());
    for (const auto &[pName, def] : params) {
        Q_UNUSED(def);
        names.append(pName);
    }
    return names;
}

QStringList Flow::localNames() const
{
    QStringList names;
    names.reserve(locals.size());
    for (const auto &[lName, init] : locals) {
        Q_UNUSED(init);
        names.append(lName);
    }
    return names;
}

QStringList stepVariableNames(const Flow &flow)
{
    QStringList names = runtimeVariableNames(flow.steps);
    for (const QString &name : runtimeVariableNames(flow.cleanup)) {
        if (!names.contains(name))
            names.append(name);
    }
    return names;
}

QStringList runtimeVariableNames(const Flow &flow)
{
    QStringList names = stepVariableNames(flow);
    for (const auto &[pName, def] : flow.params) {
        Q_UNUSED(def);
        if (!names.contains(pName))
            names.append(pName);
    }
    for (const auto &[lName, init] : flow.locals) {
        Q_UNUSED(init);
        if (!names.contains(lName))
            names.append(lName);
    }
    return names;
}

bool Flow::fromJson(const QJsonObject &json, Flow &out, QString *error)
{
    auto scalarText = [](const QJsonValue &v, QString *text) {
        if (v.isUndefined() || v.isNull()) {
            *text = QString();
            return true;
        }
        if (v.isString()) {
            *text = v.toString();
            return true;
        }
        if (v.isDouble()) {
            *text = QString::number(v.toDouble(), 'g', 15);
            return true;
        }
        if (v.isBool()) {
            *text = v.toBool() ? QStringLiteral("true") : QStringLiteral("false");
            return true;
        }
        return false;
    };

    Flow flow;
    flow.id = json.value("id").toString().trimmed();
    if (flow.id.isEmpty()) {
        if (error)
            *error = QObject::tr("流程要有编号 id");
        return false;
    }
    flow.name = json.value("name").toString(flow.id);
    const QString where = QObject::tr("流程「%1」").arg(flow.id);

    QStringList seenParams;
    if (json.contains("params")) {
        const QJsonValue raw = json.value("params");
        if (raw.isArray()) {
            for (const QJsonValue &item : raw.toArray()) {
                QString pName;
                QString def;
                if (item.isString()) {
                    pName = item.toString().trimmed();
                } else if (item.isObject()) {
                    const QJsonObject obj = item.toObject();
                    pName = obj.value("name").toString().trimmed();
                    if (!scalarText(obj.value("default"), &def)) {
                        if (error)
                            *error = QObject::tr("%1：参数「%2」的默认值应为文本、数字或布尔值").arg(where, pName);
                        return false;
                    }
                } else {
                    if (error)
                        *error = QObject::tr("%1：params 列表项应为参数名或对象").arg(where);
                    return false;
                }
                if (!isValidVariableName(pName)) {
                    if (error)
                        *error = QObject::tr("%1：参数名「%2」格式不正确").arg(where, pName);
                    return false;
                }
                if (seenParams.contains(pName)) {
                    if (error)
                        *error = QObject::tr("%1：参数「%2」重复定义").arg(where, pName);
                    return false;
                }
                seenParams.append(pName);
                flow.params.append({pName, def});
            }
        } else if (raw.isObject()) {
            const QJsonObject obj = raw.toObject();
            for (auto it = obj.begin(); it != obj.end(); ++it) {
                const QString pName = it.key().trimmed();
                QString def;
                if (!isValidVariableName(pName)) {
                    if (error)
                        *error = QObject::tr("%1：参数名「%2」格式不正确").arg(where, pName);
                    return false;
                }
                if (!scalarText(it.value(), &def)) {
                    if (error)
                        *error = QObject::tr("%1：参数「%2」的默认值应为文本、数字或布尔值").arg(where, pName);
                    return false;
                }
                seenParams.append(pName);
                flow.params.append({pName, def});
            }
        } else {
            if (error)
                *error = QObject::tr("%1：params 应为数组或对象").arg(where);
            return false;
        }
    }

    QStringList seenLocals;
    if (json.contains("locals")) {
        const QJsonValue raw = json.value("locals");
        auto addLocal = [&](const QString &lName, const QJsonValue &val) {
            if (!isValidVariableName(lName)) {
                if (error)
                    *error = QObject::tr("%1：局部变量名「%2」格式不正确").arg(where, lName);
                return false;
            }
            if (seenParams.contains(lName)) {
                if (error)
                    *error = QObject::tr("%1：局部变量「%2」与参数重名").arg(where, lName);
                return false;
            }
            if (seenLocals.contains(lName)) {
                if (error)
                    *error = QObject::tr("%1：局部变量「%2」重复定义").arg(where, lName);
                return false;
            }
            QString init;
            if (!scalarText(val, &init)) {
                if (error)
                    *error = QObject::tr("%1：局部变量「%2」的初值应为文本、数字或布尔值").arg(where, lName);
                return false;
            }
            seenLocals.append(lName);
            flow.locals.append({lName, init});
            return true;
        };
        if (raw.isObject()) {
            const QJsonObject obj = raw.toObject();
            for (auto it = obj.begin(); it != obj.end(); ++it) {
                if (!addLocal(it.key().trimmed(), it.value()))
                    return false;
            }
        } else if (raw.isArray()) {
            for (const QJsonValue &item : raw.toArray()) {
                if (item.isString()) {
                    if (!addLocal(item.toString().trimmed(), QJsonValue()))
                        return false;
                } else if (item.isObject()) {
                    const QJsonObject obj = item.toObject();
                    if (!addLocal(obj.value("name").toString().trimmed(), obj.value("value")))
                        return false;
                } else {
                    if (error)
                        *error = QObject::tr("%1：locals 列表项应为变量名或对象").arg(where);
                    return false;
                }
            }
        } else {
            if (error)
                *error = QObject::tr("%1：locals 应为对象或数组").arg(where);
            return false;
        }
    }

    if (json.contains("runInputs")) {
        if (!json.value("runInputs").isObject()) {
            if (error) *error = QObject::tr("%1：runInputs 应为对象").arg(where);
            return false;
        }
        flow.runInputs.emplace();
        const auto inputs = json.value("runInputs").toObject();
        for (auto it = inputs.constBegin(); it != inputs.constEnd(); ++it) {
            if (!isValidVariableName(it.key()) || seenParams.contains(it.key())
                || flow.localNames().contains(it.key()) || !it.value().isObject()) {
                if (error) *error = QObject::tr("%1：运行参数「%2」应对应全局变量，设置应为对象").arg(where, it.key());
                return false;
            }
            VariableInput input;
            const auto problems = VariableInput::readSettings(it.value().toObject(), input);
            if (!problems.isEmpty()) {
                if (error) *error = QObject::tr("%1：运行参数「%2」：%3").arg(where, it.key(), problems.join(QStringLiteral("；")));
                return false;
            }
            input.ask = true;
            flow.runInputs->insert(it.key(), input);
        }
    }
    if (!stepsFromJson(json.value("steps").toArray(), flow.steps, where, error))
        return false;
    if (json.contains("cleanup")) {
        if (!json.value("cleanup").isArray()) {
            if (error)
                *error = QObject::tr("%1：cleanup 应为步骤数组").arg(where);
            return false;
        }
        if (!stepsFromJson(json.value("cleanup").toArray(), flow.cleanup, QObject::tr("%1的收尾步骤").arg(where), error))
            return false;
    }
    out = std::move(flow);
    return true;
}

QJsonObject Flow::toJson(bool includeRunInputs) const
{
    QJsonObject json{{"id", id}, {"name", name}};
    if (!params.isEmpty()) {
        QJsonArray list;
        for (const auto &[pName, def] : params) {
            if (def.isEmpty())
                list.append(pName);
            else
                list.append(QJsonObject{{"name", pName}, {"default", def}});
        }
        json.insert("params", list);
    }
    if (!locals.isEmpty()) {
        // 写成数组保留声明顺序：后面的局部变量初值可以引用前面的(${A})，JSON 对象会按键名重新排序
        QJsonArray list;
        for (const auto &[lName, init] : locals) {
            if (init.isEmpty())
                list.append(lName);
            else
                list.append(QJsonObject{{"name", lName}, {"value", init}});
        }
        json.insert("locals", list);
    }
    json.insert("steps", stepsToJson(steps));
    if (includeRunInputs && runInputs) {
        QJsonObject inputs;
        for (auto it = runInputs->constBegin(); it != runInputs->constEnd(); ++it) {
            auto object = it.value().settingsJson();
            object.remove("ask");
            inputs.insert(it.key(), object);
        }
        json.insert("runInputs", inputs);
    }
    if (!cleanup.empty())
        json.insert("cleanup", stepsToJson(cleanup));
    return json;
}

} // namespace Automation
