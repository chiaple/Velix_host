#include "ui/shortcuts.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QSettings>

namespace Shortcuts {

namespace {
constexpr char kSettingsKey[] = "shortcuts2";
constexpr char kOldSettingsKey[] = "shortcuts";  // 以前「只记不生效」那一版：[{name, key}]

QString tr(const char *text)
{
    return QCoreApplication::translate("Shortcuts", text);
}
} // namespace

QList<Action> actions()
{
    return {
        {QStringLiteral("commandPalette"), tr("命令面板"), QKeySequence(QStringLiteral("Ctrl+Shift+P"))},
        {QStringLiteral("tileCatalog"), tr("打开控件库"), QKeySequence(QStringLiteral("Ctrl+Shift+G"))},
        {QStringLiteral("connect"), tr("连接 / 断开"), QKeySequence(QStringLiteral("Ctrl+Shift+K"))},
        {QStringLiteral("pause"), tr("暂停 / 继续"), QKeySequence(QStringLiteral("Ctrl+Shift+Space"))},
        {QStringLiteral("clear"), tr("清空数据"), QKeySequence(QStringLiteral("Ctrl+Shift+L"))},
        {QStringLiteral("cursors"), tr("测量游标 A / B"), QKeySequence(QStringLiteral("Ctrl+Shift+M"))},
        {QStringLiteral("record"), tr("开始 / 停止录制"), QKeySequence(QStringLiteral("Ctrl+Shift+R"))},
        {QStringLiteral("recordMarker"), tr("添加录制事件标记"), QKeySequence(QStringLiteral("Ctrl+Shift+B"))},
        {QStringLiteral("exportCsv"), tr("导出 CSV"), QKeySequence(QStringLiteral("Ctrl+Shift+E"))},
        {QStringLiteral("fullScreen"), tr("全屏显示当前页面 / 退出全屏"), QKeySequence(QStringLiteral("Ctrl+Shift+F"))},
        {QStringLiteral("settings"), tr("打开设置"), QKeySequence(QStringLiteral("Ctrl+,"))},
        {QStringLiteral("checkUpdates"), tr("检查更新"), QKeySequence()},
    };
}

QHash<QString, QKeySequence> load()
{
    QSettings settings;
    QHash<QString, QKeySequence> keys;
    for (const Action &action : actions())
        keys.insert(action.id, action.defaultKey);
    const QString catalogId = QStringLiteral("tileCatalog");
    const auto skipConflictingCatalogDefault = [&] {
        if (keys.keys(keys.value(catalogId)).size() > 1)
            keys.insert(catalogId, QKeySequence());
    };

    if (settings.contains(QString::fromLatin1(kSettingsKey))) {
        const QJsonObject saved = settings.value(QString::fromLatin1(kSettingsKey)).toJsonObject();
        for (auto it = saved.constBegin(); it != saved.constEnd(); ++it) {
            if (keys.contains(it.key()))
                keys.insert(it.key(), QKeySequence(it.value().toString(), QKeySequence::PortableText));
        }
        // 加命令面板之前存的设置：Ctrl+Shift+P 原来是「暂停 / 继续」的默认键，现在让给命令面板(跟 VS Code 一致)。
        // 用户没动过暂停键就改成新默认；别的功能被用户特意设成 Ctrl+Shift+P 的，命令面板先不占这个键
        if (!saved.contains(QStringLiteral("commandPalette"))) {
            const QKeySequence oldPause(QStringLiteral("Ctrl+Shift+P"));
            if (keys.value(QStringLiteral("pause")) == oldPause)
                keys.insert(QStringLiteral("pause"), QKeySequence(QStringLiteral("Ctrl+Shift+Space")));
            for (auto it = keys.cbegin(); it != keys.cend(); ++it) {
                if (it.key() != QLatin1String("commandPalette") && it.value() == oldPause) {
                    keys.insert(QStringLiteral("commandPalette"), QKeySequence());
                    break;
                }
            }
        }
        if (!saved.contains(catalogId))
            skipConflictingCatalogDefault();
        return keys;
    }
    // 老版本按名字存的：名字对得上的功能沿用当时填的按键(那时没填的保持默认)
    const QJsonArray old = settings.value(QString::fromLatin1(kOldSettingsKey)).toJsonArray();
    for (const QJsonValue &value : old) {
        const QJsonObject object = value.toObject();
        const QString key = object.value(QStringLiteral("key")).toString();
        if (key.isEmpty())
            continue;
        for (const Action &action : actions()) {
            if (action.title == object.value(QStringLiteral("name")).toString())
                keys.insert(action.id, QKeySequence(key, QKeySequence::PortableText));
        }
    }
    skipConflictingCatalogDefault();
    return keys;
}

void save(const QHash<QString, QKeySequence> &keys)
{
    QJsonObject object;
    for (auto it = keys.cbegin(); it != keys.cend(); ++it)
        object.insert(it.key(), it.value().toString(QKeySequence::PortableText));
    QSettings().setValue(QString::fromLatin1(kSettingsKey), object);
    emit notifier()->changed();
}

Notifier *notifier()
{
    static Notifier instance;
    return &instance;
}

} // namespace Shortcuts
