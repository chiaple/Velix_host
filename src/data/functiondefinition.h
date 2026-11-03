#pragma once

#include <QColor>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>

// function 模块的数据定义：一个脚本对应多个输出通道。
// 先只做数据和 JSON 往返，下一歩再接 FunctionManager / QJSEngine。
struct FunctionOutput
{
    QString key;   // 脚本返回对象的键，比如 "Ialpha"
    QString name;  // 显示名，比如 "Iα"
    QString unit;
    QColor color;
};

struct FunctionDefinition
{
    QString id;
    QString name;
    QString code;
    QList<FunctionOutput> outputs;
    bool enabled = true;
    int sampleRate = 1000;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &object, FunctionDefinition *out, QString *error = nullptr);

    // 旧的单输出虚拟通道定义 -> 一个 function + 一个输出
    static FunctionDefinition fromLegacyVirtualChannel(const QJsonObject &legacy);
    static QJsonArray migrateLegacyVirtualChannels(const QJsonArray &legacy);
};
