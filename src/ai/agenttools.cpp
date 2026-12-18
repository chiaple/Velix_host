#include "ai/agenttools.h"

#include <QBuffer>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QVariant>

#include <algorithm>
#include <cmath>
#include <limits>

#include "automation/automationstore.h"
#include "automation/flow.h"
#include "automation/flowcode.h"
#include "automation/flowvalidator.h"
#include "automation/profilestore.h"
#include "automation/rule.h"
#include "automation/variables.h"
#include "comm/checksum.h"
#include "comm/customprotocol.h"
#include "comm/customprotocolstore.h"
#include "data/channelprofiles.h"
#include "data/channelstore.h"
#include "data/commandloop.h"
#include "data/commandstore.h"
#include "data/filestore.h"
#include "data/framelog.h"
#include "data/functiondefinition.h"
#include "data/functionmanager.h"
#include "data/pluginregistry.h"
#include "data/timewindow.h"

namespace Ai {

namespace {

// 文件区三种东西不混放：关联文件夹、在线文件夹里是真实文件，AI 只能改导入的零散文件和普通文件夹
const QString kSourceFolderRefusal = QStringLiteral(
    "Linked folders and online folders contain real files on this computer or in the online location; "
    "files cannot be moved into or out of them, and their subfolders cannot be created, renamed or removed here. "
    "Ask the user to do it in the file area, where it changes the real files.");

}  // namespace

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

QJsonObject numProp(const QString &desc)
{
    return QJsonObject{{QStringLiteral("type"), QStringLiteral("number")},
                       {QStringLiteral("description"), desc}};
}

QJsonObject boolProp(const QString &desc)
{
    return QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")},
                       {QStringLiteral("description"), desc}};
}

QJsonObject objProp(const QString &desc)
{
    return QJsonObject{{QStringLiteral("type"), QStringLiteral("object")},
                       {QStringLiteral("description"), desc}};
}

QJsonObject arrProp(const QString &desc)
{
    return QJsonObject{{QStringLiteral("type"), QStringLiteral("array")},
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

QString compactJson(const QJsonObject &obj)
{
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

QString prettyJson(const QJsonObject &obj)
{
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Indented));
}

int resolveChannelKey(const ChannelStore *store, const QJsonValue &val)
{
    if (!store || val.isNull() || val.isUndefined())
        return -1;
    if (val.isDouble()) {
        const int idx = val.toInt(-1);
        return (idx >= 0 && idx < store->count()) ? idx : -1;
    }
    const QString s = val.toString().trimmed();
    bool ok = false;
    const int idx = s.toInt(&ok);
    if (ok && idx >= 0 && idx < store->count())
        return idx;
    return store->findChannel(s);
}

QString frameKindName(FrameLog::Kind kind)
{
    switch (kind) {
    case FrameLog::Kind::Frame: return QStringLiteral("frame");
    case FrameLog::Kind::Text: return QStringLiteral("text");
    case FrameLog::Kind::Info: return QStringLiteral("info");
    case FrameLog::Kind::Discarded: return QStringLiteral("discarded");
    case FrameLog::Kind::Unknown: return QStringLiteral("unknown");
    }
    return QStringLiteral("unknown");
}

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
        if (call.arguments.value(QStringLiteral("remove")).toBool(false))
            return QObject::tr("删除全局变量 %1").arg(call.arguments.value(QStringLiteral("name")).toString());
        return QObject::tr("设置全局变量 %1 = \"%2\"")
            .arg(call.arguments.value(QStringLiteral("name")).toString(),
                 call.arguments.value(QStringLiteral("value")).toString());
    }
    if (call.name == QLatin1String("send_command")) {
        if (call.arguments.contains(QStringLiteral("command_id")))
            return QObject::tr("发送已保存指令：%1").arg(call.arguments.value(QStringLiteral("command_id")).toString());
        const bool isHex = call.arguments.value(QStringLiteral("hex")).toBool(false);
        const QString data = call.arguments.value(QStringLiteral("data")).toString();
        return isHex ? QObject::tr("向设备发送 HEX：%1").arg(data)
                     : QObject::tr("向设备发送文本：%1").arg(data);
    }
    if (call.name == QLatin1String("manage_workspace_tile")
        && call.arguments.value(QStringLiteral("action")).toString() == QLatin1String("operate")) {
        const QJsonValue value = call.arguments.value(QStringLiteral("value"));
        const QString tile = call.arguments.value(QStringLiteral("tile")).toVariant().toString();
        return value.isUndefined() || value.isNull()
                   ? QObject::tr("操作控件「%1」(向设备发送它设置的命令)").arg(tile)
                   : QObject::tr("操作控件「%1」：%2(向设备发送它设置的命令)").arg(tile, value.toVariant().toString());
    }
    if (call.name == QLatin1String("manage_workspace_page")) {
        const QString action = call.arguments.value(QStringLiteral("action")).toString();
        const QString name = call.arguments.value(QStringLiteral("name")).toString();
        if (action == QLatin1String("save_template"))
            return QObject::tr("将页面保存为模板「%1」(已有同名模板时覆盖)").arg(name);
        if (action == QLatin1String("remove_template"))
            return QObject::tr("删除模板「%1」").arg(name);
    }
    if (call.name == QLatin1String("run_flow")) {
        return QObject::tr("启动自动化流程「%1」").arg(call.arguments.value(QStringLiteral("flow_id")).toString());
    }
    if (call.name == QLatin1String("manage_channels")) {
        const QString action = call.arguments.value(QStringLiteral("action")).toString();
        const QString profileId = call.arguments.value(QStringLiteral("profile_id")).toString();
        if (action == QLatin1String("select_channel_profile_auto"))
            return QObject::tr("切换通道模板为自动模式（按设备 #ID 匹配）");
        if (action == QLatin1String("save_channel_profile"))
            return QObject::tr("将当前通道保存为模板「%1」").arg(profileId);
        if (action == QLatin1String("set_channel_profile_device_id"))
            return QObject::tr("设置通道模板「%1」的匹配 #ID 为「%2」")
                .arg(profileId, call.arguments.value(QStringLiteral("device_id")).toString());
        if (action == QLatin1String("copy_channel_profile"))
            return QObject::tr("复制通道模板「%1」为「%2」")
                .arg(profileId, call.arguments.value(QStringLiteral("new_name")).toString());
        if (action == QLatin1String("export_channel_profile"))
            return QObject::tr("导出通道模板「%1」").arg(profileId);
        if (action == QLatin1String("import_channel_profile"))
            return QObject::tr("导入通道模板");
    }
    if (call.name == QLatin1String("control_connection")
        && call.arguments.value(QStringLiteral("action")).toString() == QLatin1String("reset_modbus_stats")) {
        return QObject::tr("清零 Modbus 通信统计");
    }
    if (call.name == QLatin1String("control_ui_and_settings")) {
        const QString action = call.arguments.value(QStringLiteral("action")).toString();
        if (action == QLatin1String("check_updates")) return QObject::tr("检查软件更新");
        if (action == QLatin1String("list_plugins")) return QObject::tr("查看已加载插件与状态");
        if (action == QLatin1String("set_plugin_disabled"))
            return QObject::tr("%1插件：%2")
                .arg(call.arguments.value(QStringLiteral("enabled")).toBool(true) ? QObject::tr("停用") : QObject::tr("启用"),
                     call.arguments.value(QStringLiteral("path")).toString());
        if (action == QLatin1String("list_shortcuts")) return QObject::tr("查看全局快捷键设置");
        if (action == QLatin1String("set_shortcut"))
            return QObject::tr("设置快捷键「%1」为「%2」")
                .arg(call.arguments.value(QStringLiteral("id")).toString(),
                     call.arguments.value(QStringLiteral("key")).toString());
        if (action == QLatin1String("reset_shortcuts")) return QObject::tr("恢复全部默认快捷键");
        if (action == QLatin1String("list_languages")) return QObject::tr("查看界面语言列表");
        if (action == QLatin1String("set_language"))
            return QObject::tr("设置界面语言为「%1」（重启后生效）").arg(call.arguments.value(QStringLiteral("code")).toString());
    }
    if (call.name == QLatin1String("http_request")) {
        const QString method = call.arguments.value(QStringLiteral("method")).toString(QStringLiteral("GET")).toUpper();
        const QString url = call.arguments.value(QStringLiteral("url")).toString();
        const QString saveTo = call.arguments.value(QStringLiteral("save_to")).toString().trimmed();
        if (!saveTo.isEmpty())
            return QObject::tr("下载网络资源：%1 %2\n保存至：%3").arg(method, url, saveTo);
        return QObject::tr("发起网络请求：%1 %2").arg(method, url);
    }
    if (call.name == QLatin1String("manage_local_files")) {
        const QString action = call.arguments.value(QStringLiteral("action")).toString();
        const QString path = call.arguments.value(QStringLiteral("path")).toString();
        return QObject::tr("本地文件操作（%1）：%2").arg(action, path);
    }
    return prettyJson(call.arguments);
}

} // namespace

QList<ToolSpec> defaultTools()
{
    return {
        // ---- 只读查询工具 ----
        {
            QStringLiteral("get_app_state"),
            QStringLiteral("Inspect overall Velix application state: connection status/kind/settings, available connection kinds, protocol & available protocols, recording status, running flow monitor, sidebar, time window & trigger, and counts."),
            makeSchema({}),
            false,
        },
        {
            QStringLiteral("get_channels"),
            QStringLiteral("Read channel metadata and values. Optionally pass 'channel' (index or name/address) and 'samples' (count up to 200) to inspect recent samples and min/max/avg statistics."),
            makeSchema({
                {QStringLiteral("channel"), stringProp(QStringLiteral("Optional channel index, display name, device name, or address"))},
                {QStringLiteral("samples"), intProp(QStringLiteral("Optional number of recent frames to sample for that channel (1-200)"))},
            }),
            false,
        },
        {
            QStringLiteral("get_recent_terminal"),
            QStringLiteral("Read the most recent terminal log lines (device replies, sent commands, automation logs)."),
            makeSchema({{QStringLiteral("lines"), intProp(QStringLiteral("Number of recent lines to return (default 60, max 200)"))}}),
            false,
        },
        {
            QStringLiteral("get_recent_frames"),
            QStringLiteral("Read recent raw/decoded frames from FrameLog (hex bytes, parsed values, discard reasons). Set enable_capture=true to turn on frame capture first if inactive."),
            makeSchema({
                {QStringLiteral("count"), intProp(QStringLiteral("Number of records (default 30, max 100)"))},
                {QStringLiteral("enable_capture"), boolProp(QStringLiteral("Optional: true to acquire FrameLog capture so incoming frames are recorded"))},
            }),
            false,
        },
        {
            QStringLiteral("get_workspace_layout"),
            QStringLiteral("Read full workspace layout: grid dimensions (240 columns x 5px rows), visibleRows, all pages and tiles with indices, types, titles, grid rects (x,y,w,h), minW/minH, settings, availableTileTypes, and pageTemplates."),
            makeSchema({}),
            false,
        },
        {
            QStringLiteral("get_automation_overview"),
            QStringLiteral("Read current Velix automation profile & global resources: all profiles, variables (including metadata), flows (FlowCode), rules (JSON), onConnect, manualSend, saved commands, and file area entries."),
            makeSchema({}),
            false,
        },
        {
            QStringLiteral("validate_flow_code"),
            QStringLiteral("Validate a FlowCode flow definition (syntax + cross-flow validation). Always call this before upsert_flow."),
            makeSchema({{QStringLiteral("code"), stringProp(QStringLiteral("Complete FlowCode block starting with 'flow <Id> ... { ... }'"))}} ,
                       {QStringLiteral("code")}),
            false,
        },
        {
            QStringLiteral("get_functions_and_protocols"),
            QStringLiteral("Read all signal processing functions (definitions, outputs, enabled, errors), installed C++ processor plugins, custom protocol definitions, and channel send profiles."),
            makeSchema({}),
            false,
        },
        {
            QStringLiteral("compute_checksum"),
            QStringLiteral("Compute CRC/checksum (1-64 bit, 21 presets or custom CrcSpec) on hex bytes, UTF-8 text, or a local/file-area file, and optionally compare against an expected value."),
            makeSchema({
                {QStringLiteral("preset"), stringProp(QStringLiteral("Preset name such as CRC-32, CRC-16/MODBUS, CRC-8 (default CRC-32)"))},
                {QStringLiteral("spec"), objProp(QStringLiteral("Optional custom CrcSpec JSON {width, poly, init, xorOut, refIn, refOut} (used when preset is omitted/empty)"))},
                {QStringLiteral("hex"), stringProp(QStringLiteral("Hex bytes string (e.g. 'AA 55 01 02')"))},
                {QStringLiteral("text"), stringProp(QStringLiteral("UTF-8 text input"))},
                {QStringLiteral("file_path"), stringProp(QStringLiteral("Local file path on disk"))},
                {QStringLiteral("file_id"), stringProp(QStringLiteral("File area ID, name, or tag"))},
                {QStringLiteral("range"), objProp(QStringLiteral("Optional ByteRange JSON {start, end, excludeTail}"))},
                {QStringLiteral("output"), objProp(QStringLiteral("Optional OutputFormat JSON {base:'hex'|'dec'|'bin', bigEndian, prefix, uppercase}"))},
                {QStringLiteral("expected"), stringProp(QStringLiteral("Optional expected checksum text to compare against"))},
            }),
            false,
        },

        // ---- 工作台页面与控件操控 ----
        {
            QStringLiteral("manage_workspace_page"),
            QStringLiteral("Manage workspace pages and layout state. action: select_group | add | add_template | save_template | remove_template | switch | rename | close | set_screen | set_locked | reset_default | undo | redo. "
                           "save_template stores a page (tiles, positions, settings) as a user template on this computer (same name overwrites); "
                           "remove_template deletes a user template (built-in ones cannot be removed). Templates are listed in get_workspace_layout.pageTemplates (custom=true for user templates)."),
            makeSchema({
                {QStringLiteral("action"), stringProp(QStringLiteral("One of: select_group, add, add_template, save_template, remove_template, switch, rename, close, set_screen, set_locked, reset_default, undo, redo"))},
                {QStringLiteral("remote"), boolProp(QStringLiteral("For select_group: true for remote pages, false for local pages"))},
                {QStringLiteral("page"), intProp(QStringLiteral("Target page index (0-based, omit or -1 for current page)"))},
                {QStringLiteral("name"), stringProp(QStringLiteral("Page name (for add/rename) or template name (for add_template/save_template/remove_template)"))},
                {QStringLiteral("description"), stringProp(QStringLiteral("Optional template description (for save_template)"))},
                {QStringLiteral("screen"), boolProp(QStringLiteral("For set_screen: enable big-screen dark mode"))},
                {QStringLiteral("locked"), boolProp(QStringLiteral("For set_locked: lock/unlock workspace layout"))},
            }, {QStringLiteral("action")}),
            true,
        },
        {
            QStringLiteral("manage_workspace_tile"),
            QStringLiteral("Add, move, resize, configure, remove, arrange, or operate tiles on a workspace page (grid is 240 columns x 5px rows; tiles smoothly animate & auto-avoid overlap). "
                           "action: add | move | update | remove | arrange | operate. "
                           "operate = act on a control exactly like the user does, sending the tile's own configured command: "
                           "slider/knob value=number, button (value unused), switch value=true/false, select value=option text or index. "
                           "To change a device setpoint that a control already sends (e.g. a speed slider), ALWAYS use operate instead of send_command or updating the tile's settings: "
                           "the device protocol may differ from what you would guess, and update only changes what is displayed."),
            makeSchema({
                {QStringLiteral("action"), stringProp(QStringLiteral("One of: add, move, update, remove, arrange, operate"))},
                {QStringLiteral("value"), stringProp(QStringLiteral("For operate: number for slider/knob (e.g. '900'), 'true'/'false' for switch, option text or index for select"))},
                {QStringLiteral("page"), intProp(QStringLiteral("Target page index (0-based, omit or -1 for current page)"))},
                {QStringLiteral("tile"), stringProp(QStringLiteral("Target tile index (0-based) or title substring for move/update/remove"))},
                {QStringLiteral("type"), stringProp(QStringLiteral("Tile type for add (e.g. waveform, console, value, button, switch, slider, knob, number, flowstatus, filebrowser, video, gauge, indicator, static, bars, heatmap, array, xy, trajectory, rotor, attitude, bode, waterfall, frames, params, enum, joystick, image, feed, or plugin:...)"))},
                {QStringLiteral("title"), stringProp(QStringLiteral("New title for add or update"))},
                {QStringLiteral("x"), intProp(QStringLiteral("Grid column x (0-239)"))},
                {QStringLiteral("y"), intProp(QStringLiteral("Grid row y (>=0)"))},
                {QStringLiteral("w"), intProp(QStringLiteral("Grid width w (columns)"))},
                {QStringLiteral("h"), intProp(QStringLiteral("Grid height h (rows of 5px)"))},
                {QStringLiteral("settings"), objProp(QStringLiteral("Tile settings JSON object (for add/update; merged into existing settings unless merge=false). For video tiles, settings.subtitle supports {path, track, offsetMs, resetOffset}."))},
                {QStringLiteral("merge"), boolProp(QStringLiteral("For update: true to merge settings keys (default true), false to replace"))},
                {QStringLiteral("placements"), arrProp(QStringLiteral("For arrange: array of {tile: indexOrTitle, x, y, w, h}"))},
                {QStringLiteral("preset"), stringProp(QStringLiteral("For arrange without placements: grid | left_right | top_bottom | focus_first"))},
            }, {QStringLiteral("action")}),
            true,
        },

        // ---- 连接、协议与指令发送 ----
        {
            QStringLiteral("control_connection"),
            QStringLiteral("Control device connection and data protocol. action: connect | disconnect | configure | set_protocol | reset_modbus_stats."),
            makeSchema({
                {QStringLiteral("action"), stringProp(QStringLiteral("One of: connect, disconnect, configure, set_protocol, reset_modbus_stats"))},
                {QStringLiteral("kind"), stringProp(QStringLiteral("Connection kind (e.g. serial, simulated, tcpClient, tcpServer, udp, websocket, mqtt, modbus, rtt, memory, can, canbus, ssh, csv, replay)"))},
                {QStringLiteral("settings"), objProp(QStringLiteral("Connection panel settings JSON patch (merged into target panel). Modbus addressBase is 0 or 1 for decimal command targets. Stored points[].address always uses zero-based protocol offsets."))},
                {QStringLiteral("protocol"), stringProp(QStringLiteral("Protocol key: auto | justfloat | text | custom:<name> | plugin:<type>"))},
            }, {QStringLiteral("action")}),
            true,
        },
        {
            QStringLiteral("send_command"),
            QStringLiteral("Send a text/hex command directly to the connected device, or trigger a saved command by command_id. "
                           "For Modbus, check addressBase before using decimal targets. Named points, full Modscan references and 0x protocol offsets are independent of addressBase. Commands: 'W name value', 'W 40101 5', 'W 00001 1,0,1', "
                           "'W16 @2 40001 1.5 float32 cdab' (function code, slave, type, word order optional), "
                           "'R 30001 2' (one-off read; the result line is 'MODBUS READ target values'), 'RAW 03 00 00 00 02' (raw PDU)."),
            makeSchema({
                {QStringLiteral("command_id"), stringProp(QStringLiteral("Optional saved Command ID to send directly"))},
                {QStringLiteral("data"), stringProp(QStringLiteral("Text or hex bytes (e.g. 'AT' or 'AA 55 01')"))},
                {QStringLiteral("hex"), boolProp(QStringLiteral("True to send hex bytes, false for text (default false)"))},
                {QStringLiteral("line_ending"), stringProp(QStringLiteral("Line ending for text mode: CRLF, LF, CR or NONE (default CRLF)"))},
                {QStringLiteral("value"), stringProp(QStringLiteral("Number filled into ${value} of a saved command (command_id)"))},
            }),
            true,
        },
        {
            QStringLiteral("manage_commands"),
            QStringLiteral("Manage saved custom commands and loop sending. action: upsert | remove | move | rename_group | start_loop | stop_loop | stop_all_loops."),
            makeSchema({
                {QStringLiteral("action"), stringProp(QStringLiteral("One of: upsert, remove, move, rename_group, start_loop, stop_loop, stop_all_loops"))},
                {QStringLiteral("id"), stringProp(QStringLiteral("Command ID"))},
                {QStringLiteral("name"), stringProp(QStringLiteral("Display name"))},
                {QStringLiteral("content"), stringProp(QStringLiteral("Command text or hex string"))},
                {QStringLiteral("hex"), boolProp(QStringLiteral("True for Hex format, false for Text"))},
                {QStringLiteral("format"), stringProp(QStringLiteral("text | hex | modbus (overrides hex). modbus content is one Modbus command line, e.g. 'W06 40101 ${value}' or 'R03 40001 2'"))},
                {QStringLiteral("line_ending"), stringProp(QStringLiteral("Text line ending"))},
                {QStringLiteral("group"), stringProp(QStringLiteral("Group name (empty = ungrouped)"))},
                {QStringLiteral("before_id"), stringProp(QStringLiteral("For move: place before this command ID"))},
                {QStringLiteral("new_name"), stringProp(QStringLiteral("For rename_group: new group name"))},
                {QStringLiteral("interval_ms"), intProp(QStringLiteral("Loop interval in ms (>=10)"))},
                {QStringLiteral("checksum"), stringProp(QStringLiteral("None | Sum8 | Xor8 | Crc16Modbus | Crc16Ccitt | Crc32"))},
                {QStringLiteral("checksum_from"), intProp(QStringLiteral("Start byte offset for checksum"))},
                {QStringLiteral("checksum_big_endian"), boolProp(QStringLiteral("Checksum byte order"))},
            }, {QStringLiteral("action")}),
            true,
        },

        // ---- 自动化流程、规则、变量、方案 ----
        {
            QStringLiteral("upsert_flow"),
            QStringLiteral("Create or replace an automation flow in the current profile using validated FlowCode."),
            makeSchema({{QStringLiteral("code"), stringProp(QStringLiteral("Validated FlowCode block starting with 'flow <Id> ... { ... }'"))}} ,
                       {QStringLiteral("code")}),
            true,
        },
        {
            QStringLiteral("remove_flow"),
            QStringLiteral("Delete an automation flow by its ID from the current profile."),
            makeSchema({{QStringLiteral("flow_id"), stringProp(QStringLiteral("Flow ID to remove"))}},
                       {QStringLiteral("flow_id")}),
            true,
        },
        {
            QStringLiteral("manage_rule"),
            QStringLiteral("Manage automation trigger rules. action: upsert | remove | set_enabled."),
            makeSchema({
                {QStringLiteral("action"), stringProp(QStringLiteral("One of: upsert, remove, set_enabled"))},
                {QStringLiteral("rule"), objProp(QStringLiteral("Complete Rule JSON object for upsert. A line rule may add a condition group: "
                                                                 "\"and\": [{extract, condition}, ...] (all hold) or \"or\": [...] (any holds); "
                                                                 "all checks test lines or all test channels"))},
                {QStringLiteral("rule_id"), stringProp(QStringLiteral("Rule ID for remove/set_enabled"))},
                {QStringLiteral("enabled"), boolProp(QStringLiteral("For set_enabled"))},
            }, {QStringLiteral("action")}),
            true,
        },
        {
            QStringLiteral("set_global_variable"),
            QStringLiteral("Create, update, or remove a global variable in the current automation profile, with optional ask/label/choices/min/max/keep metadata."),
            makeSchema({
                {QStringLiteral("name"), stringProp(QStringLiteral("Variable name (letters, digits, underscore, not starting with digit)"))},
                {QStringLiteral("value"), stringProp(QStringLiteral("String value to assign"))},
                {QStringLiteral("remove"), boolProp(QStringLiteral("True to delete this variable"))},
                {QStringLiteral("keep"), boolProp(QStringLiteral("Keep/share value across runs & controls"))},
                {QStringLiteral("ask"), boolProp(QStringLiteral("Prompt user before running flow"))},
                {QStringLiteral("label"), stringProp(QStringLiteral("Prompt label"))},
                {QStringLiteral("choices"), arrProp(QStringLiteral("Optional array of allowed string choices"))},
                {QStringLiteral("choices_from"), stringProp(QStringLiteral("Optional generated choices instead of choices: checksumModels (all checksum models) | fileFolders (the file area's current folders, live) | empty to clear"))},
                {QStringLiteral("min"), numProp(QStringLiteral("Optional numeric minimum"))},
                {QStringLiteral("max"), numProp(QStringLiteral("Optional numeric maximum"))},
            }, {QStringLiteral("name")}),
            true,
        },
        {
            QStringLiteral("run_flow"),
            QStringLiteral("Start executing an automation flow by its ID (optionally from a step index)."),
            makeSchema({
                {QStringLiteral("flow_id"), stringProp(QStringLiteral("Flow ID to start"))},
                {QStringLiteral("from_step"), intProp(QStringLiteral("Optional 0-based outermost step index"))},
            }, {QStringLiteral("flow_id")}),
            true,
        },
        {
            QStringLiteral("control_automation"),
            QStringLiteral("Stop running flow, switch/create/rename/remove automation profiles, or configure onConnect & manualSend. "
                           "action: stop_flow | switch_profile | create_profile | rename_profile | remove_profile | set_on_connect | set_manual_send."),
            makeSchema({
                {QStringLiteral("action"), stringProp(QStringLiteral("Action name"))},
                {QStringLiteral("profile_index"), intProp(QStringLiteral("Profile index (0-based)"))},
                {QStringLiteral("name"), stringProp(QStringLiteral("Profile name (for lookup, create, rename)"))},
                {QStringLiteral("flow_id"), stringProp(QStringLiteral("For set_on_connect (empty to disable)"))},
                {QStringLiteral("delay_ms"), intProp(QStringLiteral("For set_on_connect delay in ms"))},
                {QStringLiteral("manual_send"), stringProp(QStringLiteral("For set_manual_send: ask | allow"))},
            }, {QStringLiteral("action")}),
            true,
        },

        // ---- 通道、function、自定义协议、通道发送、时间轴与触发 ----
        {
            QStringLiteral("manage_channels"),
            QStringLiteral("Manage channels, aliases, units, static channels, data clearing, and channel profiles. "
                           "action: rename | set_unit | clear_data | trim_empty | remove_virtual | remove_all_static | set_static | switch_channel_profile | select_channel_profile_auto | save_channel_profile | set_channel_profile_device_id | copy_channel_profile | export_channel_profile | import_channel_profile | remove_channel_profile."),
            makeSchema({
                {QStringLiteral("action"), stringProp(QStringLiteral("Action name"))},
                {QStringLiteral("channel"), stringProp(QStringLiteral("Channel index or name/address"))},
                {QStringLiteral("name"), stringProp(QStringLiteral("New alias (empty restores default) or static channel name"))},
                {QStringLiteral("unit"), stringProp(QStringLiteral("New unit (empty restores default)"))},
                {QStringLiteral("value"), numProp(QStringLiteral("Numeric value for set_static"))},
                {QStringLiteral("keep"), intProp(QStringLiteral("For trim_empty: keep first N actual channels"))},
                {QStringLiteral("profile_id"), stringProp(QStringLiteral("Channel profile name or #ID"))},
                {QStringLiteral("device_id"), stringProp(QStringLiteral("Optional #ID matched by channel profile"))},
                {QStringLiteral("new_name"), stringProp(QStringLiteral("Target name for copy_channel_profile"))},
                {QStringLiteral("path"), stringProp(QStringLiteral("Optional JSON file path for export_channel_profile / import_channel_profile"))},
                {QStringLiteral("template_json"), objProp(QStringLiteral("Inline template JSON for import_channel_profile"))},
            }, {QStringLiteral("action")}),
            true,
        },
        {
            QStringLiteral("manage_function"),
            QStringLiteral("Create, edit, enable/disable, restart, or remove signal processing functions (FunctionDefinition JSON). "
                           "action: add | update | remove | set_enabled | restart. Only C++ runs on the data path (no formulas, no JavaScript). Two kinds: "
                           "kind 'graph' = built-in operations, one output: graph = {source: channel|sine|square|triangle|noise|constant|time, "
                           "channel, amplitude, frequency (Hz), phase (rad), constant, sampleRate, steps: [{op, value, value2}], "
                           "condition: {enabled, op: > >= < <= == !=, value, true, false}}. Steps run top to bottom on the current value; ops: "
                           "+ - * / pow min max (value = operand), abs round floor ceil square sqrt, clamp (value = low, value2 = high), "
                           "movingAverage (value = N 2..1000), rms windowMax windowMin delay (value = N), lowPass highPass (value = coefficient 0..1), "
                           "lowPassHz highPassHz (value = cutoff Hz), kalman (value = q, value2 = r), derivative integral accumulate, "
                           "peakFrequency (value = FFT N), fftAmplitude (value = FFT N, value2 = Hz). value / value2 / condition values may be a number, "
                           "a channel name or ${variable}. Run mode follows the source (channel = input, others = generate). "
                           "kind 'plugin' = installed C++ processor plugin (see processorPlugins in get_functions_and_protocols): "
                           "plugin = {type, params: {...}, inputs: [channel / number / ${variable}]}; the plugin's results go to outputs in order. "
                           "Example: {name:'Power', kind:'graph', graph:{source:'channel', channel:'U', steps:[{op:'*', value:'I'}]}, "
                           "outputs:[{key:'value', name:'Power', unit:'W'}]}"),
            makeSchema({
                {QStringLiteral("action"), stringProp(QStringLiteral("One of: add, update, remove, set_enabled, restart"))},
                {QStringLiteral("index"), intProp(QStringLiteral("Function index (0-based)"))},
                {QStringLiteral("id"), stringProp(QStringLiteral("Function ID or name"))},
                {QStringLiteral("enabled"), boolProp(QStringLiteral("For set_enabled"))},
                {QStringLiteral("definition"), objProp(QStringLiteral("FunctionDefinition JSON: {name, kind:'graph'|'plugin', graph | plugin, outputs:[{key,name,unit,color}], enabled, runMode:'input'|'generate' (plugin only), sampleRate, everyFrames, everyMs}"))},
            }, {QStringLiteral("action")}),
            true,
        },
        {
            QStringLiteral("manage_custom_protocol"),
            QStringLiteral("Create, update, or remove custom protocol definitions (format binary or text; JavaScript script protocols are retired and cannot be created). action: upsert | remove."),
            makeSchema({
                {QStringLiteral("action"), stringProp(QStringLiteral("One of: upsert, remove"))},
                {QStringLiteral("name"), stringProp(QStringLiteral("Protocol name (used as key custom:<name>)"))},
                {QStringLiteral("definition"), objProp(QStringLiteral("CustomProtocolDefinition JSON for upsert"))},
            }, {QStringLiteral("action")}),
            true,
        },
        {
            QStringLiteral("manage_channel_send"),
            QStringLiteral("Configure and start/stop periodic channel-to-device sending profiles. action: upsert_profile | remove_profile | start | stop | once."),
            makeSchema({
                {QStringLiteral("action"), stringProp(QStringLiteral("One of: upsert_profile, remove_profile, start, stop, once"))},
                {QStringLiteral("profile_id"), stringProp(QStringLiteral("Profile ID (omit or 'default' for default sender)"))},
                {QStringLiteral("name"), stringProp(QStringLiteral("Profile display name"))},
                {QStringLiteral("channel"), stringProp(QStringLiteral("Source channel name"))},
                {QStringLiteral("format"), stringProp(QStringLiteral("Template format, e.g. 'SET,{value}\\n'"))},
                {QStringLiteral("interval_ms"), intProp(QStringLiteral("Send interval in ms"))},
                {QStringLiteral("mode"), stringProp(QStringLiteral("interval | follow_data"))},
                {QStringLiteral("command_id"), stringProp(QStringLiteral("Optional bound Command ID"))},
            }, {QStringLiteral("action")}),
            true,
        },
        {
            QStringLiteral("control_time_window"),
            QStringLiteral("Control shared oscilloscope TimeWindow: pause/resume, window_frames, scroll_back, frame_interval_us, timestamp_channel/unit_us, cursors A/B, and trigger settings."),
            makeSchema({
                {QStringLiteral("paused"), boolProp(QStringLiteral("Pause or resume waveforms"))},
                {QStringLiteral("window_frames"), intProp(QStringLiteral("Number of frames visible on screen"))},
                {QStringLiteral("scroll_back"), intProp(QStringLiteral("Frames scrolled back while paused"))},
                {QStringLiteral("frame_interval_us"), numProp(QStringLiteral("Manual frame interval in microseconds (0 = frame numbers)"))},
                {QStringLiteral("timestamp_channel"), stringProp(QStringLiteral("Channel name used as timestamp (empty to disable)"))},
                {QStringLiteral("timestamp_unit_us"), numProp(QStringLiteral("Microseconds per unit of timestamp channel (1, 1000, 1e6)"))},
                {QStringLiteral("cursors_shown"), boolProp(QStringLiteral("Show/hide measurement cursors A & B"))},
                {QStringLiteral("cursor_a"), intProp(QStringLiteral("Frame number for cursor A"))},
                {QStringLiteral("cursor_b"), intProp(QStringLiteral("Frame number for cursor B"))},
                {QStringLiteral("trigger"), objProp(QStringLiteral("Trigger JSON patch: {enabled, channel (index or name), edge:'rising'|'falling'|'either', level, hysteresis, mode:'auto'|'normal'|'single', position, width, slope, autoExport}"))},
            }),
            true,
        },

        // ---- 文件区、传输、录制、数据导出、终端与设置 ----
        {
            QStringLiteral("manage_files_and_recording"),
            QStringLiteral("Manage file area, file transfer, recording (.vxrec), CSV/MF4 data export, and terminal state (non-blocking). "
                           "action: add_file | update_file | remove_file | add_folder | rename_folder | remove_folder | move_file | find_missing | refresh_folder | save_to_local | checksum_folder | send_file | cancel_transfer | start_recording | stop_recording | add_marker | export_csv | export_mdf | clear_terminal | set_terminal_options. "
                           "refresh_folder lists an online folder without downloading its contents. checksum_folder opens the batch checksum panel and can download its online files."),
            makeSchema({
                {QStringLiteral("action"), stringProp(QStringLiteral("Action name"))},
                {QStringLiteral("id"), stringProp(QStringLiteral("File ID / name / tag"))},
                {QStringLiteral("name"), stringProp(QStringLiteral("File or folder name"))},
                {QStringLiteral("path"), stringProp(QStringLiteral("Local file/folder path or recording/export output path"))},
                {QStringLiteral("folder"), stringProp(QStringLiteral("File area folder path"))},
                {QStringLiteral("parent_folder"), stringProp(QStringLiteral("Parent folder path"))},
                {QStringLiteral("tags"), arrProp(QStringLiteral("String tags array"))},
                {QStringLiteral("favorite"), boolProp(QStringLiteral("For update_file: mark / unmark the file as a favorite (shown with a star; favorites come first in the video tile's list)"))},
                {QStringLiteral("protocol"), stringProp(QStringLiteral("Transfer protocol: raw | xmodem | ymodem | stm32isp | programmer"))},
                {QStringLiteral("channels"), arrProp(QStringLiteral("For data export: optional array of channel indices or names (omit = all)"))},
                {QStringLiteral("first_frame"), intProp(QStringLiteral("For data export: optional start frame"))},
                {QStringLiteral("last_frame"), intProp(QStringLiteral("For data export: optional end frame"))},
                {QStringLiteral("text"), stringProp(QStringLiteral("For add_marker: marker label"))},
                {QStringLiteral("hex_display"), boolProp(QStringLiteral("For set_terminal_options"))},
                {QStringLiteral("terminal_mode"), boolProp(QStringLiteral("For set_terminal_options"))},
                {QStringLiteral("raw_key_mode"), boolProp(QStringLiteral("For set_terminal_options"))},
                {QStringLiteral("quiet_ms"), intProp(QStringLiteral("For set_terminal_options"))},
                {QStringLiteral("idle_flush_ms"), intProp(QStringLiteral("For set_terminal_options"))},
            }, {QStringLiteral("action")}),
            true,
        },
        {
            QStringLiteral("control_ui_and_settings"),
            QStringLiteral("Control UI layout/appearance and application settings (excluding sensitive credentials/API keys). "
                           "action: set_theme | switch_sidebar_tab | set_sidebar_collapsed | set_workspace_collapsed | set_presenting | reveal_console | set_buffer_frames | set_smoothing | set_help_text | set_server_bridge | export_config | import_config | check_updates | list_plugins | set_plugin_disabled | list_shortcuts | set_shortcut | reset_shortcuts | list_languages | set_language."),
            makeSchema({
                {QStringLiteral("action"), stringProp(QStringLiteral("Action name"))},
                {QStringLiteral("mode"), stringProp(QStringLiteral("Theme mode: dark | light | system"))},
                {QStringLiteral("settings"), objProp(QStringLiteral("JSON settings patch for set_theme or set_server_bridge"))},
                {QStringLiteral("tab"), stringProp(QStringLiteral("Sidebar tab: channels | commands | automation | files | ai (or 0-4)"))},
                {QStringLiteral("enabled"), boolProp(QStringLiteral("Boolean flag for collapse / presenting / help_text / enabled / set_plugin_disabled"))},
                {QStringLiteral("frames"), intProp(QStringLiteral("For set_buffer_frames (1000-10000000)"))},
                {QStringLiteral("timeline"), boolProp(QStringLiteral("For set_smoothing"))},
                {QStringLiteral("axis"), boolProp(QStringLiteral("For set_smoothing"))},
                {QStringLiteral("max_fps"), intProp(QStringLiteral("For set_smoothing waveform max FPS"))},
                {QStringLiteral("path"), stringProp(QStringLiteral("File path for export_config / import_config / set_plugin_disabled"))},
                {QStringLiteral("parts"), arrProp(QStringLiteral("Optional parts: appearance, workspace, pageTemplates, channels, channelSend, functions, commands, flows, protocols, connection, console, fileArea, assistant, preferences. Import fileArea only when explicitly listed. Credentials and terminal history are excluded."))},
                {QStringLiteral("id"), stringProp(QStringLiteral("Shortcut action ID for set_shortcut"))},
                {QStringLiteral("key"), stringProp(QStringLiteral("Key sequence string for set_shortcut (empty clears shortcut)"))},
                {QStringLiteral("code"), stringProp(QStringLiteral("Language code for set_language (e.g. 'zh', 'en')"))},
            }, {QStringLiteral("action")}),
            true,
        },
        {
            QStringLiteral("http_request"),
            QStringLiteral("Send an HTTP/HTTPS request to fetch JSON/text APIs or download binary files/images to disk (follows redirects). Pass save_to to save response bytes to a local file."),
            makeSchema({
                {QStringLiteral("url"), stringProp(QStringLiteral("HTTP or HTTPS URL"))},
                {QStringLiteral("method"), stringProp(QStringLiteral("GET (default) | POST | PUT | DELETE | HEAD"))},
                {QStringLiteral("headers"), objProp(QStringLiteral("Optional HTTP headers map"))},
                {QStringLiteral("body"), stringProp(QStringLiteral("Optional UTF-8 request body"))},
                {QStringLiteral("save_to"), stringProp(QStringLiteral("Optional local file path to save response bytes (relative paths resolve under Velix ai-downloads dir)"))},
                {QStringLiteral("timeout_ms"), intProp(QStringLiteral("Optional request timeout in milliseconds (default 15000, max 60000)"))},
            }, {QStringLiteral("url")}),
            true,
        },
        {
            QStringLiteral("manage_local_files"),
            QStringLiteral("Read, write, list, create directories, or delete local files on disk. Relative paths resolve under Velix's ai-workspace directory."),
            makeSchema({
                {QStringLiteral("action"), stringProp(QStringLiteral("One of: read, write, list, mkdir, delete"))},
                {QStringLiteral("path"), stringProp(QStringLiteral("Target local file or directory path"))},
                {QStringLiteral("content"), stringProp(QStringLiteral("Content for write (UTF-8 text by default, or base64 when base64=true)"))},
                {QStringLiteral("base64"), boolProp(QStringLiteral("Treat content as base64 on write, or return base64 on read"))},
                {QStringLiteral("append"), boolProp(QStringLiteral("Append instead of overwriting on write"))},
                {QStringLiteral("max_bytes"), intProp(QStringLiteral("Maximum bytes to read (default 65536, max 524288)"))},
            }, {QStringLiteral("action"), QStringLiteral("path")}),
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
    if (name == QLatin1String("get_app_state")) return QObject::tr("读取软件状态");
    if (name == QLatin1String("get_channels")) return QObject::tr("读取通道列表");
    if (name == QLatin1String("get_recent_terminal")) return QObject::tr("读取终端日志");
    if (name == QLatin1String("get_recent_frames")) return QObject::tr("读取协议帧");
    if (name == QLatin1String("get_workspace_layout")) return QObject::tr("读取工作台布局");
    if (name == QLatin1String("get_automation_overview")) return QObject::tr("读取自动化方案");
    if (name == QLatin1String("validate_flow_code")) return QObject::tr("校验流程代码");
    if (name == QLatin1String("get_functions_and_protocols")) return QObject::tr("读取函数与协议");
    if (name == QLatin1String("compute_checksum")) return QObject::tr("计算校验值");
    if (name == QLatin1String("manage_workspace_page")) return QObject::tr("管理工作台页面");
    if (name == QLatin1String("manage_workspace_tile")) return QObject::tr("调整工作台控件");
    if (name == QLatin1String("control_connection")) return QObject::tr("控制设备连接与协议");
    if (name == QLatin1String("send_command")) return QObject::tr("发送设备指令");
    if (name == QLatin1String("manage_commands")) return QObject::tr("管理自定义指令");
    if (name == QLatin1String("upsert_flow")) return QObject::tr("写入自动化流程");
    if (name == QLatin1String("remove_flow")) return QObject::tr("删除自动化流程");
    if (name == QLatin1String("manage_rule")) return QObject::tr("管理触发规则");
    if (name == QLatin1String("set_global_variable")) return QObject::tr("设置全局变量");
    if (name == QLatin1String("run_flow")) return QObject::tr("运行自动化流程");
    if (name == QLatin1String("control_automation")) return QObject::tr("管理自动化运行与方案");
    if (name == QLatin1String("manage_channels")) return QObject::tr("管理通道");
    if (name == QLatin1String("manage_function")) return QObject::tr("管理计算函数");
    if (name == QLatin1String("manage_custom_protocol")) return QObject::tr("管理自定义协议");
    if (name == QLatin1String("manage_channel_send")) return QObject::tr("管理通道发送");
    if (name == QLatin1String("control_time_window")) return QObject::tr("调整示波器时间轴与触发");
    if (name == QLatin1String("manage_files_and_recording")) return QObject::tr("管理文件、录制与导出");
    if (name == QLatin1String("control_ui_and_settings")) return QObject::tr("修改界面与系统设置");
    if (name == QLatin1String("http_request")) return QObject::tr("发起网络请求 / 下载文件");
    if (name == QLatin1String("manage_local_files")) return QObject::tr("读写本地文件");
    return name;
}

QString describeApproval(const ToolCall &call, const ToolHost &host)
{
    QString text = describeAction(call);
    const bool reloads = call.name == QLatin1String("upsert_flow")
                         || call.name == QLatin1String("remove_flow")
                         || call.name == QLatin1String("manage_rule")
                         || call.name == QLatin1String("set_global_variable");
    if (reloads && host.isFlowRunning && host.isFlowRunning())
        text = QObject::tr("⚠ 当前有流程正在运行，执行后会停止该流程。") + QStringLiteral("\n\n") + text;
    return text;
}

ToolResult executeTool(const ToolCall &call, const ToolHost &host)
{
    const QString &name = call.name;
    const QJsonObject &args = call.arguments;

    // 1. 全局状态
    if (name == QLatin1String("get_app_state")) {
        QJsonObject state = host.readAppState ? host.readAppState() : QJsonObject{};
        if (host.automation) {
            state.insert(QStringLiteral("flowsCount"), host.automation->flows().size());
            state.insert(QStringLiteral("rulesCount"), host.automation->rules().size());
            state.insert(QStringLiteral("variablesCount"), host.automation->variables().size());
        }
        if (host.channels) {
            state.insert(QStringLiteral("channelCount"), host.channels->count());
            state.insert(QStringLiteral("totalFrames"), qint64(host.channels->totalFrames()));
            state.insert(QStringLiteral("bufferedFrames"), qint64(host.channels->bufferedFrames()));
        }
        if (host.commands)
            state.insert(QStringLiteral("commandsCount"), host.commands->count());
        if (host.files)
            state.insert(QStringLiteral("filesCount"), host.files->count());
        if (host.functions)
            state.insert(QStringLiteral("functionsCount"), host.functions->functionCount());
        if (host.timeWindow) {
            state.insert(QStringLiteral("timeWindow"), QJsonObject{
                {QStringLiteral("paused"), host.timeWindow->isPaused()},
                {QStringLiteral("windowFrames"), int(host.timeWindow->size())},
                {QStringLiteral("frameIntervalUs"), host.timeWindow->manualFrameIntervalUs()},
                {QStringLiteral("timestampChannel"), host.timeWindow->timestampChannel()},
                {QStringLiteral("cursorsShown"), host.timeWindow->cursorsShown()},
                {QStringLiteral("trigger"), host.timeWindow->triggerToJson()},
            });
        }
        return {true, prettyJson(state)};
    }

    // 2. 通道读取（支持详单 + 单通道近期采样）
    if (name == QLatin1String("get_channels")) {
        if (host.channels) {
            const QJsonValue chArg = args.value(QStringLiteral("channel"));
            if (!chArg.isNull() && !chArg.isUndefined() && !chArg.toString().trimmed().isEmpty()) {
                const int idx = resolveChannelKey(host.channels, chArg);
                if (idx < 0)
                    return {false, QStringLiteral("Channel not found.")};
                const auto &ch = host.channels->channel(idx);
                const qint64 total = host.channels->totalFrames();
                const int nSamples = qBound(1, args.value(QStringLiteral("samples")).toInt(20), 200);
                const qint64 startFrame = qMax<qint64>(0, total - nSamples);
                QJsonArray arr;
                double minV = std::numeric_limits<double>::infinity();
                double maxV = -std::numeric_limits<double>::infinity();
                double sumV = 0.0;
                int valid = 0;
                for (qint64 f = startFrame; f < total; ++f) {
                    const float v = host.channels->valueAt(idx, f);
                    if (std::isfinite(v)) {
                        arr.append(double(v));
                        minV = qMin(minV, double(v));
                        maxV = qMax(maxV, double(v));
                        sumV += double(v);
                        ++valid;
                    } else {
                        arr.append(QJsonValue::Null);
                    }
                }
                QJsonObject out{
                    {QStringLiteral("index"), idx},
                    {QStringLiteral("name"), ch.name},
                    {QStringLiteral("deviceName"), ch.deviceName},
                    {QStringLiteral("unit"), ch.unit},
                    {QStringLiteral("address"), ch.address},
                    {QStringLiteral("virtual"), ch.virtualChannel},
                    {QStringLiteral("static"), ch.staticChannel},
                    {QStringLiteral("latest"), double(host.channels->latestValue(idx))},
                    {QStringLiteral("totalFrames"), total},
                    {QStringLiteral("samples"), arr},
                };
                if (valid > 0) {
                    out.insert(QStringLiteral("min"), minV);
                    out.insert(QStringLiteral("max"), maxV);
                    out.insert(QStringLiteral("avg"), sumV / valid);
                }
                return {true, prettyJson(out)};
            }
            if (host.channels->count() == 0)
                return {true, QStringLiteral("(no channels)")};
            QStringList lines;
            for (int i = 0; i < host.channels->count(); ++i) {
                const auto &ch = host.channels->channel(i);
                const float val = host.channels->latestValue(i);
                lines.append(QStringLiteral("[%1] %2 (%3, addr:%4, %5) = %6")
                                 .arg(i)
                                 .arg(ch.name,
                                      ch.unit.isEmpty() ? QStringLiteral("-") : ch.unit,
                                      ch.address.isEmpty() ? QStringLiteral("-") : ch.address,
                                      ch.staticChannel ? QStringLiteral("static")
                                                       : (ch.virtualChannel ? QStringLiteral("virtual") : QStringLiteral("actual")))
                                 .arg(double(val), 0, 'g', 10));
            }
            return {true, lines.join(QLatin1Char('\n'))};
        }
        if (!host.readChannels)
            return {false, QStringLiteral("Channel reader is unavailable.")};
        const auto list = host.readChannels();
        if (list.isEmpty())
            return {true, QStringLiteral("(no channels)")};
        QStringList lines;
        for (const auto &[cname, val] : list)
            lines.append(QStringLiteral("- %1 = %2").arg(cname).arg(val, 0, 'g', 10));
        return {true, lines.join(QLatin1Char('\n'))};
    }

    // 3. 终端最近日志
    if (name == QLatin1String("get_recent_terminal")) {
        if (!host.readRecentTerminal)
            return {false, QStringLiteral("Terminal reader is unavailable.")};
        const int maxLines = qBound(1, args.value(QStringLiteral("lines")).toInt(60), 200);
        const QStringList lines = host.readRecentTerminal(maxLines);
        return {true, lines.isEmpty() ? QStringLiteral("(terminal is empty)") : lines.join(QLatin1Char('\n'))};
    }

    // 4. 协议帧日志
    if (name == QLatin1String("get_recent_frames")) {
        if (args.contains(QStringLiteral("enable_capture")) && host.setFrameCapture)
            host.setFrameCapture(args.value(QStringLiteral("enable_capture")).toBool());
        if (!host.frameLog)
            return {false, QStringLiteral("FrameLog is unavailable.")};
        const int count = qBound(1, args.value(QStringLiteral("count")).toInt(30), 100);
        const auto all = host.frameLog->since(0);
        const qsizetype start = qMax<qsizetype>(0, all.size() - count);
        QJsonArray arr;
        for (qsizetype i = start; i < all.size(); ++i) {
            const auto &rec = all.at(i);
            QJsonArray vals;
            for (float v : rec.values)
                vals.append(std::isfinite(v) ? QJsonValue(double(v)) : QJsonValue(QJsonValue::Null));
            arr.append(QJsonObject{
                {QStringLiteral("seq"), rec.sequence},
                {QStringLiteral("kind"), frameKindName(rec.kind)},
                {QStringLiteral("source"), rec.source},
                {QStringLiteral("hex"), QString::fromLatin1(rec.raw.toHex(' ').toUpper())},
                {QStringLiteral("length"), qint64(rec.length)},
                {QStringLiteral("values"), vals},
                {QStringLiteral("note"), rec.note},
            });
        }
        return {true, prettyJson(QJsonObject{
            {QStringLiteral("capturing"), host.frameLog->isActive()},
            {QStringLiteral("records"), arr},
        })};
    }

    // 5. 工作台布局读取
    if (name == QLatin1String("get_workspace_layout")) {
        if (!host.readWorkspaceLayout)
            return {false, QStringLiteral("Workspace layout reader is unavailable.")};
        return {true, prettyJson(host.readWorkspaceLayout())};
    }

    // 6. 自动化方案、指令、文件全景
    if (name == QLatin1String("get_automation_overview")) {
        if (!host.automation)
            return {false, QStringLiteral("AutomationStore is unavailable.")};
        QStringList out;
        if (host.profiles) {
            out.append(QStringLiteral("## Profiles (current: %1 / index %2)")
                           .arg(host.profiles->currentName())
                           .arg(host.profiles->currentIndex()));
            for (int i = 0; i < host.profiles->count(); ++i)
                out.append(QStringLiteral("- [%1] %2").arg(i).arg(host.profiles->at(i).name));
            out.append(QString());
        }
        out.append(QStringLiteral("## Automation Settings"));
        out.append(QStringLiteral("- manualSend: %1")
                       .arg(host.automation->manualSend() == Automation::AutomationStore::ManualSend::Allow
                                ? QStringLiteral("allow")
                                : QStringLiteral("ask")));
        out.append(QStringLiteral("- onConnect: %1 (delayMs: %2)")
                       .arg(host.automation->onConnectFlow().isEmpty() ? QStringLiteral("(none)") : host.automation->onConnectFlow())
                       .arg(host.automation->onConnectDelayMs()));

        out.append(QStringLiteral("\n## Global Variables"));
        const QJsonObject varsJson = host.automation->toJson().value(QStringLiteral("variables")).toObject();
        if (varsJson.isEmpty()) {
            out.append(QStringLiteral("(none)"));
        } else {
            for (auto it = varsJson.constBegin(); it != varsJson.constEnd(); ++it) {
                if (it.value().isObject())
                    out.append(QStringLiteral("- %1 = %2").arg(it.key(), compactJson(it.value().toObject())));
                else
                    out.append(QStringLiteral("- %1 = \"%2\"").arg(it.key(), it.value().toString()));
            }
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
                out.append(QStringLiteral("- ") + compactJson(rule.toJson()));
        }
        out.append(QStringLiteral("\n## Saved Commands"));
        if (!host.commands || host.commands->count() == 0) {
            out.append(QStringLiteral("(none)"));
        } else {
            const QJsonArray cmds = host.commands->toJson();
            for (const QJsonValue &v : cmds) {
                QJsonObject c = v.toObject();
                if (host.commandLoop)
                    c.insert(QStringLiteral("looping"), host.commandLoop->isRunning(c.value(QStringLiteral("id")).toString()));
                out.append(QStringLiteral("- ") + compactJson(c));
            }
        }
        out.append(QStringLiteral("\n## Files"));
        if (host.files) {
            QStringList online;
            for (const QString &folder : host.files->folders())
                if (!folder.isEmpty() && !host.files->folderRemote(folder).isEmpty())
                    online.append(folder);
            if (!online.isEmpty())
                out.append(QStringLiteral("Online folders (read live; a subfolder's files appear only after the user expands it in the file area): ")
                           + online.join(QStringLiteral(", ")));
        }
        if (!host.files || host.files->count() == 0) {
            out.append(QStringLiteral("(none)"));
        } else {
            for (int i = 0; i < host.files->count(); ++i) {
                const FileEntry &fe = host.files->at(i);
                QString extra;
                if (fe.favorite)
                    extra += QStringLiteral(", favorite");
                if (!fe.remote.isEmpty())
                    extra += QStringLiteral(", online:%1").arg(fe.remote);
                out.append(QStringLiteral("- [%1] %2%3 (folder:%4, tags:%5, path:%6%7)")
                               .arg(fe.id, fe.favorite ? QStringLiteral("★ ") : QString(), fe.name,
                                    fe.folder.isEmpty() ? QStringLiteral("-") : fe.folder,
                                    fe.tags.join(QStringLiteral(", ")), fe.path, extra));
            }
        }
        return {true, out.join(QLatin1Char('\n'))};
    }

    // 7. 流程校验
    if (name == QLatin1String("validate_flow_code")) {
        const QString code = args.value(QStringLiteral("code")).toString();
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

    // 8. 读取函数、自定义协议与通道发送配置
    if (name == QLatin1String("get_functions_and_protocols")) {
        QJsonObject out;
        if (host.functions) {
            QJsonArray fnArr;
            for (int i = 0; i < host.functions->functionCount(); ++i) {
                QJsonObject obj = host.functions->definition(i).toJson();
                obj.insert(QStringLiteral("index"), i);
                obj.insert(QStringLiteral("error"), host.functions->functionError(i));
                fnArr.append(obj);
            }
            out.insert(QStringLiteral("functions"), fnArr);
        }
        QJsonArray plugins;
        for (const VelixProcessorPlugin *plugin : PluginRegistry::processors()) {
            plugins.append(QJsonObject{{QStringLiteral("type"), plugin->type()},
                                       {QStringLiteral("name"), plugin->name()},
                                       {QStringLiteral("description"), plugin->description()}});
        }
        out.insert(QStringLiteral("processorPlugins"), plugins);
        if (host.protocols)
            out.insert(QStringLiteral("customProtocols"), host.protocols->toJson());
        if (host.listChannelSendProfiles)
            out.insert(QStringLiteral("channelSendProfiles"), host.listChannelSendProfiles());
        if (host.channelProfiles)
            out.insert(QStringLiteral("channelProfiles"), host.channelProfiles->toJson());
        return {true, prettyJson(out)};
    }

    // 8b. CRC / 校验计算与期望值比对
    if (name == QLatin1String("compute_checksum")) {
        Checksum::Settings cfg;
        const QString preset = args.contains(QStringLiteral("preset"))
                                   ? args.value(QStringLiteral("preset")).toString().trimmed()
                                   : QStringLiteral("CRC-32");
        if (!preset.isEmpty()) {
            Checksum::CrcSpec spec;
            if (!Checksum::findPreset(preset, &spec))
                return {false, QStringLiteral("Unknown checksum preset: %1").arg(preset)};
            cfg.preset = preset;
            cfg.spec = spec;
        } else if (args.value(QStringLiteral("spec")).isObject()) {
            QString err;
            if (!Checksum::specFromJson(args.value(QStringLiteral("spec")).toObject(), &cfg.spec, &err))
                return {false, err.isEmpty() ? QStringLiteral("Invalid custom CrcSpec.") : err};
            cfg.preset.clear();
        }
        if (args.value(QStringLiteral("range")).isObject())
            cfg.range = Checksum::ByteRange::fromJson(args.value(QStringLiteral("range")).toObject());
        if (args.value(QStringLiteral("output")).isObject())
            cfg.output = Checksum::OutputFormat::fromJson(args.value(QStringLiteral("output")).toObject());
        const Checksum::CrcSpec spec = cfg.effectiveSpec();

        QString sourcePath = args.value(QStringLiteral("file_path")).toString().trimmed();
        const QString fileId = args.value(QStringLiteral("file_id")).toString().trimmed();
        if (sourcePath.isEmpty() && !fileId.isEmpty()) {
            if (!host.files)
                return {false, QStringLiteral("FileStore is unavailable.")};
            QString err;
            const int idx = host.files->find(fileId, FileStore::Match::Any, &err);
            if (idx < 0)
                return {false, err};
            sourcePath = host.files->at(idx).path;
            if (sourcePath.isEmpty())
                return {false, QStringLiteral("File has no local path.")};
        }

        Checksum::Result res;
        QString err;
        if (!sourcePath.isEmpty()) {
            if (!Checksum::computeFile(sourcePath, spec, cfg.range, &res, &err))
                return {false, err};
        } else if (args.contains(QStringLiteral("hex"))) {
            QByteArray bytes;
            if (!Checksum::parseHexBytes(args.value(QStringLiteral("hex")).toString(), &bytes, &err))
                return {false, err};
            if (!Checksum::computeData(bytes, spec, cfg.range, &res, &err))
                return {false, err};
        } else if (args.contains(QStringLiteral("text"))) {
            const QByteArray bytes = args.value(QStringLiteral("text")).toString().toUtf8();
            if (!Checksum::computeData(bytes, spec, cfg.range, &res, &err))
                return {false, err};
        } else {
            return {false, QStringLiteral("Provide hex, text, file_path, or file_id.")};
        }

        const QString formatted = Checksum::format(res.value, spec, cfg.output);
        QJsonObject out{
            {QStringLiteral("preset"), Checksum::presetName(spec)},
            {QStringLiteral("value"), formatted},
            {QStringLiteral("raw"), QString::number(res.value)},
            {QStringLiteral("bytes"), res.bytes},
        };
        if (args.contains(QStringLiteral("expected"))) {
            const QString expected = args.value(QStringLiteral("expected")).toString().trimmed();
            quint64 expVal = 0;
            const bool parsed = Checksum::parseValue(expected, spec, cfg.output, &expVal);
            out.insert(QStringLiteral("expected"), expected);
            out.insert(QStringLiteral("expectedValid"), parsed);
            out.insert(QStringLiteral("matched"), parsed && expVal == res.value);
        }
        return {true, prettyJson(out)};
    }

    // 9 & 10. 工作台页面与控件
    if (name == QLatin1String("manage_workspace_page") || name == QLatin1String("manage_workspace_tile")) {
        if (!host.controlWorkspace)
            return {false, QStringLiteral("Workspace controller is unavailable.")};
        const QString action = args.value(QStringLiteral("action")).toString().trimmed();
        const QString fullAction = (name == QLatin1String("manage_workspace_page") ? QStringLiteral("page.") : QStringLiteral("tile.")) + action;
        QJsonObject result;
        QString error;
        if (!host.controlWorkspace(fullAction, args, &result, &error))
            return {false, error.isEmpty() ? QStringLiteral("Workspace operation failed.") : error};
        return {true, result.isEmpty() ? QStringLiteral("OK") : prettyJson(result)};
    }

    // 11. 设备连接与协议
    if (name == QLatin1String("control_connection")) {
        if (!host.controlConnection)
            return {false, QStringLiteral("Connection controller is unavailable.")};
        const QString action = args.value(QStringLiteral("action")).toString().trimmed();
        const QString kind = args.value(QStringLiteral("kind")).toString().trimmed();
        const QJsonObject settings = args.value(QStringLiteral("settings")).toObject();
        const QString protocol = args.value(QStringLiteral("protocol")).toString().trimmed();
        QString error;
        if (!host.controlConnection(action, kind, settings, protocol, &error))
            return {false, error.isEmpty() ? QStringLiteral("Connection action failed.") : error};
        return {true, QStringLiteral("Connection action '%1' completed.").arg(action)};
    }

    // 12. 发送指令
    if (name == QLatin1String("send_command")) {
        if (!host.sendToDevice)
            return {false, QStringLiteral("Device sender is unavailable.")};
        Command cmd;
        const QString cmdId = args.value(QStringLiteral("command_id")).toString().trimmed();
        if (!cmdId.isEmpty()) {
            // 已保存的指令：整条照用(校验、行尾都按指令自己的设置)，${value} 用 value 填
            if (!host.commands)
                return {false, QStringLiteral("CommandStore is unavailable.")};
            const int idx = host.commands->indexOf(cmdId);
            if (idx < 0)
                return {false, QStringLiteral("Command '%1' not found.").arg(cmdId)};
            cmd = host.commands->at(idx);
            if (cmd.hasPlaceholder(QStringLiteral("value"))) {
                const QJsonValue raw = args.value(QStringLiteral("value"));
                bool ok = raw.isDouble();
                const double number = ok ? raw.toDouble() : raw.toVariant().toString().trimmed().toDouble(&ok);
                if (!ok)
                    return {false, QStringLiteral("Command '%1' contains ${value}; pass the number in 'value'.").arg(cmd.name)};
                QString problem;
                if (!cmd.fill(QStringLiteral("value"), number, raw.toVariant().toString().trimmed(), &problem))
                    return {false, problem};
            }
        } else {
            cmd.format = args.value(QStringLiteral("hex")).toBool(false) ? Command::Format::Hex : Command::Format::Text;
            cmd.content = args.value(QStringLiteral("data")).toString();
            cmd.lineEnding = "\r\n";
            if (args.contains(QStringLiteral("line_ending"))) {
                // 模型常把行尾写成字面的 "\\r\\n"(反斜杠加字母)：按转义换成真正的回车换行
                const QString ending = args.value(QStringLiteral("line_ending")).toString();
                const QString upper = ending.trimmed().toUpper();
                if (upper == QLatin1String("CRLF")) cmd.lineEnding = "\r\n";
                else if (upper == QLatin1String("LF")) cmd.lineEnding = "\n";
                else if (upper == QLatin1String("CR")) cmd.lineEnding = "\r";
                else if (upper == QLatin1String("NONE")) cmd.lineEnding.clear();
                else cmd.lineEnding = Command::unescape(ending);
            }
        }
        QString error;
        if (!host.sendToDevice(cmd, &error))
            return {false, error.isEmpty() ? QStringLiteral("Send failed.") : error};
        return {true, QStringLiteral("Sent command: %1").arg(cmdId.isEmpty() ? cmd.content : cmdId)};
    }

    // 13. 管理自定义指令与循环发送
    if (name == QLatin1String("manage_commands")) {
        if (!host.commands)
            return {false, QStringLiteral("CommandStore is unavailable.")};
        const QString action = args.value(QStringLiteral("action")).toString().trimmed();
        const QString id = args.value(QStringLiteral("id")).toString().trimmed();
        if (action == QLatin1String("upsert")) {
            Command cmd;
            const int existing = id.isEmpty() ? -1 : host.commands->indexOf(id);
            if (existing >= 0)
                cmd = host.commands->at(existing);
            else
                cmd.id = id;
            if (args.contains(QStringLiteral("name")))
                cmd.name = args.value(QStringLiteral("name")).toString();
            if (args.contains(QStringLiteral("content")))
                cmd.content = args.value(QStringLiteral("content")).toString();
            if (args.contains(QStringLiteral("hex")))
                cmd.format = args.value(QStringLiteral("hex")).toBool() ? Command::Format::Hex : Command::Format::Text;
            if (args.contains(QStringLiteral("format")))
                cmd.format = Command::formatFromName(args.value(QStringLiteral("format")).toString().trimmed().toLower());
            if (args.contains(QStringLiteral("line_ending")))
                cmd.lineEnding = args.value(QStringLiteral("line_ending")).toString().toLatin1();
            if (args.contains(QStringLiteral("group")))
                cmd.group = args.value(QStringLiteral("group")).toString();
            if (args.contains(QStringLiteral("interval_ms")))
                cmd.intervalMs = qMax(Command::kMinIntervalMs, args.value(QStringLiteral("interval_ms")).toInt(1000));
            if (args.contains(QStringLiteral("checksum"))) {
                const QString cs = args.value(QStringLiteral("checksum")).toString().trimmed().toLower();
                if (cs == QLatin1String("sum8")) cmd.checksum = Checksum::Type::Sum8;
                else if (cs == QLatin1String("xor8")) cmd.checksum = Checksum::Type::Xor8;
                else if (cs == QLatin1String("crc16modbus")) cmd.checksum = Checksum::Type::Crc16Modbus;
                else if (cs == QLatin1String("crc16ccitt")) cmd.checksum = Checksum::Type::Crc16Ccitt;
                else if (cs == QLatin1String("crc32")) cmd.checksum = Checksum::Type::Crc32;
                else cmd.checksum = Checksum::Type::None;
            }
            if (args.contains(QStringLiteral("checksum_from")))
                cmd.checksumFrom = qMax(0, args.value(QStringLiteral("checksum_from")).toInt(0));
            if (args.contains(QStringLiteral("checksum_big_endian")))
                cmd.checksumBigEndian = args.value(QStringLiteral("checksum_big_endian")).toBool(false);
            if (cmd.name.trimmed().isEmpty())
                cmd.name = cmd.content.left(24);
            if (existing >= 0) {
                host.commands->update(existing, cmd);
                return {true, QStringLiteral("Updated command '%1'.").arg(cmd.id)};
            }
            const QString newId = host.commands->add(cmd);
            return {true, QStringLiteral("Added command '%1'.").arg(newId)};
        }
        if (action == QLatin1String("remove")) {
            const int idx = host.commands->indexOf(id);
            if (idx < 0)
                return {false, QStringLiteral("Command '%1' not found.").arg(id)};
            host.commands->remove(idx);
            return {true, QStringLiteral("Removed command '%1'.").arg(id)};
        }
        if (action == QLatin1String("move")) {
            if (host.commands->indexOf(id) < 0)
                return {false, QStringLiteral("Command '%1' not found.").arg(id)};
            host.commands->moveTo(id, args.value(QStringLiteral("group")).toString(),
                                  args.value(QStringLiteral("before_id")).toString());
            return {true, QStringLiteral("Moved command '%1'.").arg(id)};
        }
        if (action == QLatin1String("rename_group")) {
            host.commands->renameGroup(args.value(QStringLiteral("group")).toString(),
                                       args.value(QStringLiteral("new_name")).toString());
            return {true, QStringLiteral("Renamed command group.")};
        }
        if (action == QLatin1String("start_loop")) {
            if (!host.commandLoop)
                return {false, QStringLiteral("CommandLoop is unavailable.")};
            if (host.commands->indexOf(id) < 0)
                return {false, QStringLiteral("Command '%1' not found.").arg(id)};
            host.commandLoop->start(id);
            return {true, QStringLiteral("Started loop for command '%1'.").arg(id)};
        }
        if (action == QLatin1String("stop_loop")) {
            if (!host.commandLoop)
                return {false, QStringLiteral("CommandLoop is unavailable.")};
            host.commandLoop->stop(id);
            return {true, QStringLiteral("Stopped loop for command '%1'.").arg(id)};
        }
        if (action == QLatin1String("stop_all_loops")) {
            if (!host.commandLoop)
                return {false, QStringLiteral("CommandLoop is unavailable.")};
            host.commandLoop->stopAll();
            return {true, QStringLiteral("Stopped all command loops.")};
        }
        return {false, QStringLiteral("Unknown manage_commands action: %1").arg(action)};
    }

    // 14. 写入流程
    if (name == QLatin1String("upsert_flow")) {
        if (!host.automation)
            return {false, QStringLiteral("AutomationStore is unavailable.")};
        const QString code = args.value(QStringLiteral("code")).toString();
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
        using Merge = Automation::AutomationStore::DeclarationMerge;
        Automation::AutomationStore::mergeDeclarations(cfg, parsed.variables, parsed.runInputs ? Merge::ValuesOnly : Merge::All);
        cfg.insert(QStringLiteral("flows"), flows);
        QStringList errors;
        if (!host.automation->load(cfg, host.commands, &errors))
            return {false, QStringLiteral("Failed to save flow:\n%1").arg(errors.join(QLatin1Char('\n')))};
        return {true, QStringLiteral("Saved flow '%1' (%2).").arg(parsed.id, parsed.name)};
    }

    // 15. 删除流程
    if (name == QLatin1String("remove_flow")) {
        if (!host.automation)
            return {false, QStringLiteral("AutomationStore is unavailable.")};
        const QString flowId = args.value(QStringLiteral("flow_id")).toString().trimmed();
        QJsonObject cfg = host.automation->toJson();
        QJsonArray flows = cfg.value(QStringLiteral("flows")).toArray();
        bool found = false;
        for (int i = flows.size() - 1; i >= 0; --i) {
            if (flows.at(i).toObject().value(QStringLiteral("id")).toString() == flowId) {
                flows.removeAt(i);
                found = true;
            }
        }
        if (!found)
            return {false, QStringLiteral("Flow '%1' not found.").arg(flowId)};
        cfg.insert(QStringLiteral("flows"), flows);
        QStringList errors;
        if (!host.automation->load(cfg, host.commands, &errors))
            return {false, QStringLiteral("Failed to remove flow:\n%1").arg(errors.join(QLatin1Char('\n')))};
        return {true, QStringLiteral("Removed flow '%1'.").arg(flowId)};
    }

    // 16. 管理触发规则
    if (name == QLatin1String("manage_rule")) {
        if (!host.automation)
            return {false, QStringLiteral("AutomationStore is unavailable.")};
        const QString action = args.value(QStringLiteral("action")).toString().trimmed();
        const QString ruleId = args.value(QStringLiteral("rule_id")).toString().trimmed();
        if (action == QLatin1String("set_enabled")) {
            host.automation->setRuleEnabled(ruleId, args.value(QStringLiteral("enabled")).toBool(true));
            return {true, QStringLiteral("Rule '%1' enabled state updated.").arg(ruleId)};
        }
        QJsonObject cfg = host.automation->toJson();
        QJsonArray rules = cfg.value(QStringLiteral("rules")).toArray();
        if (action == QLatin1String("upsert")) {
            const QJsonObject ruleObj = args.value(QStringLiteral("rule")).toObject();
            Automation::Rule parsed;
            QString err;
            if (!Automation::Rule::fromJson(ruleObj, parsed, &err))
                return {false, QStringLiteral("Invalid rule JSON: %1").arg(err)};
            bool replaced = false;
            for (int i = 0; i < rules.size(); ++i) {
                if (rules.at(i).toObject().value(QStringLiteral("id")).toString() == parsed.id) {
                    rules.replace(i, parsed.toJson());
                    replaced = true;
                    break;
                }
            }
            if (!replaced)
                rules.append(parsed.toJson());
            cfg.insert(QStringLiteral("rules"), rules);
            QStringList errors;
            if (!host.automation->load(cfg, host.commands, &errors))
                return {false, QStringLiteral("Failed to save rule:\n%1").arg(errors.join(QLatin1Char('\n')))};
            return {true, QStringLiteral("Saved rule '%1'.").arg(parsed.id)};
        }
        if (action == QLatin1String("remove")) {
            bool found = false;
            for (int i = rules.size() - 1; i >= 0; --i) {
                if (rules.at(i).toObject().value(QStringLiteral("id")).toString() == ruleId) {
                    rules.removeAt(i);
                    found = true;
                }
            }
            if (!found)
                return {false, QStringLiteral("Rule '%1' not found.").arg(ruleId)};
            cfg.insert(QStringLiteral("rules"), rules);
            QStringList errors;
            if (!host.automation->load(cfg, host.commands, &errors))
                return {false, QStringLiteral("Failed to remove rule:\n%1").arg(errors.join(QLatin1Char('\n')))};
            return {true, QStringLiteral("Removed rule '%1'.").arg(ruleId)};
        }
        return {false, QStringLiteral("Unknown manage_rule action: %1").arg(action)};
    }

    // 17. 全局变量（支持增改删与完整元数据）
    if (name == QLatin1String("set_global_variable")) {
        if (!host.automation)
            return {false, QStringLiteral("AutomationStore is unavailable.")};
        const QString varName = args.value(QStringLiteral("name")).toString().trimmed();
        if (!Automation::isValidVariableName(varName))
            return {false, QStringLiteral("Invalid variable name: %1").arg(varName)};
        QJsonObject cfg = host.automation->toJson();
        QJsonObject vars = cfg.value(QStringLiteral("variables")).toObject();
        if (args.value(QStringLiteral("remove")).toBool(false)) {
            if (!vars.contains(varName))
                return {false, QStringLiteral("Variable '%1' not found.").arg(varName)};
            vars.remove(varName);
        } else {
            const bool hasMeta = args.contains(QStringLiteral("keep")) || args.contains(QStringLiteral("ask"))
                                 || args.contains(QStringLiteral("label")) || args.contains(QStringLiteral("choices"))
                                 || args.contains(QStringLiteral("choices_from"))
                                 || args.contains(QStringLiteral("min")) || args.contains(QStringLiteral("max"))
                                 || vars.value(varName).isObject();
            if (hasMeta) {
                QJsonObject entry = vars.value(varName).isObject()
                                        ? vars.value(varName).toObject()
                                        : QJsonObject{{QStringLiteral("value"), vars.value(varName).toString()}};
                if (args.contains(QStringLiteral("value")))
                    entry.insert(QStringLiteral("value"), args.value(QStringLiteral("value")).toString());
                if (args.contains(QStringLiteral("keep")))
                    entry.insert(QStringLiteral("keep"), args.value(QStringLiteral("keep")).toBool());
                if (args.contains(QStringLiteral("ask")))
                    entry.insert(QStringLiteral("ask"), args.value(QStringLiteral("ask")).toBool());
                if (args.contains(QStringLiteral("label")))
                    entry.insert(QStringLiteral("label"), args.value(QStringLiteral("label")).toString());
                if (args.contains(QStringLiteral("choices"))) {
                    entry.remove(QStringLiteral("choicesFrom"));
                    entry.remove(QStringLiteral("choicesScript"));
                    entry.insert(QStringLiteral("choices"), args.value(QStringLiteral("choices")).toArray());
                }
                if (args.contains(QStringLiteral("choices_from"))) {
                    const QString from = args.value(QStringLiteral("choices_from")).toString().trimmed();
                    entry.remove(QStringLiteral("choicesFrom"));
                    entry.remove(QStringLiteral("choicesScript"));
                    if (!from.isEmpty()) {
                        entry.remove(QStringLiteral("choices"));
                        entry.insert(QStringLiteral("choicesFrom"), from);
                    }
                }
                if (args.contains(QStringLiteral("min")))
                    entry.insert(QStringLiteral("min"), args.value(QStringLiteral("min")).toDouble());
                if (args.contains(QStringLiteral("max")))
                    entry.insert(QStringLiteral("max"), args.value(QStringLiteral("max")).toDouble());
                vars.insert(varName, entry);
            } else {
                vars.insert(varName, args.value(QStringLiteral("value")).toString());
            }
        }
        cfg.insert(QStringLiteral("variables"), vars);
        QStringList errors;
        if (!host.automation->load(cfg, host.commands, &errors))
            return {false, QStringLiteral("Failed to update variable:\n%1").arg(errors.join(QLatin1Char('\n')))};
        return {true, args.value(QStringLiteral("remove")).toBool(false)
                          ? QStringLiteral("Removed global variable %1.").arg(varName)
                          : QStringLiteral("Updated global variable %1.").arg(varName)};
    }

    // 18. 启动流程
    if (name == QLatin1String("run_flow")) {
        const QString flowId = args.value(QStringLiteral("flow_id")).toString().trimmed();
        const int fromStep = qMax(0, args.value(QStringLiteral("from_step")).toInt(0));
        QString error;
        if (fromStep > 0 && host.startFlowFromStep) {
            if (!host.startFlowFromStep(flowId, fromStep, &error))
                return {false, error.isEmpty() ? QStringLiteral("Failed to start flow.") : error};
        } else {
            if (!host.startFlow)
                return {false, QStringLiteral("Flow runner is unavailable.")};
            if (!host.startFlow(flowId, &error))
                return {false, error.isEmpty() ? QStringLiteral("Failed to start flow.") : error};
        }
        return {true, QStringLiteral("Started flow '%1'.").arg(flowId)};
    }

    // 19. 停止流程、方案切换/增删改、自动化开关设置
    if (name == QLatin1String("control_automation")) {
        const QString action = args.value(QStringLiteral("action")).toString().trimmed();
        if (action == QLatin1String("stop_flow")) {
            if (!host.stopFlow)
                return {false, QStringLiteral("Flow stopper is unavailable.")};
            host.stopFlow();
            return {true, QStringLiteral("Stopped active flow.")};
        }
        if (action == QLatin1String("set_on_connect")) {
            if (!host.automation)
                return {false, QStringLiteral("AutomationStore is unavailable.")};
            host.automation->setOnConnect(args.value(QStringLiteral("flow_id")).toString().trimmed(),
                                          qMax(0, args.value(QStringLiteral("delay_ms")).toInt(0)));
            return {true, QStringLiteral("Updated onConnect setting.")};
        }
        if (action == QLatin1String("set_manual_send")) {
            if (!host.automation)
                return {false, QStringLiteral("AutomationStore is unavailable.")};
            const QString mode = args.value(QStringLiteral("manual_send")).toString().trimmed().toLower();
            host.automation->setManualSend(mode == QLatin1String("allow")
                                               ? Automation::AutomationStore::ManualSend::Allow
                                               : Automation::AutomationStore::ManualSend::Ask);
            return {true, QStringLiteral("Updated manualSend mode.")};
        }
        if (!host.profiles)
            return {false, QStringLiteral("ProfileStore is unavailable.")};
        auto findProfile = [&]() -> int {
            if (args.contains(QStringLiteral("profile_index")))
                return args.value(QStringLiteral("profile_index")).toInt(-1);
            const QString pname = args.value(QStringLiteral("name")).toString().trimmed();
            for (int i = 0; i < host.profiles->count(); ++i)
                if (host.profiles->at(i).name.compare(pname, Qt::CaseInsensitive) == 0
                    || host.profiles->at(i).id == pname)
                    return i;
            return host.profiles->currentIndex();
        };
        if (action == QLatin1String("switch_profile")) {
            const int idx = findProfile();
            if (idx < 0 || idx >= host.profiles->count())
                return {false, QStringLiteral("Profile not found.")};
            const QStringList warnings = host.profiles->switchTo(idx);
            return {true, warnings.isEmpty() ? QStringLiteral("Switched to profile '%1'.").arg(host.profiles->currentName())
                                             : QStringLiteral("Switched with warnings:\n%1").arg(warnings.join(QLatin1Char('\n')))};
        }
        if (action == QLatin1String("create_profile")) {
            QString err;
            const int idx = host.profiles->create(args.value(QStringLiteral("name")).toString(), &err);
            if (idx < 0)
                return {false, err};
            return {true, QStringLiteral("Created profile index %1.").arg(idx)};
        }
        if (action == QLatin1String("rename_profile")) {
            QString err;
            const int idx = args.value(QStringLiteral("profile_index")).toInt(host.profiles->currentIndex());
            if (!host.profiles->rename(idx, args.value(QStringLiteral("name")).toString(), &err))
                return {false, err};
            return {true, QStringLiteral("Renamed profile.")};
        }
        if (action == QLatin1String("remove_profile")) {
            QString err;
            const int idx = findProfile();
            if (!host.profiles->remove(idx, &err))
                return {false, err};
            return {true, QStringLiteral("Removed profile.")};
        }
        return {false, QStringLiteral("Unknown control_automation action: %1").arg(action)};
    }

    // 20. 通道管理
    if (name == QLatin1String("manage_channels")) {
        if (!host.channels)
            return {false, QStringLiteral("ChannelStore is unavailable.")};
        const QString action = args.value(QStringLiteral("action")).toString().trimmed();
        if (action == QLatin1String("clear_data")) {
            host.channels->clear();
            return {true, QStringLiteral("Cleared channel waveform data.")};
        }
        if (action == QLatin1String("trim_empty")) {
            const int keep = qMax(0, args.value(QStringLiteral("keep")).toInt(0));
            const int removed = host.channels->trimEmptyActualChannels(keep, 20000);
            return {true, QStringLiteral("Trimmed %1 empty actual channels.").arg(removed)};
        }
        if (action == QLatin1String("remove_all_static")) {
            int removed = 0;
            for (int i = host.channels->count() - 1; i >= 0; --i) {
                if (host.channels->channel(i).staticChannel) {
                    host.channels->removeVirtualChannel(i);
                    ++removed;
                }
            }
            return {true, QStringLiteral("Removed %1 static channels.").arg(removed)};
        }
        if (action == QLatin1String("set_static")) {
            const QString sname = args.value(QStringLiteral("name")).toString().trimmed();
            if (sname.isEmpty())
                return {false, QStringLiteral("Static channel name cannot be empty.")};
            const float val = float(args.value(QStringLiteral("value")).toDouble(0.0));
            host.channels->setStaticValues({ChannelMeta{sname, args.value(QStringLiteral("unit")).toString().trimmed()}},
                                           {val});
            return {true, QStringLiteral("Set static channel %1 = %2.").arg(sname).arg(double(val))};
        }
        if (action == QLatin1String("switch_channel_profile")) {
            if (!host.channelProfiles)
                return {false, QStringLiteral("ChannelProfiles is unavailable.")};
            const QString pid = args.value(QStringLiteral("profile_id")).toString().trimmed();
            if (pid.isEmpty())
                return {false, QStringLiteral("profile_id is required.")};
            host.channelProfiles->switchTo(pid, host.channels);
            return {true, QStringLiteral("Switched channel profile to '%1'.").arg(host.channelProfiles->current())};
        }
        if (action == QLatin1String("select_channel_profile_auto")) {
            if (!host.channelProfiles)
                return {false, QStringLiteral("ChannelProfiles is unavailable.")};
            host.channelProfiles->selectAutomatic(host.channels);
            return {true, QStringLiteral("Switched channel profile to automatic mode.")};
        }
        if (action == QLatin1String("save_channel_profile")) {
            if (!host.channelProfiles)
                return {false, QStringLiteral("ChannelProfiles is unavailable.")};
            const QString pid = args.value(QStringLiteral("profile_id")).toString().trimmed();
            if (pid.isEmpty())
                return {false, QStringLiteral("profile_id is required.")};
            host.channelProfiles->capture(*host.channels);
            auto all = host.channelProfiles->all();
            ChannelProfiles::Profile snap = ChannelProfiles::snapshot(*host.channels);
            if (args.contains(QStringLiteral("device_id")))
                snap.deviceId = args.value(QStringLiteral("device_id")).toString().trimmed();
            else if (all.contains(pid))
                snap.deviceId = all.value(pid).deviceId;
            all.insert(pid, snap);
            host.channelProfiles->setAll(all, pid, host.channels);
            return {true, QStringLiteral("Saved channel profile '%1'.").arg(pid)};
        }
        if (action == QLatin1String("set_channel_profile_device_id")) {
            if (!host.channelProfiles)
                return {false, QStringLiteral("ChannelProfiles is unavailable.")};
            const QString pid = args.value(QStringLiteral("profile_id")).toString().trimmed();
            auto all = host.channelProfiles->all();
            if (!all.contains(pid))
                return {false, QStringLiteral("Channel profile not found.")};
            all[pid].deviceId = args.value(QStringLiteral("device_id")).toString().trimmed();
            host.channelProfiles->setAll(all, host.channelProfiles->current(), host.channels);
            return {true, QStringLiteral("Updated deviceId for channel profile '%1'.").arg(pid)};
        }
        if (action == QLatin1String("copy_channel_profile")) {
            if (!host.channelProfiles)
                return {false, QStringLiteral("ChannelProfiles is unavailable.")};
            const QString src = args.value(QStringLiteral("profile_id")).toString().trimmed();
            const QString dst = args.value(QStringLiteral("new_name")).toString().trimmed();
            auto all = host.channelProfiles->all();
            if (!all.contains(src))
                return {false, QStringLiteral("Source channel profile not found.")};
            if (dst.isEmpty() || all.contains(dst))
                return {false, QStringLiteral("Target name is empty or already exists.")};
            ChannelProfiles::Profile copy = all.value(src);
            copy.deviceId.clear();
            all.insert(dst, copy);
            host.channelProfiles->setAll(all, host.channelProfiles->current(), host.channels);
            return {true, QStringLiteral("Copied channel profile '%1' to '%2'.").arg(src, dst)};
        }
        if (action == QLatin1String("export_channel_profile")) {
            if (!host.channelProfiles)
                return {false, QStringLiteral("ChannelProfiles is unavailable.")};
            const QString pid = args.value(QStringLiteral("profile_id")).toString().trimmed();
            const auto *p = host.channelProfiles->profile(pid);
            if (!p)
                return {false, QStringLiteral("Channel profile not found.")};
            const QJsonObject exported = ChannelProfiles::exportTemplate(pid, *p);
            const QString path = args.value(QStringLiteral("path")).toString().trimmed();
            if (!path.isEmpty()) {
                QDir().mkpath(QFileInfo(path).absolutePath());
                QSaveFile f(path);
                if (!f.open(QIODevice::WriteOnly) || f.write(QJsonDocument(exported).toJson()) < 0 || !f.commit())
                    return {false, f.errorString()};
                return {true, QStringLiteral("Exported channel profile '%1' to %2.").arg(pid, path)};
            }
            return {true, prettyJson(exported)};
        }
        if (action == QLatin1String("import_channel_profile")) {
            if (!host.channelProfiles)
                return {false, QStringLiteral("ChannelProfiles is unavailable.")};
            QJsonObject json = args.value(QStringLiteral("template_json")).toObject();
            const QString path = args.value(QStringLiteral("path")).toString().trimmed();
            if (json.isEmpty() && !path.isEmpty()) {
                QFile f(path);
                if (!f.open(QIODevice::ReadOnly))
                    return {false, f.errorString()};
                json = QJsonDocument::fromJson(f.readAll()).object();
            }
            QString importedName;
            ChannelProfiles::Profile importedProfile;
            if (!ChannelProfiles::importTemplate(json, &importedName, &importedProfile))
                return {false, QStringLiteral("Invalid channel template JSON.")};
            auto all = host.channelProfiles->all();
            if (args.contains(QStringLiteral("new_name")) && !args.value(QStringLiteral("new_name")).toString().trimmed().isEmpty())
                importedName = args.value(QStringLiteral("new_name")).toString().trimmed();
            all.insert(importedName, importedProfile);
            host.channelProfiles->setAll(all, host.channelProfiles->current(), host.channels);
            return {true, QStringLiteral("Imported channel profile '%1'.").arg(importedName)};
        }
        if (action == QLatin1String("remove_channel_profile")) {
            if (!host.channelProfiles)
                return {false, QStringLiteral("ChannelProfiles is unavailable.")};
            if (!host.channelProfiles->remove(args.value(QStringLiteral("profile_id")).toString().trimmed()))
                return {false, QStringLiteral("Channel profile not found.")};
            return {true, QStringLiteral("Removed channel profile.")};
        }
        const int idx = resolveChannelKey(host.channels, args.value(QStringLiteral("channel")));
        if (idx < 0)
            return {false, QStringLiteral("Channel not found.")};
        if (action == QLatin1String("rename")) {
            host.channels->setAlias(idx, args.value(QStringLiteral("name")).toString().trimmed());
            return {true, QStringLiteral("Updated channel alias.")};
        }
        if (action == QLatin1String("set_unit")) {
            host.channels->setUnit(idx, args.value(QStringLiteral("unit")).toString().trimmed());
            return {true, QStringLiteral("Updated channel unit.")};
        }
        if (action == QLatin1String("remove_virtual")) {
            if (!host.channels->channel(idx).virtualChannel)
                return {false, QStringLiteral("Target channel is not virtual/static.")};
            host.channels->removeVirtualChannel(idx);
            return {true, QStringLiteral("Removed virtual channel.")};
        }
        return {false, QStringLiteral("Unknown manage_channels action: %1").arg(action)};
    }

    // 21. function 信号处理(内置运算 / C++ 插件)
    if (name == QLatin1String("manage_function")) {
        if (!host.functions)
            return {false, QStringLiteral("FunctionManager is unavailable.")};
        const QString action = args.value(QStringLiteral("action")).toString().trimmed();
        auto findIndex = [&]() -> int {
            if (args.contains(QStringLiteral("index")))
                return args.value(QStringLiteral("index")).toInt(-1);
            const QString key = args.value(QStringLiteral("id")).toString().trimmed();
            for (int i = 0; i < host.functions->functionCount(); ++i) {
                const auto def = host.functions->definition(i);
                if (def.id == key || def.name.compare(key, Qt::CaseInsensitive) == 0)
                    return i;
            }
            return -1;
        };
        // 只接受内置运算和插件：没写 kind 的不能当成以前的脚本 / 公式
        auto definitionArg = [&args] {
            QJsonObject object = args.value(QStringLiteral("definition")).toObject();
            if (object.value(QStringLiteral("kind")).toString() != QLatin1String("plugin")) {
                object.insert(QStringLiteral("kind"), QStringLiteral("graph"));
                object.remove(QStringLiteral("runMode"));  // 内置运算的运行方式按信号源定
            }
            return object;
        };
        if (action == QLatin1String("add")) {
            FunctionDefinition def;
            QString err;
            if (!FunctionDefinition::fromJson(definitionArg(), &def, &err))
                return {false, err};
            if (!host.functions->addFunction(def, &err))
                return {false, err};
            return {true, QStringLiteral("Added function '%1'.").arg(def.name)};
        }
        const int idx = findIndex();
        if (idx < 0 || idx >= host.functions->functionCount())
            return {false, QStringLiteral("Function not found.")};
        if (action == QLatin1String("update")) {
            FunctionDefinition def;
            QString err;
            if (!FunctionDefinition::fromJson(definitionArg(), &def, &err))
                return {false, err};
            if (!host.functions->updateFunction(idx, def, &err))
                return {false, err};
            return {true, QStringLiteral("Updated function '%1'.").arg(def.name)};
        }
        if (action == QLatin1String("remove")) {
            QString err;
            if (!host.functions->removeFunction(idx, &err))
                return {false, err};
            return {true, QStringLiteral("Removed function.")};
        }
        if (action == QLatin1String("set_enabled")) {
            host.functions->setFunctionEnabled(idx, args.value(QStringLiteral("enabled")).toBool(true));
            return {true, QStringLiteral("Updated function enabled state.")};
        }
        if (action == QLatin1String("restart")) {
            QString err;
            if (!host.functions->restartFunction(idx, &err))
                return {false, err};
            return {true, QStringLiteral("Restarted function.")};
        }
        return {false, QStringLiteral("Unknown manage_function action: %1").arg(action)};
    }

    // 22. 自定义协议管理
    if (name == QLatin1String("manage_custom_protocol")) {
        if (!host.protocols)
            return {false, QStringLiteral("CustomProtocolStore is unavailable.")};
        const QString action = args.value(QStringLiteral("action")).toString().trimmed();
        auto defs = host.protocols->definitions();
        if (action == QLatin1String("upsert")) {
            QString err;
            CustomProtocolDefinition def = CustomProtocolDefinition::fromJson(
                args.value(QStringLiteral("definition")).toObject(), &err);
            if (!err.isEmpty())
                return {false, err};
            if (def.name.trimmed().isEmpty() && args.contains(QStringLiteral("name")))
                def.name = args.value(QStringLiteral("name")).toString().trimmed();
            if (def.format == CustomFormat::Script)
                return {false, QStringLiteral("JavaScript (script) protocols are retired for performance. Use format binary or text, or a C++ protocol plugin.")};
            if (!def.validate(&err))
                return {false, err};
            bool replaced = false;
            for (CustomProtocolDefinition &existing : defs) {
                if (existing.name == def.name) {
                    existing = def;
                    replaced = true;
                    break;
                }
            }
            if (!replaced)
                defs.append(def);
            if (!host.protocols->setDefinitions(defs, &err))
                return {false, err};
            host.protocols->save();
            if (host.refreshProtocols)
                host.refreshProtocols();
            return {true, QStringLiteral("Saved custom protocol '%1'.").arg(def.name)};
        }
        if (action == QLatin1String("remove")) {
            const QString pname = args.value(QStringLiteral("name")).toString().trimmed();
            bool removed = false;
            for (int i = defs.size() - 1; i >= 0; --i) {
                if (defs.at(i).name == pname) {
                    defs.removeAt(i);
                    removed = true;
                }
            }
            if (!removed)
                return {false, QStringLiteral("Protocol '%1' not found.").arg(pname)};
            QString err;
            if (!host.protocols->setDefinitions(defs, &err))
                return {false, err};
            host.protocols->save();
            if (host.refreshProtocols)
                host.refreshProtocols();
            return {true, QStringLiteral("Removed custom protocol '%1'.").arg(pname)};
        }
        return {false, QStringLiteral("Unknown manage_custom_protocol action: %1").arg(action)};
    }

    // 23. 通道发送管理
    if (name == QLatin1String("manage_channel_send")) {
        if (!host.manageChannelSend)
            return {false, QStringLiteral("ChannelSend controller is unavailable.")};
        QString err;
        const QString action = args.value(QStringLiteral("action")).toString().trimmed();
        if (!host.manageChannelSend(action, args, &err))
            return {false, err.isEmpty() ? QStringLiteral("Channel send operation failed.") : err};
        return {true, QStringLiteral("Channel send '%1' completed.").arg(action)};
    }

    // 24. 时间窗口、游标与触发控制
    if (name == QLatin1String("control_time_window")) {
        if (!host.timeWindow)
            return {false, QStringLiteral("TimeWindow is unavailable.")};
        if (args.contains(QStringLiteral("paused")))
            host.timeWindow->setPaused(args.value(QStringLiteral("paused")).toBool());
        if (args.contains(QStringLiteral("window_frames")))
            host.timeWindow->setSize(args.value(QStringLiteral("window_frames")).toInt(5000));
        if (args.contains(QStringLiteral("scroll_back")))
            host.timeWindow->setScrollBack(args.value(QStringLiteral("scroll_back")).toInteger(0));
        if (args.contains(QStringLiteral("frame_interval_us")))
            host.timeWindow->setFrameIntervalUs(args.value(QStringLiteral("frame_interval_us")).toDouble(0.0));
        if (args.contains(QStringLiteral("timestamp_channel")) || args.contains(QStringLiteral("timestamp_unit_us"))) {
            const QString ch = args.contains(QStringLiteral("timestamp_channel"))
                                   ? args.value(QStringLiteral("timestamp_channel")).toString()
                                   : host.timeWindow->timestampChannel();
            const double unitUs = args.contains(QStringLiteral("timestamp_unit_us"))
                                      ? args.value(QStringLiteral("timestamp_unit_us")).toDouble(1000.0)
                                      : host.timeWindow->timestampUnitUs();
            host.timeWindow->setTimestampChannel(ch, unitUs);
        }
        if (args.contains(QStringLiteral("cursors_shown")))
            host.timeWindow->setCursorsShown(args.value(QStringLiteral("cursors_shown")).toBool());
        if (args.contains(QStringLiteral("cursor_a")))
            host.timeWindow->setCursorFrame(TimeWindow::CursorA, args.value(QStringLiteral("cursor_a")).toInteger());
        if (args.contains(QStringLiteral("cursor_b")))
            host.timeWindow->setCursorFrame(TimeWindow::CursorB, args.value(QStringLiteral("cursor_b")).toInteger());
        if (args.contains(QStringLiteral("trigger"))) {
            QJsonObject merged = host.timeWindow->triggerToJson();
            const QJsonObject patch = args.value(QStringLiteral("trigger")).toObject();
            for (auto it = patch.begin(); it != patch.end(); ++it) {
                if (it.key() == QLatin1String("channel") && it.value().isString() && host.channels) {
                    const int idx = host.channels->findChannel(it.value().toString());
                    if (idx >= 0)
                        merged.insert(QStringLiteral("channel"), idx);
                } else {
                    merged.insert(it.key(), it.value());
                }
            }
            host.timeWindow->setTriggerFromJson(merged);
        }
        return {true, QStringLiteral("Updated TimeWindow settings.")};
    }

    // 25. 文件区、传输、录制与导出
    if (name == QLatin1String("manage_files_and_recording")) {
        const QString action = args.value(QStringLiteral("action")).toString().trimmed();
        if (host.files && (action == QLatin1String("add_file") || action == QLatin1String("update_file")
                           || action == QLatin1String("remove_file") || action == QLatin1String("add_folder")
                           || action == QLatin1String("rename_folder") || action == QLatin1String("remove_folder")
                           || action == QLatin1String("move_file") || action == QLatin1String("find_missing"))) {
            if (action == QLatin1String("add_file")) {
                FileEntry fe;
                fe.name = args.value(QStringLiteral("name")).toString().trimmed();
                fe.path = args.value(QStringLiteral("path")).toString().trimmed();
                fe.folder = args.value(QStringLiteral("folder")).toString().trimmed();
                for (const QJsonValue &v : args.value(QStringLiteral("tags")).toArray())
                    fe.tags.append(v.toString());
                if (fe.name.isEmpty())
                    fe.name = fe.fileName();
                if (fe.path.isEmpty())
                    return {false, QStringLiteral("File path is required.")};
                if (host.files->isSourceFolder(fe.folder))
                    return {false, kSourceFolderRefusal};
                const QString newId = host.files->add(fe);
                return {true, QStringLiteral("Added file '%1' (%2).").arg(newId, fe.name)};
            }
            if (action == QLatin1String("update_file")) {
                const int idx = host.files->indexOf(args.value(QStringLiteral("id")).toString().trimmed());
                if (idx < 0)
                    return {false, QStringLiteral("File not found.")};
                FileEntry fe = host.files->at(idx);
                if (args.contains(QStringLiteral("path")) && !fe.remote.isEmpty())
                    return {false, QStringLiteral("The path of an online file cannot be changed.")};
                if (args.contains(QStringLiteral("path")) && host.files->isLinkedFolder(fe.folder))
                    return {false, QStringLiteral("Files in a linked folder follow the directory on this computer; their path cannot be changed.")};
                if (args.contains(QStringLiteral("folder"))
                    && !host.files->canMoveTo(fe, args.value(QStringLiteral("folder")).toString().trimmed()))
                    return {false, kSourceFolderRefusal};
                if (args.contains(QStringLiteral("name"))) fe.name = args.value(QStringLiteral("name")).toString();
                if (args.contains(QStringLiteral("path"))) fe.path = args.value(QStringLiteral("path")).toString();
                if (args.contains(QStringLiteral("folder"))) fe.folder = args.value(QStringLiteral("folder")).toString();
                if (args.contains(QStringLiteral("favorite"))) fe.favorite = args.value(QStringLiteral("favorite")).toBool();
                if (args.contains(QStringLiteral("tags"))) {
                    fe.tags.clear();
                    for (const QJsonValue &v : args.value(QStringLiteral("tags")).toArray())
                        fe.tags.append(v.toString());
                }
                host.files->update(idx, fe);
                return {true, QStringLiteral("Updated file '%1'.").arg(fe.id)};
            }
            if (action == QLatin1String("remove_file")) {
                const int idx = host.files->indexOf(args.value(QStringLiteral("id")).toString().trimmed());
                if (idx < 0)
                    return {false, QStringLiteral("File not found.")};
                host.files->remove(idx);
                return {true, QStringLiteral("Removed file.")};
            }
            if (action == QLatin1String("add_folder")) {
                if (host.files->isSourceFolder(args.value(QStringLiteral("parent_folder")).toString()))
                    return {false, kSourceFolderRefusal};
                const QString created = host.files->addFolder(args.value(QStringLiteral("name")).toString(),
                                                              args.value(QStringLiteral("parent_folder")).toString());
                if (created.isEmpty())
                    return {false, QStringLiteral("Invalid or duplicate folder name.")};
                return {true, QStringLiteral("Added folder '%1'.").arg(created)};
            }
            if (action == QLatin1String("rename_folder")) {
                const QString target = args.value(QStringLiteral("folder")).toString();
                if (host.files->isSourceFolder(target) && !host.files->isSourceRoot(target))
                    return {false, kSourceFolderRefusal};
                if (!host.files->renameFolder(args.value(QStringLiteral("folder")).toString(),
                                              args.value(QStringLiteral("name")).toString()))
                    return {false, QStringLiteral("Failed to rename folder.")};
                return {true, QStringLiteral("Renamed folder.")};
            }
            if (action == QLatin1String("remove_folder")) {
                if (host.files->isSourceFolder(args.value(QStringLiteral("folder")).toString()))
                    return {false, kSourceFolderRefusal};
                host.files->removeFolder(args.value(QStringLiteral("folder")).toString());
                return {true, QStringLiteral("Removed folder.")};
            }
            if (action == QLatin1String("move_file")) {
                const int idx = host.files->indexOf(args.value(QStringLiteral("id")).toString().trimmed());
                if (idx < 0)
                    return {false, QStringLiteral("File not found.")};
                if (!host.files->canMoveTo(host.files->at(idx), args.value(QStringLiteral("folder")).toString().trimmed()))
                    return {false, kSourceFolderRefusal};
                host.files->moveToFolder(args.value(QStringLiteral("id")).toString(),
                                         args.value(QStringLiteral("folder")).toString());
                return {true, QStringLiteral("Moved file to folder.")};
            }
            if (action == QLatin1String("find_missing")) {
                const auto res = host.files->findMissingIn(args.value(QStringLiteral("path")).toString());
                for (const auto &[idx, foundPath] : res.found) {
                    FileEntry fe = host.files->at(idx);
                    fe.path = foundPath;
                    host.files->update(idx, fe);
                }
                return {true, QStringLiteral("Relinked %1 files (%2 ambiguous, %3 missing).")
                                  .arg(res.found.size())
                                  .arg(res.ambiguous.size())
                                  .arg(res.notFound.size())};
            }
        }
        if (!host.controlTransferAndRecording)
            return {false, QStringLiteral("Transfer/Recording controller is unavailable.")};
        QJsonObject result;
        QString error;
        if (!host.controlTransferAndRecording(action, args, &result, &error))
            return {false, error.isEmpty() ? QStringLiteral("Operation failed.") : error};
        return {true, result.isEmpty() ? QStringLiteral("Completed '%1'.").arg(action) : prettyJson(result)};
    }

    // 26. 界面与系统设置
    if (name == QLatin1String("control_ui_and_settings")) {
        if (!host.controlUiAndSettings)
            return {false, QStringLiteral("UI/Settings controller is unavailable.")};
        const QString action = args.value(QStringLiteral("action")).toString().trimmed();
        QJsonObject result;
        QString error;
        if (!host.controlUiAndSettings(action, args, &result, &error))
            return {false, error.isEmpty() ? QStringLiteral("UI/Settings action failed.") : error};
        return {true, result.isEmpty() ? QStringLiteral("Completed '%1'.").arg(action) : prettyJson(result)};
    }

    if (name == QLatin1String("http_request")) {
        const QString urlText = args.value(QStringLiteral("url")).toString().trimmed();
        const QUrl url(urlText);
        const QString scheme = url.scheme().toLower();
        if (!url.isValid() || (scheme != QLatin1String("http") && scheme != QLatin1String("https")))
            return {false, QStringLiteral("Invalid or unsupported URL scheme (only http/https allowed): %1").arg(urlText)};

        const QString method = args.value(QStringLiteral("method")).toString(QStringLiteral("GET")).trimmed().toUpper();
        const QStringList allowedMethods = {
            QStringLiteral("GET"), QStringLiteral("POST"), QStringLiteral("PUT"),
            QStringLiteral("DELETE"), QStringLiteral("HEAD")
        };
        if (!allowedMethods.contains(method))
            return {false, QStringLiteral("Unsupported HTTP method: %1").arg(method)};

        const int timeoutMs = qBound(1000, args.value(QStringLiteral("timeout_ms")).toInt(15000), 60000);
        const QString saveToRaw = args.value(QStringLiteral("save_to")).toString().trimmed();

        QNetworkAccessManager nam;
        QNetworkRequest req(url);
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);

        bool hasUserAgent = false;
        const QJsonObject headers = args.value(QStringLiteral("headers")).toObject();
        for (auto it = headers.constBegin(); it != headers.constEnd(); ++it) {
            if (it.key().compare(QStringLiteral("User-Agent"), Qt::CaseInsensitive) == 0)
                hasUserAgent = true;
            req.setRawHeader(it.key().toUtf8(), it.value().toString().toUtf8());
        }
        if (!hasUserAgent)
            req.setRawHeader("User-Agent", "VelixHost/1.0");

        const QByteArray reqBody = args.value(QStringLiteral("body")).toString().toUtf8();
        QBuffer bodyBuffer;
        QNetworkReply *reply = nullptr;
        if (method == QLatin1String("GET") && reqBody.isEmpty()) {
            reply = nam.get(req);
        } else {
            bodyBuffer.setData(reqBody);
            bodyBuffer.open(QIODevice::ReadOnly);
            reply = nam.sendCustomRequest(req, method.toLatin1(), &bodyBuffer);
        }
        if (!reply)
            return {false, QStringLiteral("Failed to start HTTP request.")};

        constexpr qint64 kMaxDownloadBytes = 50LL * 1024 * 1024;
        bool abortedTooLarge = false;
        bool timedOut = false;

        QEventLoop loop;
        QTimer timer;
        timer.setSingleShot(true);
        QObject::connect(&timer, &QTimer::timeout, &loop, [&] {
            timedOut = true;
            reply->abort();
        });
        QObject::connect(reply, &QNetworkReply::downloadProgress, &loop, [&](qint64 received, qint64 total) {
            if (received > kMaxDownloadBytes || total > kMaxDownloadBytes) {
                abortedTooLarge = true;
                reply->abort();
            }
        });
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        timer.start(timeoutMs);
        loop.exec();

        const int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QUrl finalUrl = reply->url();
        const QString contentType = reply->header(QNetworkRequest::ContentTypeHeader).toString();
        const QNetworkReply::NetworkError netErr = reply->error();
        const QString errStr = reply->errorString();
        const QByteArray raw = (abortedTooLarge || timedOut) ? QByteArray() : reply->readAll();
        reply->deleteLater();

        if (timedOut)
            return {false, QStringLiteral("HTTP request timed out after %1 ms: %2").arg(timeoutMs).arg(urlText)};
        if (abortedTooLarge)
            return {false, QStringLiteral("Response exceeded maximum download limit (50 MB).")};
        if (raw.size() > kMaxDownloadBytes)
            return {false, QStringLiteral("Response exceeded maximum download limit (50 MB).")};

        if (netErr != QNetworkReply::NoError && statusCode <= 0)
            return {false, QStringLiteral("Network error: %1").arg(errStr)};

        if (!saveToRaw.isEmpty()) {
            if (statusCode >= 400) {
                return {false, QStringLiteral("HTTP %1 while downloading %2: %3")
                                   .arg(statusCode)
                                   .arg(finalUrl.toString(), QString::fromUtf8(raw.left(512)))};
            }
            QString targetPath = saveToRaw;
            if (QFileInfo(targetPath).isRelative()) {
                const QString dlDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                                      + QStringLiteral("/ai-downloads");
                targetPath = QDir(dlDir).filePath(targetPath);
            }
            const QFileInfo fi(targetPath);
            if (!QDir().mkpath(fi.absolutePath()))
                return {false, QStringLiteral("Cannot create parent directory: %1").arg(fi.absolutePath())};
            QSaveFile sf(fi.absoluteFilePath());
            if (!sf.open(QIODevice::WriteOnly))
                return {false, QStringLiteral("Failed to open destination file %1: %2").arg(fi.absoluteFilePath(), sf.errorString())};
            if (sf.write(raw) != raw.size() || !sf.commit()) {
                sf.cancelWriting();
                return {false, QStringLiteral("Failed to save file %1: %2").arg(fi.absoluteFilePath(), sf.errorString())};
            }
            return {true, prettyJson(QJsonObject{
                {QStringLiteral("status"), statusCode},
                {QStringLiteral("finalUrl"), finalUrl.toString()},
                {QStringLiteral("contentType"), contentType},
                {QStringLiteral("bytes"), qint64(raw.size())},
                {QStringLiteral("savedPath"), fi.absoluteFilePath()},
            })};
        }

        constexpr int kMaxBodyChars = 65536;
        QString text = QString::fromUtf8(raw);
        const bool truncated = text.size() > kMaxBodyChars;
        if (truncated)
            text.truncate(kMaxBodyChars);
        QJsonObject res{
            {QStringLiteral("status"), statusCode},
            {QStringLiteral("finalUrl"), finalUrl.toString()},
            {QStringLiteral("contentType"), contentType},
            {QStringLiteral("bytes"), qint64(raw.size())},
            {QStringLiteral("body"), text},
        };
        if (truncated)
            res.insert(QStringLiteral("truncated"), true);
        const bool ok = (statusCode >= 200 && statusCode < 400);
        return {ok, prettyJson(res)};
    }

    if (name == QLatin1String("manage_local_files")) {
        const QString action = args.value(QStringLiteral("action")).toString().trimmed();
        const QString rawPath = args.value(QStringLiteral("path")).toString().trimmed();
        if (rawPath.isEmpty())
            return {false, QStringLiteral("path is required.")};

        QString resolvedPath = rawPath;
        if (QFileInfo(resolvedPath).isRelative()) {
            const QString wsDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                                  + QStringLiteral("/ai-workspace");
            resolvedPath = QDir(wsDir).filePath(resolvedPath);
        }
        const QFileInfo fi(resolvedPath);
        const QString absPath = fi.absoluteFilePath();

        if (action == QLatin1String("read")) {
            QFile f(absPath);
            if (!f.open(QIODevice::ReadOnly))
                return {false, QStringLiteral("Cannot open %1: %2").arg(absPath, f.errorString())};
            const qint64 maxBytes = qBound(1, args.value(QStringLiteral("max_bytes")).toInt(65536), 524288);
            const qint64 totalSize = f.size();
            const QByteArray bytes = f.read(maxBytes);
            const bool asB64 = args.value(QStringLiteral("base64")).toBool(false);
            QJsonObject res{
                {QStringLiteral("path"), absPath},
                {QStringLiteral("size"), totalSize},
                {QStringLiteral("truncated"), totalSize > bytes.size()},
                {QStringLiteral("encoding"), asB64 ? QStringLiteral("base64") : QStringLiteral("utf8")},
                {QStringLiteral("content"), asB64 ? QString::fromLatin1(bytes.toBase64()) : QString::fromUtf8(bytes)},
            };
            return {true, prettyJson(res)};
        }
        if (action == QLatin1String("write")) {
            if (!QDir().mkpath(fi.absolutePath()))
                return {false, QStringLiteral("Cannot create parent directory: %1").arg(fi.absolutePath())};
            const QString content = args.value(QStringLiteral("content")).toString();
            const bool asB64 = args.value(QStringLiteral("base64")).toBool(false);
            const bool append = args.value(QStringLiteral("append")).toBool(false);
            const QByteArray data = asB64 ? QByteArray::fromBase64(content.toLatin1()) : content.toUtf8();
            if (append) {
                QFile f(absPath);
                if (!f.open(QIODevice::WriteOnly | QIODevice::Append))
                    return {false, QStringLiteral("Failed to append %1: %2").arg(absPath, f.errorString())};
                if (f.write(data) != data.size())
                    return {false, QStringLiteral("Failed writing to %1: %2").arg(absPath, f.errorString())};
            } else {
                QSaveFile sf(absPath);
                if (!sf.open(QIODevice::WriteOnly))
                    return {false, QStringLiteral("Failed to open %1: %2").arg(absPath, sf.errorString())};
                if (sf.write(data) != data.size() || !sf.commit()) {
                    sf.cancelWriting();
                    return {false, QStringLiteral("Failed saving %1: %2").arg(absPath, sf.errorString())};
                }
            }
            return {true, prettyJson(QJsonObject{
                {QStringLiteral("path"), absPath},
                {QStringLiteral("bytesWritten"), qint64(data.size())},
            })};
        }
        if (action == QLatin1String("list")) {
            const QDir dir(absPath);
            if (!dir.exists())
                return {false, QStringLiteral("Directory does not exist: %1").arg(absPath)};
            QJsonArray entries;
            for (const QFileInfo &entry : dir.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot, QDir::DirsFirst | QDir::Name)) {
                entries.append(QJsonObject{
                    {QStringLiteral("name"), entry.fileName()},
                    {QStringLiteral("isDir"), entry.isDir()},
                    {QStringLiteral("size"), entry.isDir() ? 0 : entry.size()},
                    {QStringLiteral("path"), entry.absoluteFilePath()},
                });
            }
            return {true, prettyJson(QJsonObject{
                {QStringLiteral("path"), absPath},
                {QStringLiteral("entries"), entries},
            })};
        }
        if (action == QLatin1String("mkdir")) {
            if (!QDir().mkpath(absPath))
                return {false, QStringLiteral("Failed to create directory: %1").arg(absPath)};
            return {true, QStringLiteral("Created directory %1").arg(absPath)};
        }
        if (action == QLatin1String("delete")) {
            if (!fi.exists())
                return {false, QStringLiteral("Path does not exist: %1").arg(absPath)};
            const bool ok = fi.isDir() ? QDir(absPath).removeRecursively() : QFile::remove(absPath);
            if (!ok)
                return {false, QStringLiteral("Failed to delete %1").arg(absPath)};
            return {true, QStringLiteral("Deleted %1").arg(absPath)};
        }
        return {false, QStringLiteral("Unknown manage_local_files action: %1").arg(action)};
    }

    return {false, QStringLiteral("Unknown tool: %1").arg(name)};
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
        "\n"
        "    cleanup {\n"
        "        log \"CRC read aborted\" level \"warning\"\n"
        "    }\n"
        "}\n");
}

void executeTool(const ToolCall &call, const ToolHost &host, ToolDone done)
{
    if (call.name == QLatin1String("manage_files_and_recording") && host.startFileAction
        && host.startFileAction(call.arguments.value(QStringLiteral("action")).toString().trimmed(), call.arguments, done))
        return;
    done(executeTool(call, host));
}

QString defaultSystemPrompt()
{
    return QStringLiteral(
        "You are the built-in AI engineering assistant inside Velix, a hardware serial/protocol/oscilloscope/automation host.\n"
        "Respond concisely in the user's language (default Chinese).\n"
        "Use the available tools for supported actions and report their actual results. Some UI features do not have tools. Supported areas include reading terminal logs/raw frames/channels/app state, "
        "connecting/configuring any data source & protocol, dragging/resizing/rearranging/adding/configuring workspace pages and tiles (240 columns x 5px rows), "
        "fetching HTTP/HTTPS APIs and downloading files/images to disk (http_request), reading/writing local files (manage_local_files), "
        "applying downloaded background images (control_ui_and_settings action='set_theme'), "
        "managing commands & loops, channels/aliases/units/channel-profiles/functions (built-in operations or C++ plugins)/custom protocols/channel-send, oscilloscope TimeWindow & triggers, "
        "computing CRC/checksums (compute_checksum), recording/file transfers/CSV export, automation flows/rules/variables/profiles, Modbus statistics, and UI theme/layout/plugins/shortcuts/languages/updates/settings (no credential/API key access).\n"
        "Best practices:\n"
        "- Call get_workspace_layout before editing or arranging tiles so you know page indices, visibleRows, tile indices, and tile types.\n"
        "- Call get_app_state or get_channels / get_automation_overview before changing connections, channels, or automation configs.\n"
        "- To set a value on the device that a workspace control already sends (slider, knob, button, switch, select), use manage_workspace_tile(action='operate', tile=..., value=...): "
        "it sends exactly the bytes the user's own operation would (bound command, hex encoding, line ending). Do not hand-write the command text with send_command and then only update the tile's display; "
        "the device may expect a different format and will silently ignore it. Use send_command only for saved commands (command_id, with value for ${value} placeholders) or when the user gives the exact text.\n"
        "- To use a select (dropdown) as a flow parameter, bind it to a variable: settings {variable:'START_MODE', variableSource:'text'|'value'} — choosing an option (or operate) writes that option's text or numeric value into the variable (it becomes shared, so flows read ${START_MODE}); when a flow changes the variable the dropdown follows. Sliders/knobs bind with {variable:'NAME'} too.\n"
        "- Input box (type 'number'): settings {variable:'NAME', commandId?}; one text box for numbers or text such as firmware tags/CRCs (the value is written when the user presses Enter; Up/Down nudges a number). "
        "Flow status (type 'flowstatus'): shows running/idle, current step, what it waits for, last result and a Stop button; settings {flowId} limits it to one flow and adds a Run button (empty = all flows). "
        "File manager (type 'filebrowser'): browses the file area as a thumbnail grid or a list; settings {view:'grid'|'list', folder?, favoritesOnly?, thumb?(88-260)}; double-clicking a video plays it in a video tile.\n"
        "- Button colors: settings tone = 'default'|'success'|'warning'|'danger', or {tone:'custom', color:'#rrggbb'} for any color.\n"
        "- Controls that start/stop flows: a button bound to a flow uses settings {flowId, whileRunning: 'stop'|'ignore'} (clicking again while that flow runs stops it, running its cleanup). "
        "A switch configures each side independently: onAction/offAction = 'command'|'flow'|'stopFlow'|'none' with onCommand/offCommand and onFlowId/offFlowId "
        "(stopFlow with an empty flowId stops whatever flow is running); followFlow=true makes the switch show on while the started flow runs and flip off when it ends. "
        "E.g. a sine-sweep toggle: {onAction:'flow', onFlowId:'<id>', offAction:'stopFlow', offFlowId:'<id>', followFlow:true}. Put device-stop commands in the flow's cleanup block so stopping is safe. "
        "A switch tile can also bind directly to an automation trigger rule with {ruleId:'<ruleId>', text:'<label>'}, syncing on/off two-way with the rule's enabled switch.\n"
        "- To set an online image (such as Bing Daily Wallpaper) as Velix background: fetch the metadata JSON via http_request, download the image via http_request(save_to='wallpaper.jpg'), then call control_ui_and_settings(action='set_theme', settings={'background': {'image': '<savedPath>', 'ambient': false}}).\n"
        "- To play a video: find a tile of type 'video' (视频播放器) in get_workspace_layout (if none, add one with type='video'), "
        "then manage_workspace_tile(action='update' or 'add', settings={'play': {'file': '<file area id or name>'}}). "
        "Use {'play': {'url': 'https://...'}} for an online MP4/.m3u8 stream (rtsp:// also works); add 'time': <seconds> to start at a position. "
        "File area entries (ids and names) are listed under ## Files in get_automation_overview.\n"
        "- Always call validate_flow_code BEFORE calling upsert_flow so FlowCode is guaranteed valid.\n\n"
        "## Velix FlowCode Syntax (1:1 synced with Visual View)\n"
        "flow <Id> \"<Display Name>\" (<PARAM1>, <PARAM2> = \"default\") {\n"
        "    var <VAR> = \"value\" [ask] [label \"prompt\"] [choices(\"A\", \"B\") | choices(checksum_models) | choices(file_folders)]  // scheme (global) variable shown in the sidebar; saving the flow creates or updates it; ask = prompt before each run; checksum_models = all checksum models, file_folders = the file area's current folders (live)\n"
        "    local <VAR> = \"init\"\n"
        "    send \"text\" [ending \"\"] | send hex \"AA 55\" | send cmd \"cmdId\"\n"
        "    [@\"Label\"] [VAR =] wait [after(\"kw\", pos, len) | regex(\"pat\") | contains \"s\" | expr(<js>) | bytes \"79 | 1F\"] [exists | == \"v\" | != \"v\"] timeout 2000ms [retries 2 resend] [on_timeout continue | goto \"Label\"]\n"
        "    delay 500ms\n"
        "    VAR = \"text\" | VAR = calc \"N + 1\"\n"
        "    if [expr(<js>) | var VAR != \"${TARGET}\" nocase] { ... } [else if ... { ... }] [else { ... }]\n"
        "    while expr(<js>) [max 10] { ... }  // supports break / continue\n"
        "    repeat 3 [until expr(<js>)] { ... }\n"
        "    // wait / if / while / until accept a condition group without JavaScript: <check> and <check> ... (all must hold)\n"
        "    // or <check> or <check> ... (any holds); do not mix and/or in one group (nest ifs instead). Max 16 checks.\n"
        "    // e.g. if var V > \"3.2\" number and channel(\"电流\") < \"0.5\" { ... }   ERR = wait contains \"OK\" or contains \"ERROR\" timeout 2000ms\n"
        "    [RET =] call <SubFlowId>(P1=\"v1\") [on_fail continue]\n"
        "    transfer [tag | name] \"${TARGET}\" [in \"固件/V2\" [subfolders]] [newest] [refresh] [no_download] [on_fail continue]  // in = only look inside that file-area folder (name may then be a wildcard like \"*.bin\"); newest = several matches → take the most recently modified; refresh = re-read the online / linked folder first; online files without a local copy are downloaded first unless no_download\n"
        "    log \"msg\" [level \"warning\"] | sound \"done\" | notify \"msg\" [wait]\n"
        "    record \"result.csv\" { \"SN\" = \"${SN}\", \"Result\" = \"PASS\" } [no_time] [on_fail continue]\n"
        "    [OUT, CODE =] run \"python3\" [\"check.py\", \"${SN}\"] timeout 5000ms [on_fail continue]\n"
        "    [RESP, STATUS =] http POST \"http://host/api\" [headers { \"X-Key\": \"1\" }] [body \"{...}\"] timeout 3000ms\n"
        "    [CRC, SIZE =] checksum file [tag | name] \"固件\" [in \"文件夹\" [subfolders]] [newest] [refresh] [no_download] | path \"${FW_PATH}\" | hex \"AA 55 ${CMD}\" | text \"${SN}\" [model \"CRC-16/MODBUS\" | spec(width=16, poly=\"0x1021\", init=\"0xFFFF\", xorOut=\"0x0\", refIn=false, refOut=false)] [range(start=0, end=1024, excludeTail=4)] [output hex|dec|bin] [order little] [prefix] [lowercase] [expect \"${EXPECT_CRC}\"] [on_fail continue]\n"
        "    [V =] modbus \"R03 40001 2\" | modbus \"W06 @2 转速设定 ${SPEED}\" [timeout 3000ms] [on_fail continue]  // Modbus connection only: send one Modbus command (W[05|06|15|16] [@slave] target value[,value] [type] [order] / R[01-04] [@slave] target [count] [type] [order] / RAW [@slave] hex PDU) and wait for the device's confirmation; V = values read (space separated) or RAW response hex; exception / no response / timeout fails the step\n"
        "    foreach F in folder \"固件/主控\" | dir \"${FW_DIR}\" [filter \"*.bin;*.hex\"] [recursive] [sort name|name_desc|oldest|newest] [refresh] { ... }  // one pass per file (natural name order unless sort): F = file-area id (dir: path), F_NAME, F_PATH, F_SIZE, F_INDEX, F_EXT, F_MTIME; folder = file-area folder, dir = folder on this computer; refresh (folder only) re-reads an online / linked folder first\n"
        "    file tag \"${F}\" [in \"文件夹\" [subfolders]] [newest] [remove \"旧标签\"] [remove_prefix \"CRC:\"] [add \"CRC:${CRC}\"] [on_conflict fail|skip|move|suffix] [on_fail continue]  // change a file-area file's tags: removes first, then adds; on_conflict = another file already has the tag\n"
        "    file tag \"X\" set \"a\" | clear  // replace / clear all tags\n"
        "    file move \"X\" to \"文件夹\" | file rename \"X\" to \"新名称\" | file favorite|unfavorite|remove \"X\"  // move / remove only imported files; rename of a linked / online file renames the real file\n"
        "    [ID =] file import \"D:/out/app.bin\" to \"文件夹\"  // ordinary folder: register; linked folder: copy into it; online folder: upload\n"
        "    file upload \"log.csv\" to \"在线文件夹\"  // local path (relative = log folder) or file-area file; overwrites\n"
        "    file sync \"文件夹\" [subfolders]  // re-read an online folder / linked folder\n"
        "    // tag/move/rename/favorite on a local path not in the file area: add import_to \"普通文件夹\"; imported files never go into linked / online folders\n"
        "    // checksum: model defaults to CRC-32 and may be a variable such as model \"${CRC_MODEL}\" (its value is a model name, checked at run time); CRC holds the value written per output/order (default uppercase hex, big-endian, no 0x), SIZE the byte count; a mismatch with expect fails the step\n"
        "    [RES =] script [on_fail continue] \"\"\"\n<JavaScript: vars.NAME, line, ch(\"channel\"), log(...); return false = fail>\n    \"\"\"\n"
        "    channel_send start|stop|once [profile \"p1\"]\n"
        "    @StepName log \"...\"   then   goto \"StepName\"\n"
        "    return ok|fail [\"msg\"] [value \"${RET}\"]\n"
        "    cleanup { send cmd \"stopCmdId\" ... }  // optional, last in the flow: runs when the flow fails, times out or is stopped (not on success)\n"
        "}\n"
        "Flows that start motors, heaters or other outputs must end with a cleanup block that puts the device in a safe state (e.g. send STOP), "
        "so a failure or the user pressing Stop never leaves it running. Cleanup's own failure does not change the flow result; goto in cleanup can only target cleanup steps.\n"
        "Text in quotes is a string; bare numbers and durations (1000ms) are numbers. In expr(...) variables that look like\n"
        "numbers are numbers: use String(VAR) before string methods.\n\n"
        "## Example\n"
        "```flowcode\n")
        + exampleFlowCode() + QStringLiteral("```\n");
}

} // namespace Ai
