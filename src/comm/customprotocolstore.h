#pragma once

#include <QJsonArray>
#include <QList>
#include <QObject>
#include <QString>

#include "comm/customprotocol.h"

// 用户保存的所有自定义协议（Issue #6）。
// 现在存在 QSettings 里（键 "customProtocols"，值是 JSON 数组）；以后导出 .velix 配置时再挂到一个分块上。
// 这里只管定义本身，解析、界面都不管：
//   - 修改后发 changed 信号，主窗口据此刷新「协议」下拉框；
//   - 名字必须唯一，保存前每个定义都要通过 CustomProtocolDefinition::validate。
class CustomProtocolStore : public QObject
{
    Q_OBJECT

public:
    explicit CustomProtocolStore(QObject *parent = nullptr);

    int count() const { return int(m_definitions.size()); }
    const CustomProtocolDefinition &at(int index) const { return m_definitions.at(index); }
    QList<CustomProtocolDefinition> definitions() const { return m_definitions; }
    const CustomProtocolDefinition *find(const QString &name) const;
    QStringList names() const;

    // 换一整套定义。任何一个不合法、或者名字重复，就不改、返回 false
    bool setDefinitions(const QList<CustomProtocolDefinition> &definitions, QString *error = nullptr);

    // JSON 数组 ↔ 定义列表；读写 .velix / 设置文件时用
    bool fromJson(const QJsonArray &array, QString *error = nullptr);
    QJsonArray toJson() const;

    // 从 QSettings 读 / 写。程序启动时调 load()，用户改完定义调 save()
    bool load(QString *error = nullptr);
    void save() const;

    // 扩展提供的协议(#9)：只在内存里，不保存、不导出，用户不能在「自定义协议」窗口里改。
    // 「协议」下拉框里的键是 extension:<id>
    struct Provided
    {
        QString id;  // acme.frame
        QString extensionName;
        CustomProtocolDefinition definition;
    };
    void setProvided(const QList<Provided> &provided);
    const QList<Provided> &provided() const { return m_provided; }
    const CustomProtocolDefinition *findProvided(const QString &id) const;

signals:
    void changed();

private:
    QList<CustomProtocolDefinition> m_definitions;
    QList<Provided> m_provided;
};
