#pragma once

// 姿态仪用到的角度计算。和界面无关，放 analysis/ 里，单元测试不用开窗口。
// 角度统一用度(°)，正方向：横滚右倾、俯仰抬头、航向顺时针。
namespace AttitudeMath {

// 把角度折到 [0, 360)
double wrap360(double degrees);

// 把角度折到 [-180, 180)
double wrap180(double degrees);

// 从 from 转到 to 的最短角度差：350° → 10° 是 +20°，不是 -340°
double shortestDelta(double from, double to);

// 按比例从 current 往 target 转，走最短的那一边（横滚 / 航向用）
double smoothAngle(double current, double target, double factor);

// 直线接近（俯仰用，不用考虑绕圈）
double approach(double current, double target, double factor);

// 俯仰限制在 -90° ~ 90°
double clampPitch(double degrees);

} // namespace AttitudeMath
