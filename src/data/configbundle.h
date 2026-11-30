#pragma once

#include <QJsonObject>
#include <QList>
#include <QString>

// 导出 / 导入配置用的文件：一个 JSON 文件里分几部分(外观、工作台、指令、流程、文件区、串口和命令行)，
// 导出时勾了哪几部分就只写哪几部分，导入时只能选文件里有的部分。
//
// 文件长这样：
//   {
//     "velixConfig": 1,
//     "exportedAt": "2026-10-25T10:00:00",
//     "parts": {
//       "appearance": {...}, "workspace": {...}, "commands": [...],
//       "flows": {"current": "方案 id", "list": [{"id", "name", "automation"}]},
//       "files": {"files": [...]},   这台电脑的文件区(所有方案共用)；以前的版本是 {"list": [{"id", "name", "files"}]}
//       "protocols": [ {...自定义协议定义...} ],
//       "connection": {...}
//     }
//   }
//
// 这里只管 JSON 的拼和拆，不碰界面，放在 velixcore 里，单元测试不开窗口也能跑
namespace ConfigBundle {

enum class Part { Appearance, Workspace, Commands, Flows, Files, Protocols, Connection };

inline constexpr int kVersion = 1;

QList<Part> allParts();
QString key(Part part);    // 存进文件里的名字："appearance"……
QString label(Part part);  // 给人看的："外观(颜色、白天 / 夜间、背景图)"……

// 从读进来的文件里取出各部分；不是导出的配置文件(没有 velixConfig)返回空的，并把原因写进 error
QJsonObject parts(const QJsonObject &file, QString *error);
// 把各部分包成文件
QJsonObject makeFile(const QJsonObject &parts);

// 方案(ProfileStore::save 写出来的 {"current", "list": [{id, name, automation}]})里的流程部分
QJsonObject flowsPart(const QJsonObject &profiles);
// 文件区(FileStore::toJson)包成文件里的那部分；反过来取出文件区(以前按方案分开的合成一份)
QJsonObject filesPart(const QJsonArray &files);
QJsonArray filesFromPart(const QJsonObject &part);

// 导入时把文件里的流程合进现有的方案：
//   - 按方案 id 对上的：换成文件里的流程，名字用文件里的
//   - 现在没有的方案：加进来
//   - 文件里没有的现有方案：保留，不删
//   - 当前方案换成文件里的当前方案
// 文件区不在这里合：它是所有方案共用的一份，见 filesFromPart、FileStore::mergeJson
QJsonObject mergeProfiles(const QJsonObject &current, const QJsonObject &flows);

} // namespace ConfigBundle
