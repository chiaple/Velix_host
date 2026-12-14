#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

// 用户自己保存的页面模板(工作台「将当前页面保存为模板…」)：一个模板一个 JSON 文件，
// 写法跟程序自带的示例页面(assets/templates/*.json)一样：{"name", "description", "tiles": [...]}。
// 放在数据文件夹的 page-templates/ 下，支持随配置导出和导入
namespace PageTemplateStore {

QString defaultDir();

// 按名称排好；每个对象另加 "file"(文件的完整路径，删除时用)
QList<QJsonObject> list(const QString &dir = defaultDir());

// 存一个模板。已有同名模板就覆盖它的文件；名称为空、没有控件、写不进去时返回 false 并说明原因
bool save(const QJsonObject &pageTemplate, QString *error = nullptr, const QString &dir = defaultDir());

// 有没有叫这个名字的模板(不分大小写)
bool contains(const QString &name, const QString &dir = defaultDir());

bool remove(const QString &file);

// 导出 / 导入配置用：toJson 去掉本机文件路径 "file"；importJson 按名称合入(同名更新，其他模板保留)
QJsonArray toJson(const QString &dir = defaultDir());
int importJson(const QJsonArray &templates, QStringList *errors = nullptr, const QString &dir = defaultDir());

}  // namespace PageTemplateStore
