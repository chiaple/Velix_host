#include "data/functiondefinition.h"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>

#include <cmath>

namespace {
const QString kRunMode = QStringLiteral("runMode");
const QString kFollowInput = QStringLiteral("input");
const QString kGenerate = QStringLiteral("generate");
const QString kLanguage = QStringLiteral("language");
const QString kFormula = QStringLiteral("formula");
const QString kLegacyJs = QStringLiteral("legacyJavaScript");
// 图形编辑器生成的代码开头两行：旧版 JavaScript 用 //，公式用 #
const QString kJsGraph = QStringLiteral("// velix-graph: ");
const QString kJsHash = QStringLiteral("// velix-graph-hash: ");
const QString kGraph = QStringLiteral("# velix-graph: ");
const QString kHash = QStringLiteral("# velix-graph-hash: ");

QString number(double value)
{
    return QString::number(value, 'g', 12);
}

// 图形里填的值：数字原样，否则是通道名
QString operand(const QString &value)
{
    bool ok = false;
    const double constant = value.trimmed().toDouble(&ok);
    if (ok)
        return number(constant);
    return QStringLiteral("[%1]").arg(value.trimmed());
}

QString formulaFromGraph(const QJsonObject &graph)
{
    const QString source = graph.value(QStringLiteral("source")).toString();
    const QString a = number(graph.value(QStringLiteral("amplitude")).toDouble());
    const QString f = number(graph.value(QStringLiteral("frequency")).toDouble());
    const QString p = number(graph.value(QStringLiteral("phase")).toDouble());  // 弧度
    const QString angle = QStringLiteral("2 * pi * %1 * t + %2").arg(f, p);
    QString value;
    if (source == QLatin1String("channel")) {
        const QString channel = graph.value(QStringLiteral("channel")).toString().trimmed();
        value = channel.isEmpty() ? QStringLiteral("0") : QStringLiteral("[%1]").arg(channel);  // 还没选通道：0
    } else if (source == QLatin1String("sine"))
        value = QStringLiteral("%1 * sin(%2)").arg(a, angle);
    else if (source == QLatin1String("square"))
        value = QStringLiteral("%1 * (sin(%2) >= 0 ? 1 : -1)").arg(a, angle);
    else if (source == QLatin1String("triangle"))
        value = QStringLiteral("%1 * (2 / pi) * asin(sin(%2))").arg(a, angle);
    else if (source == QLatin1String("noise"))
        value = QStringLiteral("noise(%1)").arg(a);
    else
        value = number(graph.value(QStringLiteral("constant")).toDouble());

    QStringList lines{QStringLiteral("value = ") + value};
    for (const QJsonValue &stepValue : graph.value(QStringLiteral("steps")).toArray()) {
        const QJsonObject step = stepValue.toObject();
        const QString op = step.value(QStringLiteral("op")).toString();
        const QString v = step.value(QStringLiteral("value")).toString();
        const QString v2 = step.value(QStringLiteral("value2")).toString();
        QString expression;
        if (op == QLatin1String("clamp"))
            expression = QStringLiteral("min(%1, max(%2, value))").arg(operand(v2), operand(v));
        else if (op == QLatin1String("abs") || op == QLatin1String("floor") || op == QLatin1String("ceil")
                 || op == QLatin1String("sqrt"))
            expression = QStringLiteral("%1(value)").arg(op);
        else if (op == QLatin1String("round"))
            expression = QStringLiteral("floor(value + 0.5)");
        else if (op == QLatin1String("square"))
            expression = QStringLiteral("value * value");
        else if (op == QLatin1String("movingAverage")) {
            bool ok = false;
            const double n = v.trimmed().toDouble(&ok);
            expression = QStringLiteral("avg(value, %1)").arg(ok ? qBound(2, int(std::lround(n)), 1000) : 5);
        } else if (op == QLatin1String("lowPass") || op == QLatin1String("highPass")) {
            expression = QStringLiteral("%1(value, %2)")
                             .arg(op == QLatin1String("lowPass") ? QStringLiteral("smooth") : QStringLiteral("smoothhp"),
                                  operand(v));
        } else {
            expression = QStringLiteral("value %1 %2").arg(op, operand(v));
        }
        lines.append(QStringLiteral("value = ") + expression);
    }
    const QJsonObject condition = graph.value(QStringLiteral("condition")).toObject();
    if (condition.value(QStringLiteral("enabled")).toBool()) {
        lines.append(QStringLiteral("value = value %1 %2 ? %3 : %4")
                         .arg(condition.value(QStringLiteral("op")).toString(QStringLiteral(">")),
                              operand(condition.value(QStringLiteral("value")).toString(QStringLiteral("0"))),
                              operand(condition.value(QStringLiteral("true")).toString(QStringLiteral("1"))),
                              operand(condition.value(QStringLiteral("false")).toString(QStringLiteral("0")))));
    }
    lines.append(QStringLiteral("value"));
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}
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
    QJsonObject object{{QStringLiteral("id"), id},
                       {QStringLiteral("name"), name},
                       {QStringLiteral("code"), code},
                       {kLanguage, kFormula},
                       {QStringLiteral("outputs"), outputArray},
                       {QStringLiteral("enabled"), enabled},
                       {QStringLiteral("sampleRate"), sampleRate},
                       {kRunMode, runMode == RunMode::Generate ? kGenerate : kFollowInput},
                       {QStringLiteral("everyFrames"), everyFrames},
                       {QStringLiteral("everyMs"), everyMs}};
    if (legacyJavaScript)
        object.insert(kLegacyJs, true);
    return object;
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
    def.legacyJavaScript = object.value(kLegacyJs).toBool(false);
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
    if (object.value(kLanguage).toString() != kFormula)
        upgradeJavaScript(&def);  // 2026-12-05 以前保存的：JavaScript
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
    upgradeJavaScript(&def);  // 老版本的虚拟通道都是 JavaScript
    return def;
}

QJsonObject FunctionDefinition::graphOf(const QString &code)
{
    // 图形编辑器生成的代码开头两行：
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

QString FunctionDefinition::graphSource(const QString &code)
{
    return graphOf(code).value(QStringLiteral("source")).toString();
}

QString FunctionDefinition::graphCode(const QJsonObject &graph)
{
    const QString body = formulaFromGraph(graph);
    const QByteArray graphJson = QJsonDocument(graph).toJson(QJsonDocument::Compact).toBase64();
    const QByteArray hash = QCryptographicHash::hash(body.toUtf8(), QCryptographicHash::Sha256).toHex();
    return kGraph + QString::fromLatin1(graphJson) + QLatin1Char('\n') + kHash + QString::fromLatin1(hash)
           + QLatin1Char('\n') + body;
}

void FunctionDefinition::upgradeJavaScript(FunctionDefinition *def)
{
    if (!def || def->code.trimmed().isEmpty())
        return;
    const QJsonObject graph = graphOf(def->code);
    if (!graph.isEmpty()) {
        // 图形编辑器生成的：按图形重新生成公式，算出来的跟原来一样
        if (graph.contains(QStringLiteral("sampleRate")))
            def->sampleRate = qBound(1, graph.value(QStringLiteral("sampleRate")).toInt(def->sampleRate), 10000);
        def->code = graphCode(graph);
        return;
    }
    // 手写的：改成注释保留，等用户改写成公式
    QStringList lines{QStringLiteral("# 以下是旧版 JavaScript 代码，已停用。请参照它改写为公式，例如：%1 = Ia * 2")
                          .arg(def->outputs.isEmpty() ? QStringLiteral("value") : def->outputs.first().key)};
    for (const QString &line : def->code.split(QLatin1Char('\n')))
        lines.append(QStringLiteral("# ") + line);
    def->code = lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
    def->legacyJavaScript = true;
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
