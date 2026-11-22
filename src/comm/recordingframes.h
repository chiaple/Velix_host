#pragma once

#include <QJsonObject>
#include <QList>
#include <QString>

#include "comm/protocolparser.h"

// 把录制文件(.vxrec)里的原始字节按录制时的协议重新解析成一帧帧通道数据，不用先回放、导出成 CSV。
// 参考波形(右键「参考波形」→「加载录制…」)用它。
// 协议：录制时存进元数据的(protocol、customProtocol)；老录制没有就按自动识别。
// 通道名：设备发的 #CH，没有就用元数据里录制时的通道名(channelMeta)，再没有就是 CH0、CH1……
// function 不重算：参考里只有设备发来的通道
namespace RecordingFrames {

struct Result
{
    QList<ChannelMeta> channels;
    QList<QList<float>> frames;  // frames[帧][通道]
    double intervalUs = 0.0;     // 录制时的 Δt，或者设备发的 #DT；0 = 不知道
    bool truncated = false;      // 帧太多，只取了前 kMaxFrames 帧
};

constexpr qsizetype kMaxFrames = 5'000'000;

// 录制时存进元数据：现在选的协议(工具栏「协议」下拉框的值)和自定义协议的定义(选了自定义协议时)
QJsonObject protocolMetadata(const QString &protocolKey, const QJsonObject &customDefinition);

bool decode(const QString &path, Result *result, QString *error);

} // namespace RecordingFrames
