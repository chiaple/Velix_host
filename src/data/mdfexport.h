#pragma once

#include <QList>
#include <QString>

#include <functional>

#include "data/csvexport.h"

class ChannelStore;
class QIODevice;

// 导出成 ASAM MDF 4.10(.mf4)：汽车、电机行业的测量数据格式，CANape、INCA、asammdf、MATLAB 都能直接打开。
// 一个数据组：第一路是时间(主通道，秒，double)，后面每个通道一路 float，名字、单位照通道列表写。
// 这一帧没值的是 NaN。跟 CSV 一样从「导出数据」里选范围和通道，保存时选 .mf4
namespace MdfExport {

// timeOfFrame：第几帧是第几秒(工作台的 Δt / 时间戳通道)；没给就用帧号当秒数
bool write(const ChannelStore &store, const QList<int> &channels, CsvExport::Range range, QIODevice *out,
           QString *error = nullptr, const std::function<double(qint64)> &timeOfFrame = {});

} // namespace MdfExport
