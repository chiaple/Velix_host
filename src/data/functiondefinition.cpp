#include "data/functiondefinition.h"

#include <QJsonArray>
#include <QJsonValue>

QJsonObject FunctionDefinition::toJson() const
{
    QJsonArray outputArray;
    for (const FunctionOutput &output : outputs) {
        outputArray.append(QJsonObject{{QStringLiteral("key"), output.key},
                                       {QStringLiteral("name"), output.name},
                                       {QStringLiteral("unit"), output.unit},
                                       {QStringLiteral("color"), output.color.name()}});
    }
    return QJsonObject{{QStringLiteral("id"), id},
                       {QStringLiteral("name"), name},
                       {QStringLiteral("code"), code},
                       {QStringLiteral("outputs"), outputArray},
                       {QStringLiteral("enabled"), enabled},
                       {QStringLiteral("sampleRate"), sampleRate}};
}

bool FunctionDefinition::fromJson(const QJsonObject &object, FunctionDefinition *out, QString *error)
{
    if (!out)
        return false;
    FunctionDefinition def;
    def.id = object.value(QStringLiteral("id")).toString();
    def.name = object.value(QStringLiteral("name")).toString().trimmed();
    def.code = object.value(QStringLiteral("code")).toString();
    def.enabled = object.value(QStringLiteral("enabled")).toBool(true);
    def.sampleRate = qBound(1, object.value(QStringLiteral("sampleRate")).toInt(1000), 10000);
    if (def.name.isEmpty() || def.code.isEmpty()) {
        if (error)
            *error = QStringLiteral("function 名称和代码不能为空");
        return false;
    }
    for (const QJsonValue &value : object.value(QStringLiteral("outputs")).toArray()) {
        const QJsonObject outputObject = value.toObject();
        FunctionOutput output;
        output.key = outputObject.value(QStringLiteral("key")).toString().trimmed();
        output.name = outputObject.value(QStringLiteral("name")).toString().trimmed();
        output.unit = outputObject.value(QStringLiteral("unit")).toString();
        output.color = QColor(outputObject.value(QStringLiteral("color")).toString());
        if (!output.key.isEmpty())
            def.outputs.append(output);
    }
    *out = def;
    return true;
}

QJsonArray FunctionDefinition::migrateLegacyVirtualChannels(const QJsonArray &legacy)
{
    QJsonArray functions;
    for (const QJsonValue &value : legacy) {
        const QJsonObject object = value.toObject();
        if (object.value(QStringLiteral("code")).toString().isEmpty())
            continue;
        functions.append(fromLegacyVirtualChannel(object).toJson());
    }
    return functions;
}

QJsonArray FunctionDefinition::takeLegacyFunctions(QJsonArray &functions)
{
    QJsonArray virtuals;
    QJsonArray rest;
    for (const QJsonValue &value : std::as_const(functions)) {
        const QJsonObject object = value.toObject();
        const QJsonArray outputs = object.value(QStringLiteral("outputs")).toArray();
        const bool legacy = object.value(QStringLiteral("id")).toString().startsWith(QLatin1String("legacy-"))
                            && outputs.size() == 1
                            && outputs.first().toObject().value(QStringLiteral("key")).toString() == QLatin1String("value");
        if (!legacy) {
            rest.append(value);
            continue;
        }
        const QJsonObject output = outputs.first().toObject();
        virtuals.append(QJsonObject{{QStringLiteral("name"), output.value(QStringLiteral("name")).toString(
                                                                 object.value(QStringLiteral("name")).toString())},
                                    {QStringLiteral("unit"), output.value(QStringLiteral("unit"))},
                                    {QStringLiteral("color"), output.value(QStringLiteral("color"))},
                                    {QStringLiteral("code"), object.value(QStringLiteral("code"))}});
    }
    functions = rest;
    return virtuals;
}

FunctionDefinition FunctionDefinition::fromLegacyVirtualChannel(const QJsonObject &legacy)
{
    FunctionDefinition def;
    def.id = QStringLiteral("legacy-%1").arg(legacy.value(QStringLiteral("name")).toString());
    def.name = legacy.value(QStringLiteral("name")).toString();
    def.code = legacy.value(QStringLiteral("code")).toString();
    def.sampleRate = 1000;
    FunctionOutput output;
    output.key = QStringLiteral("value");
    output.name = def.name;
    output.unit = legacy.value(QStringLiteral("unit")).toString();
    output.color = QColor(legacy.value(QStringLiteral("color")).toString());
    def.outputs.append(output);
    return def;
}
