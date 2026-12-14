#include "data/pagetemplatestore.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>

namespace PageTemplateStore {

QString defaultDir()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).filePath(QStringLiteral("page-templates"));
}

QList<QJsonObject> list(const QString &dir)
{
    QList<QJsonObject> result;
    const QDir folder(dir);
    const QStringList files = folder.entryList({QStringLiteral("*.json")}, QDir::Files);
    for (const QString &name : files) {
        QFile in(folder.filePath(name));
        if (!in.open(QIODevice::ReadOnly))
            continue;
        QJsonObject json = QJsonDocument::fromJson(in.readAll()).object();
        if (json.value(QStringLiteral("name")).toString().trimmed().isEmpty() || !json.value(QStringLiteral("tiles")).isArray())
            continue;
        json.insert(QStringLiteral("file"), folder.absoluteFilePath(name));
        result.append(json);
    }
    std::sort(result.begin(), result.end(), [](const QJsonObject &a, const QJsonObject &b) {
        return a.value(QStringLiteral("name")).toString().localeAwareCompare(b.value(QStringLiteral("name")).toString()) < 0;
    });
    return result;
}

static QString existingFile(const QString &name, const QString &dir)
{
    for (const QJsonObject &tpl : list(dir)) {
        if (tpl.value(QStringLiteral("name")).toString().trimmed().compare(name, Qt::CaseInsensitive) == 0)
            return tpl.value(QStringLiteral("file")).toString();
    }
    return {};
}

bool contains(const QString &name, const QString &dir)
{
    return !existingFile(name.trimmed(), dir).isEmpty();
}

// 文件名取自模板名称：去掉各系统不允许出现在文件名里的字符
static QString baseFileName(const QString &name)
{
    QString base;
    for (const QChar c : name) {
        if (c.unicode() < 0x20 || QStringLiteral("\\/:*?\"<>|").contains(c))
            base += QLatin1Char('_');
        else
            base += c;
    }
    base = base.trimmed().left(60);
    while (base.endsWith(QLatin1Char('.')))
        base.chop(1);
    return base.isEmpty() ? QStringLiteral("template") : base;
}

bool save(const QJsonObject &pageTemplate, QString *error, const QString &dir)
{
    const QString name = pageTemplate.value(QStringLiteral("name")).toString().trimmed();
    if (name.isEmpty()) {
        if (error) *error = QCoreApplication::translate("PageTemplateStore", "模板名称不能为空");
        return false;
    }
    if (pageTemplate.value(QStringLiteral("tiles")).toArray().isEmpty()) {
        if (error) *error = QCoreApplication::translate("PageTemplateStore", "当前页面没有控件");
        return false;
    }
    if (!QDir().mkpath(dir)) {
        if (error) *error = QCoreApplication::translate("PageTemplateStore", "无法创建文件夹：%1").arg(QDir::toNativeSeparators(dir));
        return false;
    }
    QString path = existingFile(name, dir);
    if (path.isEmpty()) {
        const QString base = baseFileName(name);
        path = QDir(dir).filePath(base + QStringLiteral(".json"));
        for (int i = 2; QFile::exists(path); ++i)
            path = QDir(dir).filePath(QStringLiteral("%1-%2.json").arg(base).arg(i));
    }
    QJsonObject json = pageTemplate;
    json.insert(QStringLiteral("name"), name);
    json.remove(QStringLiteral("file"));
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly) || out.write(QJsonDocument(json).toJson()) < 0 || !out.commit()) {
        if (error) *error = QCoreApplication::translate("PageTemplateStore", "无法写入文件：%1").arg(QDir::toNativeSeparators(path));
        return false;
    }
    return true;
}

bool remove(const QString &file)
{
    return QFile::remove(file);
}

QJsonArray toJson(const QString &dir)
{
    QJsonArray array;
    for (QJsonObject item : list(dir)) {
        item.remove(QStringLiteral("file"));
        array.append(item);
    }
    return array;
}

int importJson(const QJsonArray &templates, QStringList *errors, const QString &dir)
{
    int imported = 0;
    for (const QJsonValue &value : templates) {
        if (!value.isObject()) {
            if (errors)
                errors->append(QCoreApplication::translate("PageTemplateStore", "页面模板格式无效"));
            continue;
        }
        QString error;
        if (save(value.toObject(), &error, dir))
            ++imported;
        else if (errors && !error.isEmpty())
            errors->append(error);
    }
    return imported;
}

}  // namespace PageTemplateStore
