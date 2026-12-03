#include "comm/customprotocolstore.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QSettings>

namespace {

// QSettings 里存的名字。放在一个地方，读、写不会写错
constexpr char kSettingsKey[] = "customProtocols";

void setError(QString *error, const QString &message)
{
    if (error)
        *error = message;
}

} // namespace

CustomProtocolStore::CustomProtocolStore(QObject *parent)
    : QObject(parent)
{
}

const CustomProtocolDefinition *CustomProtocolStore::find(const QString &name) const
{
    const QString key = name.trimmed();
    for (const CustomProtocolDefinition &definition : m_definitions) {
        if (definition.name == key)
            return &definition;
    }
    return nullptr;
}

QStringList CustomProtocolStore::names() const
{
    QStringList result;
    result.reserve(m_definitions.size());
    for (const CustomProtocolDefinition &definition : m_definitions)
        result.append(definition.name);
    return result;
}

bool CustomProtocolStore::setDefinitions(const QList<CustomProtocolDefinition> &definitions, QString *error)
{
    QList<CustomProtocolDefinition> normalized = definitions;
    QSet<QString> names;
    for (int i = 0; i < normalized.size(); ++i) {
        CustomProtocolDefinition &definition = normalized[i];
        definition.name = definition.name.trimmed();

        QString validation;
        if (!definition.validate(&validation)) {
            setError(error, QCoreApplication::translate("CustomProtocol", "第 %1 个协议「%2」：%3")
                                .arg(i + 1)
                                .arg(definition.name.isEmpty() ? QCoreApplication::translate("CustomProtocol", "未命名") : definition.name,
                                     validation));
            return false;
        }
        if (names.contains(definition.name)) {
            setError(error, QCoreApplication::translate("CustomProtocol", "协议名重复：%1").arg(definition.name));
            return false;
        }
        names.insert(definition.name);
    }

    m_definitions = normalized;
    if (error)
        error->clear();
    emit changed();
    return true;
}

bool CustomProtocolStore::fromJson(const QJsonArray &array, QString *error)
{
    QList<CustomProtocolDefinition> definitions;
    definitions.reserve(array.size());

    for (int i = 0; i < array.size(); ++i) {
        if (!array.at(i).isObject()) {
            setError(error, QCoreApplication::translate("CustomProtocol", "第 %1 个协议不是 JSON 对象").arg(i + 1));
            return false;
        }
        QString parseError;
        const CustomProtocolDefinition definition =
            CustomProtocolDefinition::fromJson(array.at(i).toObject(), &parseError);
        if (!parseError.isEmpty()) {
            setError(error, QCoreApplication::translate("CustomProtocol", "第 %1 个协议：%2").arg(i + 1).arg(parseError));
            return false;
        }
        definitions.append(definition);
    }
    return setDefinitions(definitions, error);
}

QJsonArray CustomProtocolStore::toJson() const
{
    QJsonArray array;
    for (const CustomProtocolDefinition &definition : m_definitions)
        array.append(definition.toJson());
    return array;
}

bool CustomProtocolStore::load(QString *error)
{
    QSettings settings;
    const QByteArray data = settings.value(QLatin1String(kSettingsKey)).toByteArray();
    if (data.isEmpty()) {
        // 第一次运行 / 还没保存过：没有自定义协议，不是错误
        m_definitions.clear();
        if (error)
            error->clear();
        return true;
    }

    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(data, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isArray()) {
        setError(error, QCoreApplication::translate("CustomProtocol", "自定义协议设置读不出来：%1").arg(parseError.errorString()));
        return false;
    }
    return fromJson(document.array(), error);
}

void CustomProtocolStore::save() const
{
    QSettings settings;
    settings.setValue(QLatin1String(kSettingsKey),
                      QJsonDocument(toJson()).toJson(QJsonDocument::Compact));
}

void CustomProtocolStore::setProvided(const QList<Provided> &provided)
{
    m_provided = provided;
    emit changed();
}

const CustomProtocolDefinition *CustomProtocolStore::findProvided(const QString &id) const
{
    for (const Provided &item : m_provided) {
        if (item.id == id)
            return &item.definition;
    }
    return nullptr;
}
