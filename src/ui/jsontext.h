#pragma once

#include <QJsonParseError>
#include <QJsonValue>
#include <QString>

// 「编辑 JSON」、方案导入导出用的几个 JSON 文本小工具(自动化面板的几个文件共用)
// 把 JSON 解析出错的位置换成"第几行第几列"
QString jsonErrorText(const QString &text, const QJsonParseError &error);
// 去掉整行以 // 开头的注释行(换成空行，行号还对得上)
QString stripCommentLines(const QString &text);
// 排版 JSON 给人改：编号、名字、类型这几个放最前面，其余照字母顺序
QString prettyJson(const QJsonValue &value, int indent = 0);
