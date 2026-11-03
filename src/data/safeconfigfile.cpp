#include "data/safeconfigfile.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QObject>
#include <QSaveFile>

namespace {
bool readObject(const QString &path, QJsonObject &object, QByteArray *bytes, QString &error,
                bool *ioFailure = nullptr)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (ioFailure)
            *ioFailure = true;
        error = file.errorString();
        return false;
    }
    const QByteArray data = file.readAll();
    if (ioFailure)
        *ioFailure = file.error() != QFile::NoError;
    QJsonParseError parse;
    const auto document = QJsonDocument::fromJson(data, &parse);
    if (file.error() != QFile::NoError || !document.isObject() || document.object().isEmpty()) {
        error = file.error() != QFile::NoError ? file.errorString()
            : parse.error != QJsonParseError::NoError ? parse.errorString()
            : QObject::tr("配置不是有效的 JSON 对象");
        return false;
    }
    object = document.object();
    if (bytes)
        *bytes = data;
    return true;
}

bool replace(const QString &path, const QByteArray &data, QString *error)
{
    QSaveFile file(path); // 默认禁止退回直接覆盖，写失败时原文件仍然完整。
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        if (error)
            *error = QObject::tr("无法保存 %1：%2").arg(path, file.errorString());
        return false;
    }
    return true;
}
}

bool SafeConfigFile::write(const QString &path, const QJsonObject &object, QString *error, bool keepBackup)
{
    if (error)
        error->clear();
    if (object.isEmpty()) {
        if (error)
            *error = QObject::tr("不能用空配置覆盖现有文件");
        return false;
    }
    QJsonObject old;
    QByteArray bytes;
    QString readError;
    bool ioFailure = false;
    // 损坏的主文件不能覆盖仍然完好的备份。
    if (keepBackup && QFile::exists(path)) {
        const bool valid = readObject(path, old, &bytes, readError, &ioFailure);
        if (ioFailure) {
            if (error)
                *error = QObject::tr("无法读取原配置，已取消覆盖 %1：%2").arg(path, readError);
            return false;
        }
        if (valid && old != object && !replace(path + QStringLiteral(".bak"), bytes, error))
            return false;
    }
    return replace(path, QJsonDocument(object).toJson(), error);
}

QJsonObject SafeConfigFile::read(const QString &path, QString *warning)
{
    if (warning)
        warning->clear();
    QJsonObject object;
    QString error;
    if (readObject(path, object, nullptr, error))
        return object;
    QString backupError;
    if (readObject(path + QStringLiteral(".bak"), object, nullptr, backupError)) {
        if (warning)
            *warning = QObject::tr("主配置无法读取（%1），已恢复上一份有效备份：%2.bak").arg(error, path);
        return object;
    }
    if (warning && (QFile::exists(path) || QFile::exists(path + QStringLiteral(".bak"))))
        *warning = QObject::tr("配置和备份均无法读取，将使用默认布局：%1；%2").arg(error, backupError);
    return {};
}
