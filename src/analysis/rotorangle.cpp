#include "analysis/rotorangle.h"

#include <algorithm>
#include <cmath>

#include <QtMath>  // M_PI：MSVC 的 <cmath> 不定义它，Qt 的这个头文件会补上

namespace RotorAngle {

double wrap360(double degrees)
{
    if (!std::isfinite(degrees))
        return degrees;
    double wrapped = std::fmod(degrees, 360.0);
    if (wrapped < 0.0)
        wrapped += 360.0;
    return wrapped >= 360.0 ? 0.0 : wrapped;
}

double wrap180(double degrees)
{
    if (!std::isfinite(degrees))
        return degrees;
    double wrapped = wrap360(degrees + 180.0) - 180.0;
    return wrapped;
}

double toDegrees(double value, Unit unit, double fullScale)
{
    switch (unit) {
    case Unit::Radians:
        return wrap360(value * 180.0 / M_PI);
    case Unit::Degrees:
        return wrap360(value);
    case Unit::Counts:
        return fullScale > 0.0 ? wrap360(value / fullScale * 360.0) : std::nan("");
    }
    return std::nan("");
}

double convert(double degrees, Kind from, Kind to, int polePairs)
{
    const int pairs = std::max(1, polePairs);
    if (from == to)
        return wrap360(degrees);
    if (from == Kind::Mechanical)
        return wrap360(degrees * pairs);
    return wrap360(degrees) / pairs;
}

} // namespace RotorAngle
