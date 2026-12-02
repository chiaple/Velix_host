#include "ai/agenttools.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>

#include "automation/automationstore.h"
#include "automation/flow.h"
#include "automation/flowcode.h"
#include "automation/flowvalidator.h"
#include "automation/rule.h"
#include "automation/variables.h"
#include "data/commandstore.h"
#include "data/filestore.h"

namespace Ai {

namespace {

QJsonObject stringProp(const QString &desc)
{
    return QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                       {QStringLiteral("description"), desc}};
}

QJsonObject intProp(const QString &desc)
{
    return QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")},
                       {QStringLiteral("description"), desc}};
}

QJsonObject boolProp(const QString &desc)
{
    return QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")},
                       {QStringLiteral("description"), desc}};
}

QJsonObject makeSchema(const QJsonObject &props, const QStringList &required = {})
{
    QJsonObject schema{{QStringLiteral("type"), QStringLiteral("object")},
                       {QStringLiteral("properties"), props}};
    if (!required.isEmpty())
        schema.insert(QStringLiteral("required"), QJsonArray::fromStringList(required));
    return schema;
}

} // namespace

QList<ToolSpec> defaultTools()
{
    return {
        {
            QStringLiteral("get_automation_overview"),
            QStringLiteral("Read current Velix automation profile: all flows (in FlowCode syntax), rules, global variables, and file area entries."),
            makeSchema({}),
            false,
        },
        {
            QStringLiteral("validate_flow_code"),
            QStringLiteral("Validate a FlowCode flow definition (syntax + cross-flow validation). Always call this before proposing upsert_flow."),
            makeSchema({{QStringLiteral("code"), stringProp(QStringLiteral("Complete FlowCode block starting with 'flow <Id> ... { ... }'"))}} ,
                       {QStringLiteral("code")}),
            false,
        },
        {
            QStringLiteral("get_channels"),
            QStringLiteral("Read the list of active channels and their latest numeric values."),
            makeSchema({}),
            false,
        },
        {
            QStringLiteral("get_recent_terminal"),
            QStringLiteral("Read the most recent terminal log lines (device replies, sent commands, automation logs)."),
            makeSchema({{QStringLiteral("lines"), intProp(QStringLiteral("Number of recent lines to return (default 60, max 200)"))}}),
            false,
        },
        {
            QStringLiteral("upsert_flow"),
            QStringLiteral("Create or replace an automation flow in the current profile using validated FlowCode. Requires user approval."),
            makeSchema({{QStringLiteral("code"), stringProp(QStringLiteral("Validated FlowCode block starting with 'flow <Id> ... { ... }'"))}} ,
                       {QStringLiteral("code")}),
            true,
        },
        {
            QStringLiteral("set_global_variable"),
            QStringLiteral("Create or update a global variable in the current automation profile. Requires user approval."),
            makeSchema({{QStringLiteral("name"), stringProp(QStringLiteral("Variable name (letters, digits, underscore, not starting with digit)"))},
                        {QStringLiteral("value"), stringProp(QStringLiteral("String value to assign"))}},
                       {QStringLiteral("name"), QStringLiteral("value")}),
            true,
        },
        {
            QStringLiteral("send_command"),
            QStringLiteral("Send a text or hex command directly to the connected hardware device. Requires user approval."),
            makeSchema({{QStringLiteral("data"), stringProp(QStringLiteral("Text or hex bytes (e.g. 'AT' or 'AA 55 01')"))},
                        {QStringLiteral("hex"), boolProp(QStringLiteral("True to send hex bytes, false for text (default false)"))},
                        {QStringLiteral("line_ending"), stringProp(QStringLiteral("Line ending for text mode: '\\r\\n', '\\n', '\\r', or '' (default '\\r\\n')"))}} ,
                       {QStringLiteral("data")}),
            true,
        },
        {
            QStringLiteral("run_flow"),
            QStringLiteral("Start executing an automation flow by its ID. Requires user approval."),
            makeSchema({{QStringLiteral("flow_id"), stringProp(QStringLiteral("Flow ID to start"))}} ,
                       {QStringLiteral("flow_id")}),
            true,
        },
    };
}

bool toolRequiresApproval(const QString &name)
{
    for (const ToolSpec &t : defaultTools()) {
        if (t.name == name)
            return t.requiresApproval;
    }
    return true;
}

QString toolDisplayTitle(const QString &name)
{
    if (name == QLatin1String("get_automation_overview")) return QObject::tr("读取自动化方案");
    if (name == QLatin1String("validate_flow_code")) return QObject::tr("校验流程代码");
    if (name == QLatin1String("get_channels")) return QObject::tr("读取通道列表");
    if (name == QLatin1String("get_recent_terminal")) return QObject::tr("读取终端日志");
    if (name == QLatin1String("upsert_flow")) return QObject::tr("写入自动化流程");
    if (name == QLatin1String("set_global_variable")) return QObject::tr("设置全局变量");
    if (name == QLatin1String("send_command")) return QObject::tr("发送设备指令");
    if (name == QLatin1String("run_flow")) return QObject::tr("运行自动化流程");
    return name;
}

namespace {

QString describeAction(const ToolCall &call);

} // namespace

QString describeApproval(const ToolCall &call, const ToolHost &host)
{
    QString text = describeAction(call);
    const bool reloads = call.name == QLatin1String("upsert_flow") || call.name == QLatin1String("set_global_variable");
    if (reloads && host.isFlowRunning && host.isFlowRunning())
        text = QObject::tr("⚠ 当前有流程正在运行，执行后会停止该流程。") + QStringLiteral("\n\n") + text;
    return text;
}

namespace {

QString describeAction(const ToolCall &call)
{
    if (call.name == QLatin1String("upsert_flow")) {
        const QString code = call.arguments.value(QStringLiteral("code")).toString().trimmed();
        Automation::Flow parsed;
        QString err;
        int errLine = 0;
        if (Automation::FlowCode::parse(code, &parsed, &err, &errLine)) {
            return QObject::tr("创建或更新流程「%1」(%2)，共 %3 步：\n\n%4")
                .arg(parsed.name, parsed.id)
                .arg(parsed.steps.size())
                .arg(Automation::FlowCode::format(parsed));
        }
        return QObject::tr("写入流程代码：\n\n%1").arg(code);
    }
    if (call.name == QLatin1String("set_global_variable")) {
        return QObject::tr("设置全局变量 %1 = \"%2\"")
            .arg(call.arguments.value(QStringLiteral("name")).toString(),
                 call.arguments.value(QStringLiteral("value")).toString());
    }
    if (call.name == QLatin1String("send_command")) {
        const bool isHex = call.arguments.value(QStringLiteral("hex")).toBool(false);
        const QString data = call.arguments.value(QStringLiteral("data")).toString();
        return isHex ? QObject::tr("向设备发送 HEX：%1").arg(data)
                     : QObject::tr("向设备发送文本：%1").arg(data);
    }
    if (call.name == QLatin1String("run_flow")) {
        return QObject::tr("启动自动化流程「%1」").arg(call.arguments.value(QStringLiteral("flow_id")).toString());
    }
    return QString::fromUtf8(QJsonDocument(call.arguments).toJson(QJsonDocument::Indented));
}

} // namespace

ToolResult executeTool(const ToolCall &call, const ToolHost &host)
{
    if (call.name == QLatin1String("get_automation_overview")) {
        if (!host.automation)
            return {false, QStringLiteral("AutomationStore is unavailable.")};
        QStringList out;
        out.append(QStringLiteral("## Global Variables"));
        if (host.automation->variables().isEmpty()) {
            out.append(QStringLiteral("(none)"));
        } else {
            for (auto it = host.automation->variables().cbegin(); it != host.automation->variables().cend(); ++it)
                out.append(QStringLiteral("- %1 = \"%2\"").arg(it.key(), it.value()));
        }
        out.append(QStringLiteral("\n## Flows (FlowCode)"));
        if (host.automation->flows().isEmpty()) {
            out.append(QStringLiteral("(none)"));
        } else {
            for (const Automation::Flow &f : host.automation->flows()) {
                out.append(Automation::FlowCode::format(f));
                out.append(QString());
            }
        }
        out.append(QStringLiteral("## Rules (trigger rules that start flows automatically, JSON)"));
        if (host.automation->rules().isEmpty()) {
            out.append(QStringLiteral("(none)"));
        } else {
            for (const Automation::Rule &rule : host.automation->rules())
                out.append(QStringLiteral("- ") + QString::fromUtf8(QJsonDocument(rule.toJson()).toJson(QJsonDocument::Compact)));
        }
        out.append(QString());
        out.append(QStringLiteral("## Files"));
        if (!host.files || host.files->count() == 0) {
            out.append(QStringLiteral("(none)"));
        } else {
            for (int i = 0; i < host.files->count(); ++i) {
                const FileEntry &fe = host.files->at(i);
                out.append(QStringLiteral("- %1 (tags: %2)").arg(fe.name, fe.tags.join(QStringLiteral(", "))));
            }
        }
        return {true, out.join(QLatin1Char('\n'))};
    }

    if (call.name == QLatin1String("validate_flow_code")) {
        const QString code = call.arguments.value(QStringLiteral("code")).toString();
        Automation::Flow parsed;
        QString err;
        int errLine = 0;
        if (!Automation::FlowCode::parse(code, &parsed, &err, &errLine))
            return {false, QStringLiteral("Parse error (line %1): %2").arg(errLine).arg(err)};
        QList<Automation::Flow> all = host.automation ? host.automation->flows() : QList<Automation::Flow>{};
        bool replaced = false;
        for (Automation::Flow &f : all) {
            if (f.id == parsed.id) {
                f = parsed;
                replaced = true;
                break;
            }
        }
        if (!replaced)
            all.append(parsed);
        const QStringList problems = Automation::validateFlows(all, host.commands);
        if (!problems.isEmpty())
            return {false, QStringLiteral("Validation errors:\n- %1").arg(problems.join(QStringLiteral("\n- ")))};
        return {true, QStringLiteral("OK: Flow '%1' (%2 steps) is valid.").arg(parsed.id).arg(parsed.steps.size())};
    }

    if (call.name == QLatin1String("get_channels")) {
        if (!host.readChannels)
            return {false, QStringLiteral("Channel reader is unavailable.")};
        const auto list = host.readChannels();
        if (list.isEmpty())
            return {true, QStringLiteral("(no channels)")};
        QStringList lines;
        for (const auto &[name, val] : list)
            lines.append(QStringLiteral("- %1 = %2").arg(name).arg(val, 0, 'g', 10));
        return {true, lines.join(QLatin1Char('\n'))};
    }

    if (call.name == QLatin1String("get_recent_terminal")) {
        if (!host.readRecentTerminal)
            return {false, QStringLiteral("Terminal reader is unavailable.")};
        const int maxLines = qBound(1, call.arguments.value(QStringLiteral("lines")).toInt(60), 200);
        const QStringList lines = host.readRecentTerminal(maxLines);
        return {true, lines.isEmpty() ? QStringLiteral("(terminal is empty)") : lines.join(QLatin1Char('\n'))};
    }

    if (call.name == QLatin1String("upsert_flow")) {
        if (!host.automation)
            return {false, QStringLiteral("AutomationStore is unavailable.")};
        const QString code = call.arguments.value(QStringLiteral("code")).toString();
        Automation::Flow parsed;
        QString err;
        int errLine = 0;
        if (!Automation::FlowCode::parse(code, &parsed, &err, &errLine))
            return {false, QStringLiteral("Parse error (line %1): %2").arg(errLine).arg(err)};
        QJsonObject cfg = host.automation->toJson();
        QJsonArray flows = cfg.value(QStringLiteral("flows")).toArray();
        bool replaced = false;
        for (int i = 0; i < flows.size(); ++i) {
            if (flows.at(i).toObject().value(QStringLiteral("id")).toString() == parsed.id) {
                flows.replace(i, parsed.toJson());
                replaced = true;
                break;
            }
        }
        if (!replaced)
            flows.append(parsed.toJson());
        cfg.insert(QStringLiteral("flows"), flows);
        QStringList errors;
        if (!host.automation->load(cfg, host.commands, &errors))
            return {false, QStringLiteral("Failed to save flow:\n%1").arg(errors.join(QLatin1Char('\n')))};
        return {true, QStringLiteral("Saved flow '%1' (%2).").arg(parsed.id, parsed.name)};
    }

    if (call.name == QLatin1String("set_global_variable")) {
        if (!host.automation)
            return {false, QStringLiteral("AutomationStore is unavailable.")};
        const QString name = call.arguments.value(QStringLiteral("name")).toString().trimmed();
        const QString value = call.arguments.value(QStringLiteral("value")).toString();
        if (!Automation::isValidVariableName(name))
            return {false, QStringLiteral("Invalid variable name: %1").arg(name)};
        QJsonObject cfg = host.automation->toJson();
        QJsonObject vars = cfg.value(QStringLiteral("variables")).toObject();
        if (vars.value(name).isObject()) {
            QJsonObject entry = vars.value(name).toObject();
            entry.insert(QStringLiteral("value"), value);
            vars.insert(name, entry);
        } else {
            vars.insert(name, value);
        }
        cfg.insert(QStringLiteral("variables"), vars);
        QStringList errors;
        if (!host.automation->load(cfg, host.commands, &errors))
            return {false, QStringLiteral("Failed to update variable:\n%1").arg(errors.join(QLatin1Char('\n')))};
        return {true, QStringLiteral("Set global variable %1 = \"%2\".").arg(name, value)};
    }

    if (call.name == QLatin1String("send_command")) {
        if (!host.sendToDevice)
            return {false, QStringLiteral("Device sender is unavailable.")};
        const QString data = call.arguments.value(QStringLiteral("data")).toString();
        const bool isHex = call.arguments.value(QStringLiteral("hex")).toBool(false);
        const QString ending = call.arguments.contains(QStringLiteral("line_ending"))
                                   ? call.arguments.value(QStringLiteral("line_ending")).toString()
                                   : QStringLiteral("\r\n");
        QString error;
        if (!host.sendToDevice(data, isHex, ending.toLatin1(), &error))
            return {false, error.isEmpty() ? QStringLiteral("Send failed.") : error};
        return {true, QStringLiteral("Sent command: %1").arg(data)};
    }

    if (call.name == QLatin1String("run_flow")) {
        if (!host.startFlow)
            return {false, QStringLiteral("Flow runner is unavailable.")};
        const QString flowId = call.arguments.value(QStringLiteral("flow_id")).toString().trimmed();
        QString error;
        if (!host.startFlow(flowId, &error))
            return {false, error.isEmpty() ? QStringLiteral("Failed to start flow.") : error};
        return {true, QStringLiteral("Started flow '%1'.").arg(flowId)};
    }

    return {false, QStringLiteral("Unknown tool: %1").arg(call.name)};
}

QString exampleFlowCode()
{
    return QStringLiteral(
        "flow ReadCrc \"读取 CRC\" (TARGET = \"7583\") {\n"
        "    local CRC\n"
        "    local RETRY = \"0\"\n"
        "    while expr(Number(RETRY) < 3) max 5 {\n"
        "        send \"crc\"\n"
        "        CRC = wait after(\"CRC:\", 1, 4) exists timeout 2000ms on_timeout continue\n"
        "        if expr(String(CRC) == TARGET) {\n"
        "            log \"CRC OK ${CRC}\" level \"success\"\n"
        "            return ok \"done\" value \"${CRC}\"\n"
        "        }\n"
        "        RETRY = calc \"RETRY + 1\"\n"
        "        delay 500ms\n"
        "    }\n"
        "    return fail \"CRC mismatch\"\n"
        "}\n");
}

QString defaultSystemPrompt()
{
    return QStringLiteral(
        "You are the built-in AI engineering assistant inside Velix, a hardware serial/protocol/oscilloscope/automation host.\n"
        "Respond concisely in the user's language (default Chinese).\n"
        "You can inspect current flows, global variables, channels, and recent terminal logs via read-only tools.\n"
        "Any write or hardware action (upsert_flow, set_global_variable, send_command, run_flow) requires user approval.\n"
        "Always call validate_flow_code BEFORE calling upsert_flow so your FlowCode is guaranteed valid.\n\n"
        "## Velix FlowCode Syntax (1:1 synced with Visual View)\n"
        "flow <Id> \"<Display Name>\" (<PARAM1>, <PARAM2> = \"default\") {\n"
        "    local <VAR> = \"init\"\n"
        "    send \"text\" [ending \"\"] | send hex \"AA 55\" | send cmd \"cmdId\"\n"
        "    [@\"Label\"] [VAR =] wait [after(\"kw\", pos, len) | regex(\"pat\") | contains \"s\" | expr(<js>) | bytes \"79 | 1F\"] [exists | == \"v\" | != \"v\"] timeout 2000ms [retries 2 resend] [on_timeout continue | goto \"Label\"]\n"
        "    delay 500ms\n"
        "    VAR = \"text\" | VAR = calc \"N + 1\"\n"
        "    if [expr(<js>) | var VAR != \"${TARGET}\" nocase] { ... } [else if ... { ... }] [else { ... }]\n"
        "    while expr(<js>) [max 10] { ... }  // supports break / continue\n"
        "    repeat 3 [until expr(<js>)] { ... }\n"
        "    [RET =] call <SubFlowId>(P1=\"v1\") [on_fail continue]\n"
        "    transfer [tag | name] \"${TARGET}\" [on_fail continue]\n"
        "    log \"msg\" [level \"warning\"] | sound \"done\" | notify \"msg\" [wait]\n"
        "    record \"result.csv\" { \"SN\" = \"${SN}\", \"Result\" = \"PASS\" } [no_time] [on_fail continue]\n"
        "    [OUT, CODE =] run \"python3\" [\"check.py\", \"${SN}\"] timeout 5000ms [on_fail continue]\n"
        "    [RESP, STATUS =] http POST \"http://host/api\" [headers { \"X-Key\": \"1\" }] [body \"{...}\"] timeout 3000ms\n"
        "    [RES =] script [on_fail continue] \"\"\"\n<JavaScript: vars.NAME, line, ch(\"channel\"), log(...); return false = fail>\n    \"\"\"\n"
        "    channel_send start|stop|once [profile \"p1\"]\n"
        "    @StepName log \"...\"   then   goto \"StepName\"\n"
        "    return ok|fail [\"msg\"] [value \"${RET}\"]\n"
        "}\n"
        "Text in quotes is a string; bare numbers and durations (1000ms) are numbers. In expr(...) variables that look like\n"
        "numbers are numbers: use String(VAR) before string methods.\n\n"
        "## Example\n"
        "```flowcode\n")
        + exampleFlowCode() + QStringLiteral("```\n");
}

} // namespace Ai
