#include "analysis/attitudemath.h"

#include <algorithm>
#include <cmath>

namespace AttitudeMath {

double wrap360(double degrees)
{
    double value = std::fmod(degrees, 360.0);
    if (value < 0.0)
        value += 360.0;
    return value;
}

double wrap180(double degrees)
{
    double value = wrap360(degrees);
    if (value >= 180.0)
        value -= 360.0;
    return value;
}

double shortestDelta(double from, double to)
{
    return wrap180(to - from);
}

double smoothAngle(double current, double target, double factor)
{
    factor = std::clamp(factor, 0.0, 1.0);
    return wrap360(current + shortestDelta(current, target) * factor);
}

double approach(double current, double target, double factor)
{
    factor = std::clamp(factor, 0.0, 1.0);
    return current + (target - current) * factor;
}

double clampPitch(double degrees)
{
    return std::clamp(degrees, -90.0, 90.0);
}

} // namespace AttitudeMath
