#include "automation/automationstore.h"
#include "automation/choiceapi.h"

#include "comm/checksum.h"
#include "data/filestore.h"
#include "data/scriptwatchdog.h"

#include <QCoreApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJSEngine>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <functional>

#include "automation/flowvalidator.h"

namespace Automation {

namespace {

// 以前变量可以设成「文件 · 按标签 / 按文件名」("fileBy")，现在变量就是变量，按什么找文件归「传输文件」步骤。
// 读老配置时：file 正好是 "${这个变量}"、自己又没写 fileBy 的传输步骤，补上变量原来的设置，运行起来跟以前一样。
// if 的分支、repeat 的循环体里也要找
void applyFileBy(QJsonArray &steps, const QMap<QString, FileStore::Match> &fileBy)
{
    static const QRegularExpression whole(QStringLiteral(R"(^\$\{\s*([^}]*?)\s*\}$)"));
    for (qsizetype i = 0; i < steps.size(); ++i) {
        QJsonObject step = steps.at(i).toObject();
        if (step.value("type").toString() == QLatin1String("transfer") && !step.contains("fileBy")) {
            const QRegularExpressionMatch match = whole.match(step.value("file").toString());
            const FileStore::Match by = match.hasMatch() ? fileBy.value(match.captured(1), FileStore::Match::Any)
                                                         : FileStore::Match::Any;
            if (by != FileStore::Match::Any)
                step.insert("fileBy", FileStore::matchKey(by));
        }
        for (const char *branch : {"then", "else", "steps"}) {  // steps：repeat 的循环体
            if (step.contains(QLatin1String(branch))) {
                QJsonArray inner = step.value(QLatin1String(branch)).toArray();
                applyFileBy(inner, fileBy);
                step.insert(QLatin1String(branch), inner);
            }
        }
        steps.replace(i, step);
    }
}

// 用原始引用决定运行时的匹配方式。普通变量此时已展开，共享变量可能仍是占位符。
class VariableMatching
{
public:
    explicit VariableMatching(const QMap<QString, VariableInput> &inputs)
    {
        for (auto it = inputs.cbegin(); it != inputs.cend(); ++it)
            if (!it->caseSensitive)
                ignored.insert(it.key());
    }

    void apply(const Flow &source, Flow &runtime) const
    {
        if (ignored.isEmpty())
            return;
        auto local = *this;
        for (const QString &name : source.paramNames()) local.ignored.remove(name);
        for (const QString &name : source.localNames()) local.ignored.remove(name);
        local.steps(source.steps, runtime.steps);
        local.steps(source.cleanup, runtime.cleanup);
    }

    void apply(const Rule &source, Rule &runtime) const
    {
        if (!ignored.isEmpty())
            conditions(source.condition, source.moreChecks, runtime.condition, runtime.moreChecks);
    }

private:
    QSet<QString> ignored;

    bool insensitive(const QString &text) const
    {
        QStringList names;
        expandVariables(text, {}, &names);
        return std::any_of(names.cbegin(), names.cend(), [this](const QString &name) { return ignored.contains(name); });
    }

    void conditions(const Condition &first, const std::vector<Check> &more,
                    Condition &target, std::vector<Check> &others) const
    {
        if (insensitive(first.expected))
            target.caseSensitive = false;
        for (size_t i = 0; i < more.size(); ++i)
            if (ignored.contains(more[i].variable) || insensitive(more[i].condition.expected))
                others[i].condition.caseSensitive = false;
    }

    void steps(const std::vector<Step> &source, std::vector<Step> &runtime) const
    {
        for (size_t i = 0; i < source.size(); ++i) {
            const Step &from = source[i];
            Step &to = runtime[i];
            conditions(from.condition, from.moreChecks, to.condition, to.moreChecks);
            if (ignored.contains(from.variable))
                to.condition.caseSensitive = false;
            to.fileCaseSensitive = !insensitive(from.file);
            steps(from.thenSteps, to.thenSteps);
            steps(from.elseSteps, to.elseSteps);
            steps(from.repeatSteps, to.repeatSteps);
        }
    }
};

void collectStructuralInSteps(const std::vector<Step> &steps, QSet<QString> &names)
{
    auto record = [&names](const QString &text) {
        if (!hasVariable(text))
            return;
        QStringList found;
        expandVariables(text, {}, &found);
        for (const QString &name : std::as_const(found))
            names.insert(name);
    };
    for (const Step &step : steps) {
        if (step.type == Step::Type::Call)
            record(step.flow);
        if (step.type == Step::Type::Send && !step.command.isEmpty())
            record(step.command);
        if (step.type == Step::Type::Goto || (step.type == Step::Type::Wait && !step.gotoTarget.isEmpty()))
            record(step.gotoTarget);
        if (step.type == Step::Type::Wait || step.type == Step::Type::If || step.type == Step::Type::Repeat) {
            for (const Check &check : step.checks()) {
                record(check.extract.keyword);
                record(check.extract.delimiter);
                record(check.extract.pattern);
                record(check.extract.path);
                record(check.extract.channel);
            }
        }
        collectStructuralInSteps(step.thenSteps, names);
        collectStructuralInSteps(step.elseSteps, names);
        collectStructuralInSteps(step.repeatSteps, names);
    }
}

QSet<QString> structuralVariableNames(const QList<Flow> &flows)
{
    QSet<QString> names;
    for (const Flow &flow : flows) {
        collectStructuralInSteps(flow.steps, names);
        collectStructuralInSteps(flow.cleanup, names);
    }
    return names;
}

} // namespace

AutomationStore::AutomationStore(QObject *parent)
    : QObject(parent)
{
}

const Flow *AutomationStore::findFlow(const QString &id) const
{
    for (const Flow &flow : m_flows) {
        if (flow.id == id)
            return &flow;
    }
    return nullptr;
}

void AutomationStore::updateKeptValue(const QString &name, const QString &value)
{
    if (!isKept(name) || m_variables.value(name) == value)
        return;
    m_variables.insert(name, value);
    emit keptValueChanged(name, value);
    if (m_loadTimeNames.contains(name))
        refreshRuntimeValues();
}

void AutomationStore::updateLoadTimeNames()
{
    // 拿空变量表代入一遍，「没定义」的就是写到的全部名字
    QSet<QString> globalDefer;
    for (const Flow &flow : std::as_const(m_flows))
        for (const QString &name : stepVariableNames(flow))
            globalDefer.insert(name);
    const QSet<QString> structural = structuralVariableNames(m_flows);
    for (const QString &kept : std::as_const(m_keptVariables))
        if (!structural.contains(kept))
            globalDefer.insert(kept);
    QStringList referenced;
    for (const Rule &rule : std::as_const(m_rules))
        expandVariables(rule.toJson(), {}, &referenced);
    m_loadTimeNames = QSet<QString>(referenced.cbegin(), referenced.cend());
    for (const Flow &flow : std::as_const(m_flows)) {
        QSet<QString> flowDefer = globalDefer;
        for (const QString &name : flow.paramNames()) flowDefer.insert(name);
        for (const QString &name : flow.localNames()) flowDefer.insert(name);
        QStringList inFlow;
        expandVariables(flow.toJson(false), {}, &inFlow);
        for (const QString &name : std::as_const(inFlow))
            if (!flowDefer.contains(name))
                m_loadTimeNames.insert(name);
    }
}

void AutomationStore::refreshRuntimeValues()
{
    QString error;
    QStringList globalDefer;
    for (const Flow &flow : std::as_const(m_flows)) {
        for (const QString &name : stepVariableNames(flow))
            if (!globalDefer.contains(name)) globalDefer.append(name);
    }
    const QSet<QString> structural = structuralVariableNames(m_flows);
    for (const QString &kept : std::as_const(m_keptVariables))
        if (!structural.contains(kept) && !globalDefer.contains(kept))
            globalDefer.append(kept);
    const VariableMatching matching(m_variableInputs);
    QList<Flow> flows;
    for (const Flow &flow : std::as_const(m_flows)) {
        QStringList deferNames = globalDefer;
        for (const QString &name : flow.paramNames())
            if (!deferNames.contains(name)) deferNames.append(name);
        for (const QString &name : flow.localNames())
            if (!deferNames.contains(name)) deferNames.append(name);
        Variables loadTime = m_variables;
        for (const QString &name : std::as_const(deferNames)) loadTime.remove(name);
        QStringList missing;
        const QJsonObject expanded = expandVariables(flow.toJson(false), loadTime, &missing).toObject();
        for (const QString &name : std::as_const(deferNames))
            missing.removeAll(name);  // 运行中的变量、参数、局部变量和共享变量留到运行时再换
        Flow runtime;
        if (!missing.isEmpty() || !Flow::fromJson(expanded, runtime, &error))
            return;
        matching.apply(flow, runtime);
        flows.append(runtime);
    }
    QList<Rule> rules;
    for (const Rule &rule : std::as_const(m_rules)) {
        QStringList missing;
        Rule runtime;
        if (!Rule::fromJson(expandVariables(rule.toJson(), m_variables, &missing).toObject(), runtime, &error)
            || !missing.isEmpty()) return;
        matching.apply(rule, runtime);
        rules.append(runtime);
    }
    m_runtimeFlows = flows;
    m_runtimeRules = rules;
    emit runtimeValuesChanged();
}

bool AutomationStore::share(const QString &name)
{
    if (!m_variables.contains(name))
        return false;
    if (m_keptVariables.contains(name))
        return true;
    m_keptVariables.insert(name);
    emit runtimeValuesChanged();  // 主窗口把保留的变量交给执行引擎
    emit changed();               // 存进配置
    return true;
}

bool AutomationStore::setSharedValue(const QString &name, const QString &value)
{
    if (!isKept(name))
        return false;
    if (m_variables.value(name) == value) return true;
    // 跟流程改静态变量一样只发 keptValueChanged：拖滑条时每一下都会到这里，
    // 发 changed 会让侧边栏「自动化」整个重建
    updateKeptValue(name, value);
    return true;
}

namespace {
QPointer<const FileStore> g_choiceFiles;
}

void registerFileChoiceApis()
{
    registerChoiceApi({"ctx.files.folders()", "列出所有文件夹", "", "字符串数组",
                       "return ctx.files.folders();", "文件区目录路径",
                       "() => read().slice()", {}, [] {
        return QJsonArray::fromStringList(choiceSourceValues("fileFolders"));
    }});
    registerChoiceApi({"ctx.files.list()", "获取文件列表", "[folder]", "对象数组",
                       "return ctx.files.list().map(f => f.name);", "返回文件的 id、name、folder 和 tags。省略目录时获取全部文件。",
                       "folder => folder === undefined ? read().slice() : read().filter(f => f.folder === folder)", {}, [] {
        QJsonArray files;
        if (g_choiceFiles) {
            for (int i = 0; i < g_choiceFiles->count(); ++i) {
                const auto &entry = g_choiceFiles->at(i);
                files.append(QJsonObject{{"id", entry.id}, {"name", entry.name}, {"folder", entry.folder},
                                         {"tags", QJsonArray::fromStringList(entry.tags)}});
            }
        }
        return files;
    }});
    registerChoiceApi({"ctx.files.tags()", "获取文件标签", "[folder]", "字符串数组",
                       "return ctx.files.tags();", "返回指定目录下不重复的文件标签。省略目录时获取全部标签。",
                       R"JS(folder => {
                           const seen = new Set();
                           return ctx.files.list(folder).flatMap(f => f.tags).filter(tag => {
                               if (seen.has(tag)) return false;
                               seen.add(tag);
                               return true;
                           });
                       })JS", {}, {}});
    registerChoiceApi({"ctx.files.findByTag(\"75EF\")", "按标签查找文件", "tag[, folder]", "对象数组",
                       "return ctx.files.findByTag(\"75EF\").map(f => f.name);",
                       "按标签查找文件，可传入目录路径",
                       "(tag, folder) => ctx.files.list(folder).filter(f => f.tags.indexOf(tag) >= 0)", {}, {}});
    registerChoiceApi({"ctx.files.extensions()", "获取文件扩展名", "[folder]", "字符串数组",
                       "return ctx.files.extensions();", "返回去重的小写扩展名（含点号）。省略目录时查询全部文件。",
                       R"JS(folder => {
                           const seen = new Set();
                           const result = [];
                           ctx.files.list(folder).forEach(f => {
                               const dot = f.name.lastIndexOf('.');
                               if (dot <= 0 || dot === f.name.length - 1) return;
                               const ext = f.name.slice(dot).toLowerCase();
                               if (!seen.has(ext)) result.push(ext);
                               seen.add(ext);
                           });
                           return result;
                       })JS", {}, {}});
    registerChoiceApi({"ctx.files.folderInfo(ctx.var(\"CRC_FOLDER\"))", "获取目录信息", "path", "对象或空值",
                       "return ctx.files.folders().filter(p => ctx.files.folderInfo(p).type === 'online');",
                       "目录属性和来源，找不到时返回 null",
                       "path => Object.prototype.hasOwnProperty.call(read(), path) ? read()[path] : null", {}, [] {
        QJsonObject info;
        if (g_choiceFiles) {
            for (const auto &path : g_choiceFiles->folders()) {
                QString type = QStringLiteral("normal");
                if (g_choiceFiles->isOnlineFolder(path))
                    type = QStringLiteral("online");
                else if (g_choiceFiles->isLinkedFolder(path))
                    type = QStringLiteral("linked");
                info.insert(path, QJsonObject{{"name", FileStore::folderName(path)}, {"path", path},
                                              {"parent", FileStore::folderParent(path)}, {"type", type}});
            }
        }
        return info;
    }});
}

void setChoiceSourceFiles(const FileStore *files)
{
    g_choiceFiles = files;
}

QStringList choiceSourceValues(const QString &source, bool *known)
{
    QStringList values;
    bool ok = true;
    if (source == QLatin1String("checksumModels")) {
        for (const Checksum::CrcPreset &preset : Checksum::presets())
            values.append(preset.name);
    } else if (source == QLatin1String("fileFolders")) {
        if (g_choiceFiles) {
            for (const QString &folder : g_choiceFiles->folders())
                if (!folder.isEmpty()) values.append(folder);
        }
    } else {
        ok = false;
    }
    if (known)
        *known = ok;
    return values;
}

QString choiceSourceCodeName(const QString &source)
{
    if (source == QLatin1String("checksumModels"))
        return QStringLiteral("checksum_models");
    if (source == QLatin1String("fileFolders"))
        return QStringLiteral("file_folders");
    return source;
}

QString choiceSourceFromCodeName(const QString &codeName)
{
    if (codeName == QLatin1String("checksum_models"))
        return QStringLiteral("checksumModels");
    if (codeName == QLatin1String("file_folders"))
        return QStringLiteral("fileFolders");
    return QString();
}

VariableInput resolveVariableChoices(VariableInput input, const Variables &variables)
{
    if (!input.choicesFrom.isEmpty())
        input.choices = choiceSourceValues(input.choicesFrom);
    if (input.choicesScript.isEmpty())
        return input;

    QJSEngine engine;
    QJSValue values = engine.evaluate(QStringLiteral("Object.create(null)"));
    for (auto it = variables.cbegin(); it != variables.cend(); ++it)
        values.setProperty(it.key(), it.value());
    const QJSValue dependencies = engine.newArray();
    const auto ctx = choiceContext(engine, values, dependencies);
    if (ctx.isError() || !ctx.isObject()) {
        input.choiceError = ctx.toString();
        return input;
    }

    ScriptWatchdog watchdog;
    const bool ok = watchdog.execute(&engine, [&] {
        QJSValue function = engine.evaluate(QStringLiteral("(function(ctx) { 'use strict'; ") + input.choicesScript
                                               + QStringLiteral("\n})"));
        if (function.isError()) {
            input.choiceError = scriptErrorText(function);
            return;
        }
        const QJSValue result = function.call({ctx});
        if (result.isError()) {
            input.choiceError = scriptErrorText(result);
            return;
        }
        if (!result.isArray()) {
            input.choiceError = QObject::tr("候选值表达式必须返回数组");
            return;
        }
        constexpr quint32 maxChoices = 2000;
        const quint32 length = result.property(QStringLiteral("length")).toUInt();
        if (length > maxChoices) {
            input.choiceError = QObject::tr("候选值最多 %1 项").arg(maxChoices);
            return;
        }
        const auto scalar = [](const QJSValue &value) {
            return value.isString() || value.isNumber() || value.isBool() ? value.toString() : QString();
        };
        QSet<QString> seen;
        for (quint32 i = 0; i < length; ++i) {
            const QJSValue entry = result.property(i);
            const QString value = scalar(entry.isObject() ? entry.property(QStringLiteral("value")) : entry);
            const QString label = entry.isObject() ? scalar(entry.property(QStringLiteral("label"))) : QString();
            if (value.isEmpty()) {
                input.choiceError = QObject::tr("第 %1 项需要非空的候选值").arg(i + 1);
                return;
            }
            if (seen.contains(value))
                continue;
            seen.insert(value);
            input.choices.append(value);
            if (!label.isEmpty())
                input.choiceLabels.insert(value, label);
        }
        const quint32 count = dependencies.property(QStringLiteral("length")).toUInt();
        QSet<QString> names;
        for (quint32 i = 0; i < count; ++i) {
            const QString name = dependencies.property(i).toString();
            if (variables.contains(name) && !names.contains(name)) {
                names.insert(name);
                input.choiceDependencies.append(name);
            }
        }
    }, input.choiceError);
    if (!ok) {
        input.choices.clear();
        input.choiceLabels.clear();
    }
    return input;
}

VariableInput AutomationStore::variableInput(const QString &name, const Variables &overrides) const
{
    const VariableInput input = m_variableInputs.value(name);
    if (input.choicesScript.isEmpty() || overrides.isEmpty())
        return resolveVariableChoices(input, m_variables);
    Variables values = m_variables;
    for (auto it = overrides.cbegin(); it != overrides.cend(); ++it)
        values.insert(it.key(), it.value());
    return resolveVariableChoices(input, values);
}

QStringList VariableInput::readSettings(const QJsonObject &object, VariableInput &input)
{
    QStringList problems;
    input = {};
    if (object.contains("caseSensitive") && !object.value("caseSensitive").isBool())
        problems.append(QObject::tr("caseSensitive 必须是布尔值"));
    input.caseSensitive = object.value("caseSensitive").toBool(true);
    input.ask = object.value("ask").toBool();
    input.label = object.value("label").toString().trimmed();
    input.choicesScript = object.value("choicesScript").toString().trimmed();
    input.allowCustom = object.value("allowCustom").toBool();
    if (object.contains("choicesScript")) {
        if (input.choicesScript.isEmpty())
            problems.append(QObject::tr("choicesScript 应为非空的 JavaScript"));
        if (object.contains("choices") || object.contains("choicesFrom") || object.contains("min") || object.contains("max"))
            problems.append(QObject::tr("choicesScript 不能与其他候选值来源或数字范围一起使用"));
    }
    for (const QJsonValue &choice : object.value("choices").toArray()) {
        const QString text = choice.isDouble() ? QString::number(choice.toDouble(), 'g', 15) : choice.toString();
        if (!text.isEmpty() && !input.choices.contains(text))
            input.choices.append(text);
    }
    if (object.contains("choicesFrom")) {
        input.choicesFrom = object.value("choicesFrom").toString();
        if (object.contains("choices"))
            problems.append(QObject::tr("choices 和 choicesFrom 只能写一种"));
        if (input.choicesFrom != QLatin1String("checksumModels") && input.choicesFrom != QLatin1String("fileFolders"))
            problems.append(QObject::tr("choicesFrom 只能是 checksumModels(全部校验模型)或 fileFolders(文件区的文件夹)"));
    }
    for (const char *key : {"min", "max"}) {
        if (!object.contains(QLatin1String(key)))
            continue;
        if (!object.value(QLatin1String(key)).isDouble())
            problems.append(QObject::tr("%1 应为数字").arg(QLatin1String(key)));
        else
            (QLatin1String(key) == QLatin1String("min") ? input.min : input.max) = object.value(QLatin1String(key)).toDouble();
    }
    if (input.min && input.max && *input.min > *input.max)
        problems.append(QObject::tr("min 比 max 还大"));
    if (!input.choices.isEmpty() && (input.min || input.max))
        problems.append(QObject::tr("choices 和 min / max 只能写一种"));
    return problems;
}

QJsonObject VariableInput::settingsJson() const
{
    QJsonObject object;
    if (!caseSensitive)
        object.insert("caseSensitive", false);
    if (ask)
        object.insert("ask", true);
    if (!label.isEmpty())
        object.insert("label", label);
    if (!choicesScript.isEmpty())
        object.insert("choicesScript", choicesScript);
    else if (!choicesFrom.isEmpty())
        object.insert("choicesFrom", choicesFrom);
    else if (!choices.isEmpty())
        object.insert("choices", QJsonArray::fromStringList(choices));
    if (min)
        object.insert("min", *min);
    if (max)
        object.insert("max", *max);
    if (allowCustom)
        object.insert("allowCustom", true);
    return object;
}

QString VariableInput::check(const QString &value) const
{
    if (!allowCustom && !choiceError.isEmpty())
        return choiceError;
    if (!allowCustom && !choices.contains(value)) {
        if (choices.isEmpty() && !choicesScript.isEmpty())
            return QObject::tr("当前没有可选值");
        if (!choices.isEmpty())
            return QObject::tr("「%1」不在可选的值里(%2)").arg(value, choices.mid(0, 8).join(QStringLiteral("、")));
    }
    if (min || max) {
        bool ok = false;
        const double number = value.trimmed().toDouble(&ok);
        if (!ok)
            return QObject::tr("「%1」不是数字").arg(value);
        if (min && number < *min)
            return QObject::tr("%1 比最小值 %2 还小").arg(value).arg(*min);
        if (max && number > *max)
            return QObject::tr("%1 比最大值 %2 还大").arg(value).arg(*max);
    }
    return {};
}

QStringList AutomationStore::withChoiceDependencies(QStringList names) const
{
    for (qsizetype i = 0; i < names.size(); ++i) {
        if (m_variableInputs.value(names.at(i)).choicesScript.isEmpty())
            continue;
        for (const QString &dependency : variableInput(names.at(i)).choiceDependencies) {
            if (!names.contains(dependency))
                names.append(dependency);
        }
    }
    return names;
}

QStringList AutomationStore::askVariables(const QString &flowId) const
{
    if (const Flow *flow = findFlow(flowId); flow && flow->runInputs)
        return flow->runInputs->keys();
    // 流程和它调用的子流程(一层层往下找，调用过的不重复看)里写到的 ${名字}
    QStringList referenced;
    QSet<QString> visited;
    QStringList pending{flowId};
    while (!pending.isEmpty()) {
        const QString id = pending.takeFirst();
        if (visited.contains(id))
            continue;
        visited.insert(id);
        const Flow *flow = findFlow(id);
        if (!flow)
            continue;
        const QJsonObject json = flow->toJson(false);
        QStringList flowRefs;
        expandVariables(json, {}, &flowRefs);
        const QStringList flowParams = flow->paramNames();
        const QStringList flowLocals = flow->localNames();
        for (const QString &ref : std::as_const(flowRefs)) {
            if (!flowParams.contains(ref) && !flowLocals.contains(ref) && !referenced.contains(ref))
                referenced.append(ref);
        }
        // 子流程：步骤里 "type": "call" 的 "flow"
        std::function<void(const QJsonArray &)> collect = [&](const QJsonArray &steps) {
            for (const QJsonValue &value : steps) {
                const QJsonObject step = value.toObject();
                if (step.value("type").toString() == QLatin1String("call"))
                    pending.append(step.value("flow").toString());
                for (const char *key : {"then", "else", "steps"})
                    collect(step.value(QLatin1String(key)).toArray());
            }
        };
        collect(json.value("steps").toArray());
        collect(json.value("cleanup").toArray());
    }
    QStringList asked;
    for (const QString &name : withChoiceDependencies(referenced))
        if (m_variableInputs.value(name).ask && m_variables.contains(name)) asked.append(name);
    std::sort(asked.begin(), asked.end());
    return asked;
}

QMap<QString, VariableInput> AutomationStore::inputsForFlow(const QString &flowId) const
{
    if (const Flow *flow = findFlow(flowId); flow && flow->runInputs)
        return *flow->runInputs;
    QMap<QString, VariableInput> inputs;
    for (const QString &name : askVariables(flowId))
        inputs.insert(name, m_variableInputs.value(name));
    return inputs;
}

VariableInput AutomationStore::flowVariableInput(const QString &flowId, const QString &name, const Variables &overrides) const
{
    const Flow *flow = findFlow(flowId);
    if (!flow || !flow->runInputs)
        return variableInput(name, overrides);
    Variables values = m_variables;
    for (auto it = overrides.cbegin(); it != overrides.cend(); ++it)
        values.insert(it.key(), it.value());
    return resolveVariableChoices(flow->runInputs->value(name), values);
}

bool AutomationStore::setVariableValues(const Variables &values, QString *error, const QString &flowId)
{
    for (auto it = values.cbegin(); it != values.cend(); ++it) {
        if (!m_variables.contains(it.key())) {
            if (error) *error = tr("变量「%1」不存在").arg(it.key());
            return false;
        }
        const VariableInput input = flowVariableInput(flowId, it.key(), values);
        const QString why = input.check(it.value());
        if (!why.isEmpty()) {
            if (error) *error = tr("%1：%2").arg(input.label.isEmpty() ? it.key() : input.label, why);
            return false;
        }
    }
    bool changedAny = false;
    for (auto it = values.cbegin(); it != values.cend(); ++it) {
        if (m_variables.value(it.key()) == it.value())
            continue;
        m_variables.insert(it.key(), it.value());
        changedAny = true;
        if (isKept(it.key()))
            emit keptValueChanged(it.key(), it.value());
    }
    if (!changedAny)
        return true;
    refreshRuntimeValues();  // 发 runtimeValuesChanged：规则引擎、执行引擎换成新值
    emit changed();          // 存进配置：下次问的时候默认填这次的
    return true;
}

void AutomationStore::setOnConnect(const QString &flowId, int delayMs)
{
    const QString flow = findFlow(flowId) ? flowId : QString();  // 不存在的流程当成不自动运行
    delayMs = qBound(0, delayMs, 600000);
    if (flow == m_onConnectFlow && delayMs == m_onConnectDelayMs)
        return;
    m_onConnectFlow = flow;
    m_onConnectDelayMs = delayMs;
    emit changed();
}

void AutomationStore::setManualSend(ManualSend mode)
{
    if (mode == m_manualSend)
        return;
    m_manualSend = mode;
    emit changed();
}

void AutomationStore::setRuleEnabled(const QString &ruleId, bool enabled)
{
    for (Rule &rule : m_runtimeRules) {
        if (rule.id == ruleId)
            rule.enabled = enabled;
    }
    for (Rule &rule : m_rules) {
        if (rule.id == ruleId && rule.enabled != enabled) {
            rule.enabled = enabled;
            emit rulesChanged();
            emit changed();
            return;
        }
    }
}

bool AutomationStore::load(const QJsonObject &json, const CommandStore *commands, QStringList *errors,
                           QStringList *warnings)
{
    QStringList problems;
    QString error;

    ManualSend manualSend = ManualSend::Ask;
    const QString mode = json.value("manualSend").toString(QStringLiteral("ask"));
    if (mode == QLatin1String("allow"))
        manualSend = ManualSend::Allow;
    else if (mode != QLatin1String("ask"))
        problems.append(tr("manualSend 只能是 ask(发送前确认)或 allow(直接发送)"));

    const QJsonObject onConnect = json.value("onConnect").toObject();
    const QString onConnectFlow = onConnect.value("flow").toString().trimmed();
    const int onConnectDelayMs = onConnect.value("delayMs").toInt(0);
    if (onConnectDelayMs < 0 || onConnectDelayMs > 600000)
        problems.append(tr("连接后自动运行的延时 onConnect.delayMs 要在 0 ~ 600000 毫秒之间"));

    // 变量可以直接写值 "0x1234"，也可以写成 {"value": "0x1234", "fileBy": "tag"}(拿来找文件时只按标签找)
    Variables variables;
    QMap<QString, FileStore::Match> variableFileBy;
    QSet<QString> keptVariables;
    QMap<QString, VariableInput> variableInputs;
    const QJsonObject variablesJson = json.value("variables").toObject();
    for (auto it = variablesJson.begin(); it != variablesJson.end(); ++it) {
        if (!isValidVariableName(it.key())) {
            problems.append(tr("变量名「%1」只能用字母、数字、下划线，不能以数字开头").arg(it.key()));
        } else if (it.value().isObject()) {
            const QJsonObject object = it.value().toObject();
            FileStore::Match by = FileStore::Match::Any;
            if (!object.value("value").isString() && !object.value("value").isDouble())
                problems.append(tr("变量「%1」缺少 value(变量的值)").arg(it.key()));
            else if (!FileStore::matchFromKey(object.value("fileBy").toString(), &by))
                problems.append(tr("变量「%1」的 fileBy 只能是 name(按名字找文件)或 tag(按标签找文件)").arg(it.key()));
            else {
                const QJsonValue value = object.value("value");
                variables.insert(it.key(), value.isDouble() ? QString::number(value.toDouble(), 'g', 15) : value.toString());
                if (by != FileStore::Match::Any)
                    variableFileBy.insert(it.key(), by);
                // 静态变量："static": true(刚加这个功能时写的是 "keep": true，也认)
                if (object.value("static").toBool(false) || object.value("keep").toBool(false))
                    keptVariables.insert(it.key());
                // 怎么填：运行前问、可选值、数字范围
                VariableInput input;
                const auto inputProblems = VariableInput::readSettings(object, input);
                for (const QString &problem : inputProblems)
                    problems.append(tr("变量「%1」：%2").arg(it.key(), problem));
                // 全局当前值可能是另一个流程留下的。输入规则只在运行前询问时校验。
                if (!input.isDefault())
                    variableInputs.insert(it.key(), input);
            }
        } else if (it.value().isString())
            variables.insert(it.key(), it.value().toString());
        else if (it.value().isDouble())  // 写成数字也行
            variables.insert(it.key(), QString::number(it.value().toDouble(), 'g', 15));
        else
            problems.append(tr("变量「%1」的值应为文本或数字").arg(it.key()));
    }

    QList<Flow> flows;
    for (const QJsonValue &value : json.value("flows").toArray()) {
        QJsonObject object = value.toObject();
        if (!variableFileBy.isEmpty()) {  // 老配置：变量上的 fileBy 挪到传输步骤上
            for (const char *key : {"steps", "cleanup"}) {
                if (!object.contains(QLatin1String(key)))
                    continue;
                QJsonArray steps = object.value(QLatin1String(key)).toArray();
                applyFileBy(steps, variableFileBy);
                object.insert(QLatin1String(key), steps);
            }
        }
        Flow flow;
        if (Flow::fromJson(object, flow, &error)) {
            if (flow.runInputs) {
                for (auto it = flow.runInputs->constBegin(); it != flow.runInputs->constEnd(); ++it) {
                    if (!variables.contains(it.key()))
                        problems.append(tr("流程「%1」的运行参数「%2」没有对应的全局变量").arg(flow.id, it.key()));
                }
            }
            flows.append(flow);
        } else {
            problems.append(error);
        }
    }

    QList<Rule> rules;
    QSet<QString> ruleIds;
    for (const QJsonValue &value : json.value("rules").toArray()) {
        Rule rule;
        if (!Rule::fromJson(value.toObject(), rule, &error)) {
            problems.append(error);
            continue;
        }
        if (ruleIds.contains(rule.id))
            problems.append(tr("有两条规则的编号都是「%1」").arg(rule.id));
        ruleIds.insert(rule.id);
        rules.append(rule);
    }

    // 换上变量的值再读一遍，得到运行用的那份。
    // 先转回 JSON 换字符串，再用同一个 fromJson 读：数字、正则这些检查不用再写一份
    // set、saveAs 改的变量(运行中的变量)读配置时不换：留着 ${名字}，运行到那一步再换成当时的值。
    // 它们在全局变量里有同名的，全局的值就是每次运行开始时的初值
    QStringList globalDefer;
    for (const Flow &flow : std::as_const(flows)) {
        for (const QString &name : stepVariableNames(flow)) {
            if (!globalDefer.contains(name))
                globalDefer.append(name);
        }
    }
    const QSet<QString> structuralVars = structuralVariableNames(flows);
    for (const QString &kept : std::as_const(keptVariables)) {
        if (!structuralVars.contains(kept) && !globalDefer.contains(kept))
            globalDefer.append(kept);
    }

    const VariableMatching matching(variableInputs);
    QList<Flow> runtimeFlows;
    for (const Flow &flow : std::as_const(flows)) {
        QStringList deferNames = globalDefer;
        for (const QString &name : flow.paramNames()) {
            if (!deferNames.contains(name))
                deferNames.append(name);
        }
        for (const QString &name : flow.localNames()) {
            if (!deferNames.contains(name))
                deferNames.append(name);
        }
        Variables loadTime = variables;
        for (const QString &name : std::as_const(deferNames))
            loadTime.remove(name);
        QStringList missing;
        const QJsonObject expanded = expandVariables(flow.toJson(false), loadTime, &missing).toObject();
        for (const QString &name : std::as_const(deferNames))
            missing.removeAll(name);  // 运行中的变量、参数、局部变量和共享变量留到运行时
        Flow runtime;
        if (!missing.isEmpty())
            problems.append(tr("流程「%1」用到的变量 %2 没有定义").arg(flow.id, missing.join(QStringLiteral("、"))));
        else if (!Flow::fromJson(expanded, runtime, &error))
            problems.append(tr("代入变量后，%1").arg(error));
        else {
            matching.apply(flow, runtime);
            runtimeFlows.append(runtime);
        }
    }
    QList<Rule> runtimeRules;
    for (const Rule &rule : std::as_const(rules)) {
        QStringList missing;
        const QJsonObject expanded = expandVariables(rule.toJson(), variables, &missing).toObject();
        Rule runtime;
        if (!missing.isEmpty())
            problems.append(tr("规则「%1」用到的变量 %2 没有定义").arg(rule.name, missing.join(QStringLiteral("、"))));
        else if (!Rule::fromJson(expanded, runtime, &error))
            problems.append(tr("代入变量后，规则「%1」：%2").arg(rule.name, error));
        else {
            matching.apply(rule, runtime);
            runtimeRules.append(runtime);
        }
    }

    // 结构上的问题(编号重复、调用不存在的流程、循环调用)挡着不让用；
    // 指令台里找不到的指令只提醒：指令可能待会儿才加。
    // 查的是换过变量的那份：调用的流程、发的指令也可以写成变量
    const QStringList structural = validateFlows(runtimeFlows, nullptr);
    problems += structural;
    if (warnings) {
        warnings->clear();
        for (const QString &item : validateFlows(runtimeFlows, commands)) {
            if (!structural.contains(item))
                warnings->append(item);
        }
    }
    // 按原样读进来的流程查：流程只是代入变量后出错的话上面已经报过了，这里不再连带报「不存在」(会误导人)
    for (const Rule &rule : std::as_const(runtimeRules)) {
        const bool exists = std::any_of(flows.cbegin(), flows.cend(), [&](const Flow &f) { return f.id == rule.startFlow; });
        if (!exists)
            problems.append(tr("规则「%1」要启动的流程「%2」不存在").arg(rule.name, rule.startFlow));
    }

    if (!onConnectFlow.isEmpty()
        && std::none_of(flows.cbegin(), flows.cend(), [&](const Flow &f) { return f.id == onConnectFlow; }))
        problems.append(tr("连接后自动运行的流程「%1」不存在").arg(onConnectFlow));

    if (!problems.isEmpty()) {
        if (errors)
            *errors = problems;
        return false;
    }

    m_rules = rules;
    m_flows = flows;
    m_variables = variables;
    m_keptVariables = keptVariables;
    m_variableInputs = variableInputs;
    m_runtimeRules = runtimeRules;
    m_runtimeFlows = runtimeFlows;
    m_manualSend = manualSend;
    m_onConnectFlow = onConnectFlow;
    m_onConnectDelayMs = onConnectDelayMs;
    m_unparsed = QJsonObject();
    updateLoadTimeNames();
    emit rulesChanged();
    emit flowsChanged();
    emit changed();
    return true;
}

QJsonObject AutomationStore::toJson() const
{
    const QString mode = m_manualSend == ManualSend::Allow ? QStringLiteral("allow") : QStringLiteral("ask");
    if (!m_unparsed.isEmpty()) {
        QJsonObject json = m_unparsed;  // 读不进来的那份原样写回去，只更新手动发送的设置
        json.insert("manualSend", mode);
        return json;
    }

    QJsonArray rules;
    for (const Rule &rule : m_rules)
        rules.append(rule.toJson());
    QJsonArray flows;
    for (const Flow &flow : m_flows)
        flows.append(flow.toJson());
    QJsonObject json{{"manualSend", mode}, {"rules", rules}, {"flows", flows}};
    if (!m_onConnectFlow.isEmpty()) {
        QJsonObject onConnect{{"flow", m_onConnectFlow}};
        if (m_onConnectDelayMs > 0)
            onConnect.insert("delayMs", m_onConnectDelayMs);
        json.insert("onConnect", onConnect);
    }
    if (!m_variables.isEmpty()) {
        QJsonObject variables;
        for (auto it = m_variables.cbegin(); it != m_variables.cend(); ++it) {
            const VariableInput input = m_variableInputs.value(it.key());
            if (!isKept(it.key()) && input.isDefault()) {
                variables.insert(it.key(), it.value());  // 只有值：照以前的简单写法
                continue;
            }
            QJsonObject object = input.settingsJson();
            object.insert("value", it.value());
            if (isKept(it.key()))
                object.insert("static", true);
            variables.insert(it.key(), object);
        }
        json.insert("variables", variables);
    }
    return json;
}

QList<VariableDecl> AutomationStore::declarationsFor(const Flow &flow) const
{
    QStringList refs;
    expandVariables(flow.toJson(false), {}, &refs);
    if (flow.runInputs) {
        for (auto it = flow.runInputs->constBegin(); it != flow.runInputs->constEnd(); ++it) {
            refs.append(it.key());
            if (!it.value().choicesScript.isEmpty())
                refs.append(resolveVariableChoices(it.value(), m_variables).choiceDependencies);
        }
        refs.removeDuplicates();
    } else {
        refs = withChoiceDependencies(refs);
    }
    QList<VariableDecl> decls;
    for (const QString &name : std::as_const(refs)) {
        if (!m_variables.contains(name) || flow.paramNames().contains(name) || flow.localNames().contains(name))
            continue;
        const VariableInput input = m_variableInputs.value(name);
        decls.append({name, m_variables.value(name), input.ask, input.label, input.choices, input.choicesFrom,
                      input.choicesScript, input.allowCustom, input.caseSensitive});
    }
    return decls;
}

void AutomationStore::mergeDeclarations(QJsonObject &config, const QList<VariableDecl> &decls, DeclarationMerge mode)
{
    if (decls.isEmpty())
        return;
    QJsonObject variables = config.value("variables").toObject();
    for (const VariableDecl &decl : decls) {
        const QJsonValue old = variables.value(decl.name);
        QJsonObject object = old.isObject() ? old.toObject() : QJsonObject();
        object.insert("value", decl.value);
        if (mode == DeclarationMerge::All) {
            if (decl.ask) object.insert("ask", true); else object.remove("ask");
            if (!decl.label.isEmpty()) object.insert("label", decl.label); else object.remove("label");
        }
        if (mode != DeclarationMerge::ValuesOnly) {
            if (decl.caseSensitive)
                object.remove("caseSensitive");
            else
                object.insert("caseSensitive", false);
            object.remove("choices");
            object.remove("choicesFrom");
            object.remove("choicesScript");
            object.remove("allowCustom");
            if (!decl.choicesScript.isEmpty()) {
                object.insert("choicesScript", decl.choicesScript);
                object.remove("min");
                object.remove("max");
            } else if (!decl.choicesFrom.isEmpty()) {
                object.insert("choicesFrom", decl.choicesFrom);
            } else if (!decl.choices.isEmpty()) {
                object.insert("choices", QJsonArray::fromStringList(decl.choices));
            }
            if (decl.allowCustom)
                object.insert("allowCustom", true);
        }
        variables.insert(decl.name, mode != DeclarationMerge::All && object.size() == 1 ? QJsonValue(decl.value) : QJsonValue(object));
    }
    config.insert("variables", variables);
}

QStringList AutomationStore::restore(const QJsonObject &json, const CommandStore *commands)
{
    QStringList errors;
    if (load(json, commands, &errors))
        return {};

    // 读不进来：现在什么规则、流程都不用，但那份配置留着，保存时原样写回去
    m_rules.clear();
    m_flows.clear();
    m_variables.clear();
    m_keptVariables.clear();
    m_variableInputs.clear();
    m_runtimeRules.clear();
    m_runtimeFlows.clear();
    m_manualSend = json.value("manualSend").toString() == QLatin1String("allow") ? ManualSend::Allow : ManualSend::Ask;
    m_onConnectFlow.clear();
    m_onConnectDelayMs = 0;
    m_unparsed = json;
    emit rulesChanged();
    emit flowsChanged();
    emit changed();
    return errors;
}

QJsonObject AutomationStore::example()
{
    // 测试数据收到命令会回「收到命令：xxx」，所以这份示例不接板子也能跑通。
    // 测试数据回的话跟着界面语言翻译，示例里等的文字也用同一条翻译拼出来，换了语言照样对得上
    auto text = [](const char *source) { return QCoreApplication::translate("AutomationStore", source); };
    const QString reply = QCoreApplication::translate("SimulatedSource", "收到命令：%1\r\n").trimmed();
    QString keyword = reply.left(reply.indexOf(QStringLiteral("%1")));
    while (!keyword.isEmpty() && (keyword.back().isSpace() || keyword.back() == u':' || keyword.back() == u'：'))
        keyword.chop(1);
    // 「已运行 %1 秒」按 %1 拆开，两边按原文转义，中间换成取数字
    const QStringList around = QCoreApplication::translate("SimulatedSource", "测试数据：已运行 %1 秒\r\n")
                                   .trimmed().split(QStringLiteral("%1"));
    QStringList escaped;
    for (const QString &part : around)
        escaped << QRegularExpression::escape(part);
    const QString elapsed = escaped.join(QStringLiteral("(\\d+)"));
    const QHash<QString, QString> values = {
        {QStringLiteral("@PING_REPLY@"), reply.arg(QStringLiteral("PING"))},
        {QStringLiteral("@KEYWORD@"), keyword},
        {QStringLiteral("@ELAPSED@"), elapsed},
        {QStringLiteral("@PING_NAME@"), text(QT_TRANSLATE_NOOP("AutomationStore", "握手测试"))},
        {QStringLiteral("@WAIT_REPLY@"), text(QT_TRANSLATE_NOOP("AutomationStore", "等待回复"))},
        {QStringLiteral("@REPLIED@"), text(QT_TRANSLATE_NOOP("AutomationStore", "设备有回应"))},
        {QStringLiteral("@MAIN_NAME@"), text(QT_TRANSLATE_NOOP("AutomationStore", "示例主流程"))},
        {QStringLiteral("@PING_FIRST@"), text(QT_TRANSLATE_NOOP("AutomationStore", "先做握手测试"))},
        {QStringLiteral("@WAIT_VERSION@"), text(QT_TRANSLATE_NOOP("AutomationStore", "等版本号"))},
        {QStringLiteral("@VERSION_OK@"), text(QT_TRANSLATE_NOOP("AutomationStore", "版本号对得上"))},
        {QStringLiteral("@VERSION_BAD@"), text(QT_TRANSLATE_NOOP("AutomationStore", "版本号不对"))},
        {QStringLiteral("@ALL_DONE@"), text(QT_TRANSLATE_NOOP("AutomationStore", "全部完成"))},
        {QStringLiteral("@RULE_NAME@"), text(QT_TRANSLATE_NOOP("AutomationStore", "测试数据运行到第 5 秒时跑一次握手测试"))},
    };
    static const char kExample[] = R"json({
  "manualSend": "ask",
  "flows": [
    {
      "id": "PingTest",
      "name": "@PING_NAME@",
      "steps": [
        {"type": "send", "data": "PING"},
        {"type": "wait", "id": "@WAIT_REPLY@", "match": "@PING_REPLY@", "timeoutMs": 1000, "retries": 2, "resend": true},
        {"type": "log", "message": "@REPLIED@"}
      ]
    },
    {
      "id": "Main",
      "name": "@MAIN_NAME@",
      "steps": [
        {"type": "log", "message": "@PING_FIRST@"},
        {"type": "call", "flow": "PingTest"},
        {"type": "send", "data": "VERSION"},
        {"type": "wait", "id": "@WAIT_VERSION@", "extract": {"mode": "after_keyword", "keyword": "@KEYWORD@"},
         "condition": {"op": "exists"}, "timeoutMs": 1000},
        {"type": "if", "extract": {"mode": "after_keyword", "keyword": "@KEYWORD@"},
         "condition": {"op": "==", "expected": "VERSION"},
         "then": [{"type": "log", "message": "@VERSION_OK@"}],
         "else": [{"type": "return", "result": "fail", "message": "@VERSION_BAD@"}]},
        {"type": "log", "message": "@ALL_DONE@"}
      ]
    }
  ],
  "rules": [
    {
      "id": "AfterFiveSeconds",
      "name": "@RULE_NAME@",
      "enabled": false,
      "extract": {"mode": "regex", "pattern": "@ELAPSED@"},
      "condition": {"op": ">=", "expected": 5},
      "trigger": {"mode": "once"},
      "startFlow": "PingTest"
    }
  ]
})json";
    // 先按 JSON 解析，再把占位的字符串换掉(译文里有引号、反斜杠也不会弄坏 JSON)
    std::function<QJsonValue(const QJsonValue &)> fill = [&](const QJsonValue &value) -> QJsonValue {
        if (value.isString())
            return values.value(value.toString(), value.toString());
        if (value.isArray()) {
            QJsonArray array;
            for (const QJsonValue &item : value.toArray())
                array.append(fill(item));
            return array;
        }
        if (value.isObject()) {
            QJsonObject object = value.toObject();
            for (auto it = object.begin(); it != object.end(); ++it)
                it.value() = fill(it.value());
            return object;
        }
        return value;
    };
    return fill(QJsonDocument::fromJson(kExample).object()).toObject();
}

} // namespace Automation
