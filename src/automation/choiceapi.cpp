#include "automation/choiceapi.h"
#include "automation/automationstore.h"

#include <QJSEngine>
#include <QJsonArray>
#include <QSerialPortInfo>
#include <QSysInfo>

namespace Automation {
namespace {

QList<ChoiceApi> &registry()
{
    static QList<ChoiceApi> entries{
        {"ctx.var(\"CRC_FOLDER\")", "读取变量", "name[, defaultValue]", "变量值或默认值",
         "return ctx.files.tags(ctx.var(\"CRC_FOLDER\"));",
         "读取变量，第二个参数是变量不存在时的默认值", R"JS((name, fallback = '') => {
            name = String(name);
            deps.push(name);
            return Object.prototype.hasOwnProperty.call(values, name) ? values[name] : fallback;
         })JS", {}, {}},
        {"ctx.vars()", "获取全部变量", "", "对象",
         "return Object.keys(ctx.vars());", "全部变量的名称和值", R"JS(() => {
            const result = Object.create(null);
            for (const name of Object.keys(values))
                result[name] = ctx.var(name);
            return result;
         })JS", {}, {}},
        {"ctx.checksumModels()", "列出校验模型", "", "字符串数组",
         "return ctx.checksumModels();", "全部校验模型", "() => read().slice()", {},
         [] { return QJsonArray::fromStringList(choiceSourceValues("checksumModels")); }},
        {"ctx.serial.ports()", "列出可用串口", "", "对象数组",
         "return ctx.serial.ports().map(p => p.name);", "可用串口的名称和描述", "() => read()", {},
         [] {
             QJsonArray ports;
             for (const auto &port : QSerialPortInfo::availablePorts())
                 ports.append(QJsonObject{{"name", port.portName()}, {"description", port.description()}});
             return ports;
         }},
        {"ctx.time.now()", "获取时间戳", "", "数字",
         "return [ctx.time.now()];", "当前 Unix 时间戳（毫秒）", "() => Date.now()", {}, {}},
        {"ctx.system.platform()", "获取系统平台", "", "字符串",
         "return [ctx.system.platform()];", "操作系统内核名称", "() => read()", {},
         [] { return QSysInfo::kernelType(); }},
    };
    return entries;
}

// 每次求值只按需读取一次，脚本只能拿到 JSON 数据。
class ChoiceReader final : public QObject
{
    Q_OBJECT
public:
    explicit ChoiceReader(QJSEngine &engine) : QObject(&engine), m_engine(engine), m_entries(choiceApis()) {}
    Q_INVOKABLE QJSValue read(int index)
    {
        if (index < 0 || index >= m_entries.size())
            return QJSValue::UndefinedValue;
        const auto &entry = m_entries.at(index);
        if (!entry.snapshot)
            return QJSValue::UndefinedValue;
        if (!m_cache.contains(index))
            m_cache.insert(index, m_engine.toScriptValue(entry.snapshot()));
        return m_cache.value(index);
    }
    QJSEngine &m_engine;
    const QList<ChoiceApi> m_entries;
    QHash<int, QJSValue> m_cache;
};
} // namespace

void registerChoiceApi(ChoiceApi api)
{
    if (api.owner && api.snapshot) {
        api.snapshot = [owner = api.owner, read = std::move(api.snapshot)] {
            return owner ? read() : QJsonValue();
        };
    }
    auto &entries = registry();
    const auto key = api.call.section('(', 0, 0);
    for (auto &entry : entries) {
        if (entry.call.section('(', 0, 0) == key) {
            entry = std::move(api);
            return;
        }
    }
    entries.append(std::move(api));
}

void registerFileChoiceApis();

QList<ChoiceApi> choiceApis()
{
    static const bool initialized = [] { registerFileChoiceApis(); return true; }();
    Q_UNUSED(initialized);
    return registry();
}

QJSValue choiceContext(QJSEngine &engine, const QJSValue &values, const QJSValue &dependencies)
{
    auto *reader = new ChoiceReader(engine);
    QString source = QStringLiteral(R"JS(
        (function(values, deps, bridge) {
            if (!Array.prototype.flatMap) {
                Object.defineProperty(Array.prototype, 'flatMap', {
                    value: function(fn, receiver) {
                        const result = [];
                        this.forEach((item, i, array) => {
                            const part = fn.call(receiver, item, i, array);
                            if (Array.isArray(part))
                                part.forEach(value => result.push(value));
                            else
                                result.push(part);
                        });
                        return result;
                    }
                });
            }
            const ctx = Object.create(null);
    )JS");
    for (int i = 0; i < reader->m_entries.size(); ++i) {
        const auto &api = reader->m_entries.at(i);
        const QString path = api.call.section('(', 0, 0);
        const QString group = path.section('.', 0, -2);
        if (group != "ctx")
            source += QStringLiteral("%1 = %1 || Object.create(null);\n").arg(group);
        source += QStringLiteral("%1 = (read => (%2))(() => bridge.read(%3));\n").arg(path, api.function).arg(i);
    }
    source += QStringLiteral(R"JS(
            for (const key of Object.keys(ctx))
                Object.freeze(ctx[key]);
            return Object.freeze(ctx);
        })
    )JS");
    return engine.evaluate(source).call({values, dependencies, engine.newQObject(reader)});
}
} // namespace Automation

#include "choiceapi.moc"
