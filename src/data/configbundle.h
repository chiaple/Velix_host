#pragma once

#include <QJsonObject>
#include <QList>
#include <QString>

// v2 将工作台和连接内的独立设置拆开，旧版文件在读取时迁移。
namespace ConfigBundle {

enum class Part { Appearance, Workspace, PageTemplates, Channels, ChannelSend, Functions, Commands, Flows, Protocols,
                  Connection, Console, FileArea, Assistant, Preferences };

inline constexpr int kVersion = 2;

QJsonObject splitLayout(QJsonObject layout);
QJsonObject combineLayout(const QJsonObject &parts);
QJsonObject withoutSecrets(QJsonObject parts);
QJsonObject restorePanelPasswords(QJsonObject panels, const QJsonObject &local);

QList<Part> allParts();
QString key(Part part);    // 存进文件里的名字："appearance"……
QString label(Part part);  // 给人看的："外观(颜色、白天 / 夜间、背景图)"……

// 从读进来的文件里取出各部分；不是导出的配置文件(没有 velixConfig)返回空的，并把原因写进 error
QJsonObject parts(const QJsonObject &file, QString *error);
// 把各部分包成文件
QJsonObject makeFile(const QJsonObject &parts);

// 方案(ProfileStore::save 写出来的 {"current", "list": [{id, name, automation}]})里的流程部分
QJsonObject flowsPart(const QJsonObject &profiles);

// 导入时把文件里的流程合进现有的方案：
//   - 按方案 id 对上的：换成文件里的流程，名字用文件里的
//   - 现在没有的方案：加进来
//   - 文件里没有的现有方案：保留，不删
//   - 当前方案换成文件里的当前方案
QJsonObject mergeProfiles(const QJsonObject &current, const QJsonObject &flows);

} // namespace ConfigBundle
