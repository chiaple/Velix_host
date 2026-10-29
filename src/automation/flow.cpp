#include "automation/flow.h"

#include <QObject>

#include "automation/variables.h"

#include <algorithm>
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

} // namespace

QString stepTypeName(Step::Type type)
{
    for (const TypeName &item : kTypeNames) {
        if (item.type == type)
            return QLatin1String(item.name);
    }
    return QString();
}

bool Step::fromJson(const QJsonObject &json, Step &out, const QString &where, QString *error)
{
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
        return fail(QObject::tr("步骤类型不认识，可以用 send、wait、delay、if、log、return、call、transfer、sound"));
    step.type = found->type;
    step.id = json.value("id").toString();

    QString detail;
    // wait 和 if 都要"提取 + 条件"。wait 可以简写成 "match": "C"，意思是"整行包含 C"
    auto readCheck = [&](bool allowMatch) {
        if (allowMatch && json.contains("match")) {
            step.extract = Extract();  // 整行
            step.condition.op = Condition::Op::Contains;
            step.condition.expected = json.value("match").toString();
            if (step.condition.expected.isEmpty())
                return fail(QObject::tr("match 不能是空的"));
            return true;
        }
        if (!json.contains("condition"))
            return fail(allowMatch ? QObject::tr("要写等什么：match，或者 extract + condition")
                                   : QObject::tr("要写判断条件 condition"));
        if (!Extract::fromJson(json.value("extract").toObject(), step.extract, &detail))
            return fail(QObject::tr("提取方式：%1").arg(detail));
        if (!Condition::fromJson(json.value("condition").toObject(), step.condition, &detail))
            return fail(QObject::tr("条件：%1").arg(detail));
        return true;
    };

    switch (step.type) {
    case Type::Send: {
        step.command = json.value("command").toString();
        if (!step.command.isEmpty())
            break;
        step.inlineCommand.content = json.value("data").toString();
        step.inlineCommand.format = json.value("format").toString() == QLatin1String("hex") ? Command::Format::Hex
                                                                                          : Command::Format::Text;
        step.inlineCommand.lineEnding = json.value("lineEnding").toString(QStringLiteral("\r\n")).toLatin1();
        if (step.inlineCommand.content.isEmpty())
            return fail(QObject::tr("要写发什么：command(指令台里的指令编号)或者 data"));
        bool ok = false;
        step.inlineCommand.payload(&ok);
        if (!ok && !hasVariable(step.inlineCommand.content))  // 有 ${变量} 的换完再查
            return fail(QObject::tr("十六进制 \"%1\" 写错了").arg(step.inlineCommand.content));
        break;
    }
    case Type::Wait: {
        if (!readCheck(true))
            return false;
        step.timeoutMs = json.value("timeoutMs").toInt(1000);
        step.retries = json.value("retries").toInt(0);
        step.resendOnRetry = json.value("resend").toBool(false);
        const QString onTimeout = json.value("onTimeout").toString(QStringLiteral("fail"));
        if (onTimeout != QLatin1String("fail") && onTimeout != QLatin1String("continue"))
            return fail(QObject::tr("onTimeout 只能是 fail 或 continue"));
        step.continueOnTimeout = onTimeout == QLatin1String("continue");
        if (step.timeoutMs <= 0)
            return fail(QObject::tr("timeoutMs 要大于 0"));
        if (step.retries < 0)
            return fail(QObject::tr("retries 不能是负数"));
        break;
    }
    case Type::Delay:
        step.ms = json.value("ms").toInt(-1);
        if (step.ms < 0)
            return fail(QObject::tr("要写延时多少毫秒 ms"));
        break;
    case Type::If:
        if (!readCheck(false))
            return false;
        if (!stepsFromJson(json.value("then").toArray(), step.thenSteps, where + QObject::tr(" → then "), error))
            return false;
        if (!stepsFromJson(json.value("else").toArray(), step.elseSteps, where + QObject::tr(" → else "), error))
            return false;
        break;
    case Type::Log:
        step.message = json.value("message").toString();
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
        break;
    }
    case Type::Call: {
        step.flow = json.value("flow").toString();
        if (step.flow.isEmpty())
            return fail(QObject::tr("要写调用哪个流程 flow"));
        const QString onFail = json.value("onFail").toString(QStringLiteral("fail"));
        if (onFail != QLatin1String("fail") && onFail != QLatin1String("continue"))
            return fail(QObject::tr("onFail 只能是 fail 或 continue"));
        step.continueOnFail = onFail == QLatin1String("continue");
        break;
    }
    case Type::Transfer: {
        step.file = json.value("file").toString().trimmed();
        if (step.file.isEmpty())
            return fail(QObject::tr("要写传哪个文件 file(文件区里的文件)"));
        if (!FileStore::matchFromKey(json.value("fileBy").toString(), &step.fileBy))
            return fail(QObject::tr("fileBy 只能是 name(按名字找)或 tag(按标签找)，不写就两种都找"));
        if (json.contains("transfer")) {  // 不写就用文件区里设好的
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
    }

    out = std::move(step);
    return true;
}

QJsonObject Step::toJson() const
{
    QJsonObject json{{"type", stepTypeName(type)}};
    if (!id.isEmpty())
        json.insert("id", id);

    switch (type) {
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
        json.insert("extract", extract.toJson());
        json.insert("condition", condition.toJson());
        json.insert("timeoutMs", timeoutMs);
        if (retries > 0)
            json.insert("retries", retries);
        if (resendOnRetry)
            json.insert("resend", true);
        if (continueOnTimeout)
            json.insert("onTimeout", "continue");
        break;
    case Type::Delay:
        json.insert("ms", ms);
        break;
    case Type::If:
        json.insert("extract", extract.toJson());
        json.insert("condition", condition.toJson());
        json.insert("then", stepsToJson(thenSteps));
        json.insert("else", stepsToJson(elseSteps));
        break;
    case Type::Log:
        json.insert("message", message);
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
        break;
    case Type::Call:
        json.insert("flow", flow);
        if (continueOnFail)
            json.insert("onFail", "continue");
        break;
    case Type::Transfer:
        json.insert("file", file);
        if (fileBy != FileStore::Match::Any)
            json.insert("fileBy", FileStore::matchKey(fileBy));
        if (ownTransferOptions)
            json.insert("transfer", transferOptions.toJson());
        if (continueOnFail)
            json.insert("onFail", "continue");
        break;
    }
    return json;
}

bool Flow::fromJson(const QJsonObject &json, Flow &out, QString *error)
{
    Flow flow;
    flow.id = json.value("id").toString().trimmed();
    if (flow.id.isEmpty()) {
        if (error)
            *error = QObject::tr("流程要有编号 id");
        return false;
    }
    flow.name = json.value("name").toString(flow.id);
    if (!stepsFromJson(json.value("steps").toArray(), flow.steps, QObject::tr("流程「%1」").arg(flow.id), error))
        return false;
    out = std::move(flow);
    return true;
}

QJsonObject Flow::toJson() const
{
    return {{"id", id}, {"name", name}, {"steps", stepsToJson(steps)}};
}

} // namespace Automation
