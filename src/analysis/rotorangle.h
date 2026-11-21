#pragma once

// 转子角度视图的换算：设备发来的角度(弧度 / 度 / 编码器计数)换成度，电角度和机械角互换，
// 估计角跟实测角差多少(绕一圈取最近的那边，−180° ~ 180°)。纯计算，不碰界面
namespace RotorAngle {

enum class Unit { Radians = 0, Degrees = 1, Counts = 2 };  // Counts：一圈 fullScale 个计数(编码器)
enum class Kind { Electrical = 0, Mechanical = 1 };

// 换成度，落在 [0, 360)。NaN 原样返回
double toDegrees(double value, Unit unit, double fullScale);
// 落在 [0, 360)
double wrap360(double degrees);
// 落在 [−180, 180)：两个角差多少，取近的那边(359° 和 1° 差 −2°，不是 358°)
double wrap180(double degrees);
// 电角度 ↔ 机械角：电角度 = 机械角 × 极对数。机械角换电角度是唯一的；
// 电角度换机械角只能确定在一对极的范围里(360° / 极对数)，这里取第一对极上的那个
double convert(double degrees, Kind from, Kind to, int polePairs);

} // namespace RotorAngle
