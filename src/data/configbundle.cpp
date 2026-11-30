#include "data/configbundle.h"

#include "data/filestore.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>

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
    return {Part::Appearance, Part::Workspace, Part::Commands, Part::Flows, Part::Files, Part::Protocols,
            Part::Connection};
}

QString key(Part part)
{
    switch (part) {
    case Part::Appearance:
        return QStringLiteral("appearance");
    case Part::Workspace:
        return QStringLiteral("workspace");
    case Part::Commands:
        return QStringLiteral("commands");
    case Part::Flows:
        return QStringLiteral("flows");
    case Part::Files:
        return QStringLiteral("files");
    case Part::Protocols:
        return QStringLiteral("protocols");
    case Part::Connection:
        break;
    }
    return QStringLiteral("connection");
}

QString label(Part part)
{
    // 不是 QObject，没有 tr()，用 QCoreApplication::translate 达到一样的效果(以后要做翻译也能找到这些字)
    switch (part) {
    case Part::Appearance:
        return QCoreApplication::translate("ConfigBundle", "外观(白天 / 夜间、颜色、背景图)");
    case Part::Workspace:
        return QCoreApplication::translate("ConfigBundle", "工作台(页面和里面的控件)");
    case Part::Commands:
        return QCoreApplication::translate("ConfigBundle", "指令");
    case Part::Flows:
        return QCoreApplication::translate("ConfigBundle", "流程和触发规则(所有方案)");
    case Part::Files:
        return QCoreApplication::translate("ConfigBundle", "文件区(这台电脑上的文件路径，换电脑多半对不上)");
    case Part::Protocols:
        return QCoreApplication::translate("ConfigBundle", "自定义协议(帧格式定义)");
    case Part::Connection:
        break;
    }
    return QCoreApplication::translate("ConfigBundle", "连接设置(各连接方式的参数)和命令行设置");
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
    return file.value("parts").toObject();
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

QJsonObject filesPart(const QJsonArray &files)
{
    return {{"files", files}};
}

QJsonArray filesFromPart(const QJsonObject &part)
{
    if (part.contains("files"))
        return part.value("files").toArray();
    // 以前的版本按方案分开：{"list": [{"id", "name", "files"}]}，合成一份
    QList<QJsonArray> areas;
    for (const QJsonValue &value : part.value("list").toArray())
        areas.append(value.toObject().value("files").toArray());
    return FileStore::mergeJson(areas);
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
