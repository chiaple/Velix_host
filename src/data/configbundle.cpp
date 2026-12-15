#include "data/configbundle.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QUrl>

namespace ConfigBundle {

namespace {

const QString kFormatKey = QStringLiteral("velixConfig");

// 在方案列表里按 id 找，返回下标，找不到返回 -1
int indexOf(const QJsonArray &list, const QString &id)
{
    for (int i = 0; i < list.size(); ++i) {
        if (list.at(i).toObject().value("id").toString() == id)
            return i;
    }
    return -1;
}

// 方案列表里每个方案只留 id、name 和某一样(automation 或 files)
QJsonObject onlyField(const QJsonObject &profiles, const QString &field, bool withCurrent)
{
    QJsonArray list;
    for (const QJsonValue &value : profiles.value("list").toArray()) {
        const QJsonObject profile = value.toObject();
        list.append(QJsonObject{{"id", profile.value("id")}, {"name", profile.value("name")}, {field, profile.value(field)}});
    }
    QJsonObject part{{"list", list}};
    if (withCurrent)
        part.insert("current", profiles.value("current"));
    return part;
}

} // namespace

QList<Part> allParts()
{
    return {Part::Appearance, Part::Workspace, Part::PageTemplates, Part::Channels, Part::ChannelSend, Part::Functions,
            Part::Commands, Part::Flows, Part::Protocols, Part::Connection, Part::Console,
            Part::FileArea, Part::Assistant, Part::Preferences};
}

QString key(Part part)
{
    switch (part) {
    case Part::Appearance: return QStringLiteral("appearance");
    case Part::Workspace: return QStringLiteral("workspace");
    case Part::PageTemplates: return QStringLiteral("pageTemplates");
    case Part::Channels: return QStringLiteral("channels");
    case Part::ChannelSend: return QStringLiteral("channelSend");
    case Part::Functions: return QStringLiteral("functions");
    case Part::Commands: return QStringLiteral("commands");
    case Part::Flows: return QStringLiteral("flows");
    case Part::Protocols: return QStringLiteral("protocols");
    case Part::Connection: return QStringLiteral("connection");
    case Part::Console: return QStringLiteral("console");
    case Part::FileArea: return QStringLiteral("fileArea");
    case Part::Assistant: return QStringLiteral("assistant");
    case Part::Preferences: return QStringLiteral("preferences");
    }
    return {};
}

QString label(Part part)
{
    switch (part) {
    case Part::Appearance: return QCoreApplication::translate("ConfigBundle", "外观与主题");
    case Part::Workspace: return QCoreApplication::translate("ConfigBundle", "工作台与控件");
    case Part::PageTemplates: return QCoreApplication::translate("ConfigBundle", "页面模板(工作台保存的页面模板)");
    case Part::Channels: return QCoreApplication::translate("ConfigBundle", "通道名称、单位与模板");
    case Part::ChannelSend: return QCoreApplication::translate("ConfigBundle", "通道发送方案");
    case Part::Functions: return QCoreApplication::translate("ConfigBundle", "自定义函数");
    case Part::Commands: return QCoreApplication::translate("ConfigBundle", "指令库");
    case Part::Flows: return QCoreApplication::translate("ConfigBundle", "自动化流程、规则与变量（所有方案）");
    case Part::Protocols: return QCoreApplication::translate("ConfigBundle", "自定义协议");
    case Part::Connection: return QCoreApplication::translate("ConfigBundle", "连接配置（含 Modbus 测点）");
    case Part::Console: return QCoreApplication::translate("ConfigBundle", "终端配置");
    case Part::FileArea: return QCoreApplication::translate("ConfigBundle", "文件区配置（索引、标签、在线位置与视图）");
    case Part::Assistant: return QCoreApplication::translate("ConfigBundle", "AI 助手配置");
    case Part::Preferences: return QCoreApplication::translate("ConfigBundle", "软件偏好设置");
    }
    return {};
}

static const QStringList channelKeys{"channelNames", "channelUnits", "channelProfiles", "deviceChannels"};
static const QStringList functionKeys{"functions", "virtualChannels"};

QJsonObject splitLayout(QJsonObject layout)
{
    auto take = [&layout](const QStringList &keys) {
        QJsonObject result;
        for (const auto &k : keys)
            if (layout.contains(k))
                result.insert(k, layout.take(k));
        return result;
    };
    const auto channels = take(channelKeys);
    const auto functions = take(functionKeys);
    const auto send = layout.take("channelSendProfiles").toArray();
    return {{"workspace", layout}, {"channels", channels}, {"channelSend", send}, {"functions", functions}};
}

QJsonObject combineLayout(const QJsonObject &parts)
{
    auto layout = parts.value("workspace").toObject();
    auto replace = [&layout](const QStringList &keys, const QJsonObject &values) {
        for (const auto &k : keys) {
            layout.remove(k);
            if (values.contains(k))
                layout.insert(k, values.value(k));
        }
    };
    replace(channelKeys, parts.value("channels").toObject());
    replace(functionKeys, parts.value("functions").toObject());
    layout.insert("channelSendProfiles", parts.value("channelSend").toArray());
    return layout;
}

static QJsonObject scrubEndpoint(QJsonObject obj, const QString &field)
{
    obj.remove("password");
    obj.remove("apiKey");
    obj.remove("rememberPassword");
    const auto text = obj.value(field).toString();
    const QUrl url(text);
    if ((!url.isValid() && (text.contains('@') || text.contains('?') || text.contains('#')))
        || (url.isRelative() && text.contains('@')))
        obj.insert(field, QString());
    else if (!url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment())
        obj.insert(field, url.toString(QUrl::RemoveUserInfo | QUrl::RemoveQuery | QUrl::RemoveFragment));
    return obj;
}

QJsonObject withoutSecrets(QJsonObject parts)
{
    if (parts.contains("connection")) {
        auto connection = parts.value("connection").toObject();
        auto panels = connection.value("panels").toObject();
        for (const auto &id : panels.keys())
            panels.insert(id, scrubEndpoint(panels.value(id).toObject(), "url"));
        connection.insert("panels", panels);
        parts.insert("connection", connection);
    }
    if (parts.contains("assistant"))
        parts.insert("assistant", scrubEndpoint(parts.value("assistant").toObject(), "baseUrl"));
    if (parts.contains("console")) {
        auto console = parts.value("console").toObject();
        console.remove("history");
        parts.insert("console", console);
    }
    if (parts.contains("fileArea")) {
        auto area = parts.value("fileArea").toObject();
        QJsonArray locations;
        for (const auto &v : area.value("connections").toArray())
            locations.append(scrubEndpoint(v.toObject(), "url"));
        area.insert("connections", locations);
        parts.insert("fileArea", area);
    }
    return parts;
}

QJsonObject restorePanelPasswords(QJsonObject panels, const QJsonObject &local)
{
    for (const auto &id : panels.keys()) {
        const auto old = local.value(id).toObject();
        auto panel = panels.value(id).toObject();
        if (panel.contains("password") || !old.contains("password") || !panel.contains("host"))
            continue;
        bool same = true;
        for (const auto &k : {"host", "port", "user", "username", "auth"})
            same = same && panel.value(k) == old.value(k);
        if (same) {
            panel.insert("password", old.value("password"));
            panel.insert("rememberPassword", old.value("rememberPassword"));
            panels.insert(id, panel);
        }
    }
    return panels;
}

QJsonObject parts(const QJsonObject &file, QString *error)
{
    if (!file.contains(kFormatKey)) {
        if (error)
            *error = QCoreApplication::translate("ConfigBundle", "这不是 Velix 导出的配置文件");
        return {};
    }
    if (file.value(kFormatKey).toInt() > kVersion) {
        if (error)
            *error = QCoreApplication::translate("ConfigBundle", "这个配置文件是更新版本的上位机导出的，请先升级");
        return {};
    }
    auto result = file.value("parts").toObject();
    if (file.value(kFormatKey).toInt() < 2) {
        result.remove("files"); // 旧版按方案保存的文件区结构不能直接恢复
        if (result.value("workspace").isObject()) {
            const auto split = splitLayout(result.take("workspace").toObject());
            for (auto it = split.begin(); it != split.end(); ++it)
                result.insert(it.key(), it.value());
        }
        auto connection = result.value("connection").toObject();
        if (connection.contains("console")) {
            result.insert("console", connection.take("console"));
            result.insert("connection", connection);
        }
    }
    if (result.contains("fileArea")) {
        const auto area = result.value("fileArea").toObject();
        bool valid = area.value("entries").isArray() && area.value("connections").isArray();
        for (const auto &entry : area.value("entries").toArray())
            valid = valid && entry.toObject().value("name").isString();
        for (const auto &entry : area.value("connections").toArray())
            valid = valid && !entry.toObject().value("id").toString().isEmpty()
                          && !entry.toObject().value("kind").toString().isEmpty();
        if (!valid) {
            if (error)
                *error = QCoreApplication::translate("ConfigBundle", "配置格式错误：%1").arg(label(Part::FileArea));
            return {};
        }
    }
    for (const auto part : allParts()) {
        const auto v = result.value(key(part));
        const bool array = part == Part::PageTemplates || part == Part::Commands || part == Part::Protocols || part == Part::ChannelSend;
        if (!v.isUndefined() && !(array ? v.isArray() : v.isObject())) {
            if (error)
                *error = QCoreApplication::translate("ConfigBundle", "配置格式错误：%1").arg(label(part));
            return {};
        }
    }
    return result;
}

QJsonObject makeFile(const QJsonObject &parts)
{
    return {{kFormatKey, kVersion},
            {"exportedAt", QDateTime::currentDateTime().toString(Qt::ISODate)},
            {"parts", parts}};
}

QJsonObject flowsPart(const QJsonObject &profiles)
{
    return onlyField(profiles, QStringLiteral("automation"), true);
}

QJsonObject mergeProfiles(const QJsonObject &current, const QJsonObject &flows)
{
    QJsonArray list = current.value("list").toArray();

    // 把文件里某一部分(field)合进 list
    auto mergeField = [&list](const QJsonObject &part, const QString &field) {
        for (const QJsonValue &value : part.value("list").toArray()) {
            const QJsonObject imported = value.toObject();
            const QString id = imported.value("id").toString();
            if (id.isEmpty())
                continue;
            const int index = indexOf(list, id);
            QJsonObject profile = index >= 0 ? list.at(index).toObject() : QJsonObject{{"id", id}};
            if (!imported.value("name").toString().isEmpty())
                profile.insert("name", imported.value("name"));
            profile.insert(field, imported.value(field));
            if (index >= 0)
                list.replace(index, profile);
            else
                list.append(profile);
        }
    };
    mergeField(flows, QStringLiteral("automation"));

    QString currentId = current.value("current").toString();
    const QString importedCurrent = flows.value("current").toString();
    if (!importedCurrent.isEmpty() && indexOf(list, importedCurrent) >= 0)
        currentId = importedCurrent;
    return {{"current", currentId}, {"list", list}};
}

} // namespace ConfigBundle
