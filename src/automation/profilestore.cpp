#include "automation/profilestore.h"

#include "automation/automationstore.h"
#include "data/filestore.h"

namespace Automation {

namespace {

bool migrateStepsWaitTimeout(QJsonArray &steps, const QString &stepId, const QString &expectedText,
                             int fromTimeoutMs, int toTimeoutMs)
{
    bool changed = false;
    for (int i = 0; i < steps.size(); ++i) {
        QJsonObject step = steps.at(i).toObject();
        bool stepChanged = false;
        if (step.value(QStringLiteral("type")).toString() == QLatin1String("wait")
            && step.value(QStringLiteral("id")).toString() == stepId
            && step.value(QStringLiteral("timeoutMs")).toInt(-1) == fromTimeoutMs) {
            const QString expected = step.contains(QStringLiteral("condition"))
                ? step.value(QStringLiteral("condition")).toObject().value(QStringLiteral("expected")).toString()
                : step.value(QStringLiteral("match")).toString();
            if (expectedText.isEmpty() || expected == expectedText) {
                step.insert(QStringLiteral("timeoutMs"), toTimeoutMs);
                stepChanged = true;
            }
        }
        for (const char *branch : {"then", "else", "steps", "cleanup"}) {
            const QString key = QString::fromLatin1(branch);
            if (!step.contains(key) || !step.value(key).isArray())
                continue;
            QJsonArray nested = step.value(key).toArray();
            if (migrateStepsWaitTimeout(nested, stepId, expectedText, fromTimeoutMs, toTimeoutMs)) {
                step.insert(key, nested);
                stepChanged = true;
            }
        }
        if (stepChanged) {
            steps[i] = step;
            changed = true;
        }
    }
    return changed;
}

bool migrateAutomationWaitTimeout(QJsonObject &automation, const QString &flowId, const QString &stepId,
                                  const QString &expectedText, int fromTimeoutMs, int toTimeoutMs)
{
    QJsonArray flows = automation.value(QStringLiteral("flows")).toArray();
    bool changed = false;
    for (int i = 0; i < flows.size(); ++i) {
        QJsonObject flow = flows.at(i).toObject();
        if (!flowId.isEmpty() && flow.value(QStringLiteral("id")).toString() != flowId)
            continue;
        bool flowChanged = false;
        for (const char *section : {"steps", "cleanup"}) {
            const QString key = QString::fromLatin1(section);
            if (!flow.contains(key) || !flow.value(key).isArray())
                continue;
            QJsonArray steps = flow.value(key).toArray();
            if (migrateStepsWaitTimeout(steps, stepId, expectedText, fromTimeoutMs, toTimeoutMs)) {
                flow.insert(key, steps);
                flowChanged = true;
            }
        }
        if (flowChanged) {
            flows[i] = flow;
            changed = true;
        }
    }
    if (changed)
        automation.insert(QStringLiteral("flows"), flows);
    return changed;
}

} // namespace

ProfileStore::ProfileStore(AutomationStore *automation, FileStore *files, const CommandStore *commands, QObject *parent)
    : QObject(parent)
    , m_automation(automation)
    , m_files(files)
    , m_commands(commands)
{
    m_profiles.append({newId(), tr("默认"), {}});  // 至少有一个方案
}

ProfileStore::Profile ProfileStore::snapshot(int index) const
{
    Profile profile = m_profiles.at(index);
    if (index == m_current)
        profile.automation = m_automation->toJson();
    return profile;
}

void ProfileStore::migrateAirchicoTargets(QJsonObject &layout)
{
    if (layout.value("airchicoTargetCaseMigrated").toBool())
        return;
    auto profiles = layout.value("profiles").toObject();
    auto list = profiles.value("list").toArray();
    for (qsizetype i = 0; i < list.size(); ++i) {
        auto profile = list.at(i).toObject();
        if (profile.value("name").toString().compare(QLatin1String("airchico"), Qt::CaseInsensitive) != 0)
            continue;
        auto automation = profile.value("automation").toObject();
        bool hasBootCheck = false;
        for (const auto &flow : automation.value("flows").toArray()) {
            if (flow.toObject().value("id").toString() == QLatin1String("BootCheck")) {
                hasBootCheck = true;
                break;
            }
        }
        if (!hasBootCheck)
            continue;
        auto variables = automation.value("variables").toObject();
        for (const auto &key : {QStringLiteral("EEPROM_TARGET"), QStringLiteral("FLASH_TARGET")}) {
            const QJsonValue raw = variables.value(key);
            auto settings = raw.toObject();
            if (raw.isString() || raw.isDouble())
                settings.insert("value", raw);
            if (!settings.contains("value") || settings.contains("caseSensitive"))
                continue;
            settings.insert("caseSensitive", false);
            variables.insert(key, settings);
        }
        automation.insert("variables", variables);
        profile.insert("automation", automation);
        list.replace(i, profile);
        profiles.insert("list", list);
        layout.insert("profiles", profiles);
        if (profile.value("id") == profiles.value("current"))
            layout.insert("automation", automation);
        break;
    }
}

QStringList ProfileStore::restore(const QJsonObject &layout)
{
    m_profiles.clear();
    m_current = 0;

    const QJsonObject saved = layout.value("profiles").toObject();
    const QString currentId = saved.value("current").toString();
    // 共用的文件区在前面，后面接老布局里各方案自己的(当前方案的排在前面：标签冲突时留它的)
    QList<QJsonArray> fileAreas{layout.value("files").toArray()};
    QList<QJsonArray> otherAreas;
    bool hasFiles = layout.contains("files");  // 一份文件区都没有(比如导入配置时只合了流程)：文件区不动
    for (const QJsonValue &value : saved.value("list").toArray()) {
        const QJsonObject json = value.toObject();
        hasFiles = hasFiles || json.contains("files");
        if (json.contains("files"))
            (json.value("id").toString() == currentId ? fileAreas : otherAreas).append(json.value("files").toArray());
    }
    fileAreas += otherAreas;
    for (const QJsonValue &value : saved.value("list").toArray()) {
        const QJsonObject json = value.toObject();
        Profile profile;
        profile.id = json.value("id").toString();
        profile.name = json.value("name").toString().trimmed();
        profile.automation = json.value("automation").toObject();
        if (profile.id.isEmpty() || idTaken(profile.id))  // 手改坏了：重新编号
            profile.id = newId();
        if (profile.name.isEmpty() || nameTaken(profile.name, -1))
            profile.name = uniqueName(profile.name.isEmpty() ? tr("方案") : profile.name);
        if (profile.id == currentId)
            m_current = int(m_profiles.size());
        m_profiles.append(profile);
    }
    if (m_profiles.isEmpty()) {
        // 老布局：只有一套流程和文件，就是「默认」方案
        m_profiles.append({newId(), tr("默认"), layout.value("automation").toObject()});
    }

    const Profile &current = m_profiles.at(m_current);
    if (hasFiles)
        m_files->loadJson(FileStore::mergeJson(fileAreas));
    const QStringList errors = m_automation->restore(current.automation, m_commands);
    emit changed();
    return errors;
}

void ProfileStore::save(QJsonObject *layout) const
{
    QJsonArray list;
    for (int i = 0; i < count(); ++i) {
        const Profile profile = snapshot(i);
        list.append(QJsonObject{{"id", profile.id}, {"name", profile.name}, {"automation", profile.automation}});
    }
    layout->insert("profiles", QJsonObject{{"current", m_profiles.at(m_current).id}, {"list", list}});
    layout->insert("automation", m_automation->toJson());
    layout->insert("files", m_files->toJson());
}

void ProfileStore::storeCurrent()
{
    m_profiles[m_current].automation = m_automation->toJson();
}

QStringList ProfileStore::switchTo(int index)
{
    if (index < 0 || index >= count() || index == m_current)
        return {};
    storeCurrent();
    m_current = index;
    // restore 而不是 load：读不进来也换过去，那份配置原样留着，不会因为切换一次就丢了
    const QStringList errors = m_automation->restore(m_profiles.at(index).automation, m_commands);
    emit changed();
    return errors;
}

int ProfileStore::create(const QString &name, QString *error)
{
    const QString checked = checkName(name, -1, error);
    if (checked.isEmpty())
        return -1;
    m_profiles.append({newId(), checked, {}});
    emit changed();
    return count() - 1;
}

bool ProfileStore::rename(int index, const QString &name, QString *error)
{
    if (index < 0 || index >= count())
        return false;
    const QString checked = checkName(name, index, error);
    if (checked.isEmpty())
        return false;
    m_profiles[index].name = checked;
    emit changed();
    return true;
}

bool ProfileStore::remove(int index, QString *error)
{
    if (index < 0 || index >= count())
        return false;
    if (count() == 1) {
        if (error)
            *error = tr("至少要留一个方案");
        return false;
    }
    if (index == m_current) {
        // 删的是正在用的：先换到旁边那个(后面没有就换前面的)，再删
        switchTo(index + 1 < count() ? index + 1 : index - 1);
    }
    m_profiles.removeAt(index);
    if (m_current > index)
        --m_current;
    emit changed();
    return true;
}

QJsonObject ProfileStore::exportProfile(int index) const
{
    const Profile profile = snapshot(index);
    return {{"velixProfile", kFormatVersion}, {"name", profile.name}, {"automation", profile.automation}};
}

int ProfileStore::importProfile(const QJsonObject &json, const QString &fallbackName, QStringList *errors)
{
    Profile profile;
    QString name;
    if (json.contains("velixProfile")) {
        if (json.value("velixProfile").toInt() > kFormatVersion) {
            if (errors)
                errors->append(tr("这个方案文件是新版本的程序导出的，先升级程序再导入"));
            return -1;
        }
        name = json.value("name").toString();
        profile.automation = json.value("automation").toObject();
    } else if (json.contains("flows") || json.contains("rules")) {
        profile.automation = json;  // 只有流程和规则的配置(「编辑 JSON」里那份)
    } else {
        if (errors)
            errors->append(tr("不是方案文件，也不是流程配置：里面没有 \"velixProfile\"，也没有 \"flows\" / \"rules\""));
        return -1;
    }

    // 先在临时的存储里读一遍，有错就不导入(跟「编辑 JSON」一样的检查)
    AutomationStore trial;
    QStringList problems;
    if (!trial.load(profile.automation, m_commands, &problems)) {
        if (errors)
            *errors += problems;
        return -1;
    }

    name = name.trimmed().isEmpty() ? fallbackName.trimmed() : name.trimmed();
    profile.name = uniqueName(name.isEmpty() ? tr("导入的方案") : name);
    profile.id = newId();
    m_profiles.append(profile);
    emit changed();
    return count() - 1;
}

int ProfileStore::migrateWaitTimeout(const QString &flowId, const QString &stepId, const QString &expectedText,
                                     int fromTimeoutMs, int toTimeoutMs)
{
    if (stepId.isEmpty() || fromTimeoutMs <= 0 || toTimeoutMs <= 0 || fromTimeoutMs == toTimeoutMs)
        return 0;
    int updated = 0;
    for (int i = 0; i < count(); ++i) {
        if (i == m_current && m_automation->hasUnparsed())
            continue;
        QJsonObject automation = snapshot(i).automation;
        if (!migrateAutomationWaitTimeout(automation, flowId, stepId, expectedText, fromTimeoutMs, toTimeoutMs))
            continue;
        if (i == m_current) {
            if (m_automation->load(automation, m_commands, nullptr)) {
                m_profiles[i].automation = m_automation->toJson();
                ++updated;
            }
        } else {
            AutomationStore trial;
            if (trial.load(automation, m_commands, nullptr)) {
                m_profiles[i].automation = automation;
                ++updated;
            }
        }
    }
    if (updated > 0)
        emit changed();
    return updated;
}

QString ProfileStore::checkName(const QString &name, int except, QString *error) const
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) {
        if (error)
            *error = tr("方案名字不能为空");
        return {};
    }
    if (nameTaken(trimmed, except)) {
        if (error)
            *error = tr("已经有叫「%1」的方案了").arg(trimmed);
        return {};
    }
    return trimmed;
}

bool ProfileStore::nameTaken(const QString &name, int except) const
{
    for (int i = 0; i < count(); ++i) {
        if (i != except && m_profiles.at(i).name == name)
            return true;
    }
    return false;
}

bool ProfileStore::idTaken(const QString &id) const
{
    for (const Profile &profile : m_profiles) {
        if (profile.id == id)
            return true;
    }
    return false;
}

// 重名时在后面加 (2)、(3)……
QString ProfileStore::uniqueName(const QString &base) const
{
    QString name = base;
    for (int n = 2; nameTaken(name, -1); ++n)
        name = QStringLiteral("%1 (%2)").arg(base).arg(n);
    return name;
}

// p1、p2……里没用过的
QString ProfileStore::newId() const
{
    for (int n = 1;; ++n) {
        const QString id = QStringLiteral("p%1").arg(n);
        if (!idTaken(id))
            return id;
    }
}

} // namespace Automation
