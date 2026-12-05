#include "data/functiondefinition.h"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>


namespace {
const QString kRunMode = QStringLiteral("runMode");
const QString kFollowInput = QStringLiteral("input");
const QString kGenerate = QStringLiteral("generate");
const QString kKind = QStringLiteral("kind");
// 以前图形编辑器生成的代码开头两行：旧版 JavaScript 用 //，公式用 #
const QString kJsGraph = QStringLiteral("// velix-graph: ");
const QString kJsHash = QStringLiteral("// velix-graph-hash: ");
const QString kGraph = QStringLiteral("# velix-graph: ");
const QString kHash = QStringLiteral("# velix-graph-hash: ");

QString kindName(FunctionDefinition::Kind kind)
{
    switch (kind) {
    case FunctionDefinition::Kind::Plugin: return QStringLiteral("plugin");
    case FunctionDefinition::Kind::Retired: return QStringLiteral("retired");
    default: return QStringLiteral("graph");
    }
}
} // namespace

QString FunctionDefinition::outputKey(int index)
{
    return index <= 0 ? QStringLiteral("value") : QStringLiteral("value%1").arg(index + 1);
}

FunctionDefinition::RunMode FunctionDefinition::runModeFor(const QJsonObject &graph)
{
    return graph.value(QStringLiteral("source")).toString() == QLatin1String("channel") ? RunMode::FollowInput
                                                                                         : RunMode::Generate;
}

QJsonObject FunctionDefinition::toJson() const
{
    QJsonArray outputArray;
    for (const FunctionOutput &output : outputs) {
        outputArray.append(QJsonObject{{QStringLiteral("key"), output.key},
                                       {QStringLiteral("name"), output.name},
                                       {QStringLiteral("unit"), output.unit},
                                       {QStringLiteral("color"), output.color.name()}});
    }
    QJsonObject object{{QStringLiteral("id"), id},
                       {QStringLiteral("name"), name},
                       {kKind, kindName(kind)},
                       {QStringLiteral("outputs"), outputArray},
                       {QStringLiteral("enabled"), enabled},
                       {QStringLiteral("sampleRate"), sampleRate},
                       {kRunMode, runMode == RunMode::Generate ? kGenerate : kFollowInput},
                       {QStringLiteral("everyFrames"), everyFrames},
                       {QStringLiteral("everyMs"), everyMs}};
    switch (kind) {
    case Kind::Graph:
        object.insert(QStringLiteral("graph"), graph);
        break;
    case Kind::Plugin:
        object.insert(QStringLiteral("plugin"),
                      QJsonObject{{QStringLiteral("type"), pluginType},
                                  {QStringLiteral("params"), pluginParams},
                                  {QStringLiteral("inputs"), QJsonArray::fromStringList(pluginInputs)}});
        break;
    case Kind::Retired:
        object.insert(QStringLiteral("code"), code);
        break;
    }
    return object;
}

bool FunctionDefinition::fromJson(const QJsonObject &object, FunctionDefinition *out, QString *error)
{
    if (!out)
        return false;
    FunctionDefinition def;
    def.id = object.value(QStringLiteral("id")).toString();
    def.name = object.value(QStringLiteral("name")).toString().trimmed();
    def.enabled = object.value(QStringLiteral("enabled")).toBool(true);
    def.sampleRate = qBound(1, object.value(QStringLiteral("sampleRate")).toInt(1000), 10000);
    // 后来加的：老定义没有，就是每帧都算
    def.everyFrames = qBound(1, object.value(QStringLiteral("everyFrames")).toInt(1), kMaxEveryFrames);
    def.everyMs = qBound(0, object.value(QStringLiteral("everyMs")).toInt(0), kMaxEveryMs);
    const QString mode = object.value(kRunMode).toString();
    const bool hasMode = mode == kGenerate || mode == kFollowInput;
    def.runMode = mode == kGenerate ? RunMode::Generate : RunMode::FollowInput;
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
    if (def.name.isEmpty()) {
        if (error)
            *error = QStringLiteral("function 名称不能为空");
        return false;
    }

    const QString kind = object.value(kKind).toString();
    if (kind == QLatin1String("plugin")) {
        def.kind = Kind::Plugin;
        const QJsonObject plugin = object.value(QStringLiteral("plugin")).toObject();
        def.pluginType = plugin.value(QStringLiteral("type")).toString().trimmed();
        def.pluginParams = plugin.value(QStringLiteral("params")).toObject();
        for (const QJsonValue &input : plugin.value(QStringLiteral("inputs")).toArray())
            def.pluginInputs.append(input.isDouble() ? QString::number(input.toDouble(), 'g', 17) : input.toString());
    } else if (kind == QLatin1String("graph")) {
        def.kind = Kind::Graph;
        def.graph = object.value(QStringLiteral("graph")).toObject();
    } else if (kind == QLatin1String("retired")) {
        def.kind = Kind::Retired;
        def.code = object.value(QStringLiteral("code")).toString();
    } else {
        // 2026-12-05 以前保存的：code 是 JavaScript 或公式
        const QString code = object.value(QStringLiteral("code")).toString();
        if (code.trimmed().isEmpty()) {
            if (error)
                *error = QStringLiteral("function 缺少运算定义");
            return false;
        }
        def.code = code;
        upgradeCode(&def);
        if (!hasMode && def.kind == Kind::Retired)
            def.runMode = RunMode::Generate;  // v0.7.0 及以前没有运行方式：手写的一直会自己出数
    }
    if (def.kind == Kind::Graph) {
        // 内置运算的运行方式、采样率由图形定(编辑窗口保存的一定一致；没存运行方式的老定义按信号源推断)
        if (!hasMode)
            def.runMode = runModeFor(def.graph);
        if (def.graph.contains(QStringLiteral("sampleRate")))
            def.sampleRate = qBound(1, def.graph.value(QStringLiteral("sampleRate")).toInt(def.sampleRate), 10000);
        if (def.outputs.isEmpty())
            def.outputs.append({outputKey(0), def.name, QString(), QColor()});
        while (def.outputs.size() > 1)
            def.outputs.removeLast();  // 内置运算只有一路输出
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
    def.runMode = RunMode::Generate;
    FunctionOutput output;
    output.key = outputKey(0);
    output.name = def.name;
    output.unit = legacy.value(QStringLiteral("unit")).toString();
    output.color = QColor(legacy.value(QStringLiteral("color")).toString());
    def.outputs.append(output);
    upgradeCode(&def);  // 老版本的虚拟通道都是 JavaScript
    if (def.kind == Kind::Graph) {
        def.runMode = runModeFor(def.graph);
        def.sampleRate = qBound(1, def.graph.value(QStringLiteral("sampleRate")).toInt(1000), 10000);
    }
    return def;
}

QJsonObject FunctionDefinition::graphOf(const QString &code)
{
    // 以前图形编辑器生成的代码开头两行：
    //   # velix-graph: <base64 的图形 JSON>        (旧版 JavaScript 是 // velix-graph: )
    //   # velix-graph-hash: <其余代码的 SHA-256>
    // 哈希对不上说明代码被手改过，就不算图形生成的
    QString graphText, hashText;
    QStringList body;
    for (const QString &line : code.split(QLatin1Char('\n'))) {
        if (line.startsWith(kGraph))
            graphText = line.mid(kGraph.size());
        else if (line.startsWith(kJsGraph))
            graphText = line.mid(kJsGraph.size());
        else if (line.startsWith(kHash))
            hashText = line.mid(kHash.size());
        else if (line.startsWith(kJsHash))
            hashText = line.mid(kJsHash.size());
        else
            body.append(line);
    }
    if (graphText.isEmpty() || hashText.isEmpty())
        return {};
    if (QCryptographicHash::hash(body.join(QLatin1Char('\n')).toUtf8(), QCryptographicHash::Sha256).toHex()
        != hashText.toLatin1())
        return {};
    const QJsonDocument graph = QJsonDocument::fromJson(QByteArray::fromBase64(graphText.toLatin1()));
    return graph.isObject() ? graph.object() : QJsonObject();
}

void FunctionDefinition::upgradeCode(FunctionDefinition *def)
{
    const QJsonObject graph = graphOf(def->code);
    if (!graph.isEmpty()) {
        // 图形编辑器生成的：直接用图形，算出来的跟原来一样
        def->kind = Kind::Graph;
        def->graph = graph;
        def->code.clear();
        return;
    }
    // 手写的：原代码留着，停用
    def->kind = Kind::Retired;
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
