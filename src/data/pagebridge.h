#pragma once

#include <QJsonObject>
#include <QJsonValue>
#include <QString>

class ChannelStore;

// 扩展页面(侧边栏面板)和扩展宿主共用的小工具：页面里的相对路径检查、通道区间查询
namespace PageBridge {

// 页面里引用的文件路径：只能是扩展文件夹里的相对路径(不能是绝对路径、不能有 ..)
bool isValidRelativePath(const QString &relPath);

// 取一个通道一段区间的采样；点数超过 targetPoints 时按区间取最小 / 最大值降采样
QJsonObject queryChannelRange(const ChannelStore *store, const QJsonValue &nameOrIndex, qint64 fromFrame = -1,
                              qint64 count = 5000, int targetPoints = 1000);

} // namespace PageBridge
