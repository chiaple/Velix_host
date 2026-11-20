#include "data/functiondefinition.h"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>

namespace {
const QString kRunMode = QStringLiteral("runMode");
const QString kFollowInput = QStringLiteral("input");
const QString kGenerate = QStringLiteral("generate");
} // namespace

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
                       {QStringLiteral("sampleRate"), sampleRate},
                       {kRunMode, runMode == RunMode::Generate ? kGenerate : kFollowInput},
                       {QStringLiteral("everyFrames"), everyFrames},
                       {QStringLiteral("everyMs"), everyMs}};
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
    // 后来加的：老定义没有，就是每帧都算
    def.everyFrames = qBound(1, object.value(QStringLiteral("everyFrames")).toInt(1), kMaxEveryFrames);
    def.everyMs = qBound(0, object.value(QStringLiteral("everyMs")).toInt(0), kMaxEveryMs);
    const QString mode = object.value(kRunMode).toString();
    def.runMode = mode == kGenerate      ? RunMode::Generate
                  : mode == kFollowInput ? RunMode::FollowInput
                                         : inferRunMode(def.code);  // v0.7.0 及以前没有这一项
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
        QJsonObject function = fromLegacyVirtualChannel(object).toJson();
        // 通道位置原样带过去，恢复后工作台上绑的通道不错位
        QJsonArray outputs = function.value(QStringLiteral("outputs")).toArray();
        QJsonObject output = outputs.first().toObject();
        output.insert(QStringLiteral("storeIndex"), object.value(QStringLiteral("storeIndex")).toInt(-1));
        outputs.replace(0, output);
        function.insert(QStringLiteral("outputs"), outputs);
        function.insert(QStringLiteral("actualChannelCount"), object.value(QStringLiteral("actualChannelCount")).toInt());
        functions.append(function);
    }
    return functions;
}

FunctionDefinition FunctionDefinition::fromLegacyVirtualChannel(const QJsonObject &legacy)
{
    FunctionDefinition def;
    def.id = QStringLiteral("legacy-%1").arg(legacy.value(QStringLiteral("name")).toString());
    def.name = legacy.value(QStringLiteral("name")).toString();
    def.code = legacy.value(QStringLiteral("code")).toString();
    def.sampleRate = 1000;
    def.runMode = inferRunMode(def.code);
    FunctionOutput output;
    output.key = QStringLiteral("value");
    output.name = def.name;
    output.unit = legacy.value(QStringLiteral("unit")).toString();
    output.color = QColor(legacy.value(QStringLiteral("color")).toString());
    def.outputs.append(output);
    return def;
}

QString FunctionDefinition::graphSource(const QString &code)
{
    // 格式跟图形编辑器生成的一样(见 VirtualChannelGraphEditor::code)：
    //   // velix-graph: <base64 的图形 JSON>
    //   // velix-graph-hash: <其余代码的 SHA-256>
    // 哈希对不上说明代码被手改过，就不算图形生成的
    static const QString graphPrefix = QStringLiteral("// velix-graph: ");
    static const QString hashPrefix = QStringLiteral("// velix-graph-hash: ");
    QString graphText, hashText;
    QStringList body;
    for (const QString &line : code.split(QLatin1Char('\n'))) {
        if (line.startsWith(graphPrefix))
            graphText = line.mid(graphPrefix.size());
        else if (line.startsWith(hashPrefix))
            hashText = line.mid(hashPrefix.size());
        else
            body.append(line);
    }
    if (graphText.isEmpty() || hashText.isEmpty())
        return {};
    if (QCryptographicHash::hash(body.join(QLatin1Char('\n')).toUtf8(), QCryptographicHash::Sha256).toHex()
        != hashText.toLatin1())
        return {};
    const QJsonDocument graph = QJsonDocument::fromJson(QByteArray::fromBase64(graphText.toLatin1()));
    return graph.isObject() ? graph.object().value(QStringLiteral("source")).toString() : QString();
}

FunctionDefinition::RunMode FunctionDefinition::inferRunMode(const QString &code)
{
    return graphSource(code) == QLatin1String("channel") ? RunMode::FollowInput : RunMode::Generate;
}

QJsonArray FunctionDefinition::withoutChannelSlots(const QJsonArray &functions)
{
    QJsonArray result;
    for (const QJsonValue &value : functions) {
        QJsonObject function = value.toObject();
        function.remove(QStringLiteral("actualChannelCount"));
        QJsonArray outputs = function.value(QStringLiteral("outputs")).toArray();
        for (int i = 0; i < outputs.size(); ++i) {
            QJsonObject output = outputs.at(i).toObject();
            output.remove(QStringLiteral("storeIndex"));
            outputs.replace(i, output);
        }
        function.insert(QStringLiteral("outputs"), outputs);
        result.append(function);
    }
    return result;
}
