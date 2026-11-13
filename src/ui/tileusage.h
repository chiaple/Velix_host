#pragma once
#include <QStringList>
// 只记录用户主动添加控件的次数，不把恢复布局、模板中的控件算进去。
namespace TileUsage {
QStringList quickTypes(const QStringList &knownTypes, int limit = 5);
void record(const QString &type);
}
