#pragma once

#include <QJsonObject>
#include <QString>

// 配置先写临时文件，完整落盘后才替换；备份失败时也不覆盖原文件。
namespace SafeConfigFile {
bool write(const QString &path, const QJsonObject &object, QString *error = nullptr,
           bool keepBackup = true);
// 主文件读不出来时尝试上一份有效的 .bak；warning 告诉界面是否发生了恢复。
QJsonObject read(const QString &path, QString *warning = nullptr);
}
