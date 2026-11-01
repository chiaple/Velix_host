#include "analysis/model3dmath.h"

#include <cmath>

namespace Model3D {

namespace {
constexpr double kPi = 3.14159265358979323846;

double radians(double degrees)
{
    return degrees * kPi / 180.0;
}
} // namespace

Vec3 operator+(const Vec3 &a, const Vec3 &b)
{
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}

Vec3 operator-(const Vec3 &a, const Vec3 &b)
{
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}

Vec3 operator-(const Vec3 &a)
{
    return {-a.x, -a.y, -a.z};
}

Vec3 operator*(const Vec3 &a, double scalar)
{
    return {a.x * scalar, a.y * scalar, a.z * scalar};
}

Vec3 operator*(double scalar, const Vec3 &a)
{
    return a * scalar;
}

double dot(const Vec3 &a, const Vec3 &b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3 cross(const Vec3 &a, const Vec3 &b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

double length(const Vec3 &a)
{
    return std::sqrt(dot(a, a));
}

Vec3 normalized(const Vec3 &a)
{
    const double len = length(a);
    if (len <= 1e-12)
        return {};
    return a * (1.0 / len);
}

Vec3 rotateX(const Vec3 &v, double degrees)
{
    const double angle = radians(degrees);
    const double c = std::cos(angle);
    const double s = std::sin(angle);
    return {v.x, v.y * c - v.z * s, v.y * s + v.z * c};
}

Vec3 rotateY(const Vec3 &v, double degrees)
{
    const double angle = radians(degrees);
    const double c = std::cos(angle);
    const double s = std::sin(angle);
    return {v.x * c + v.z * s, v.y, -v.x * s + v.z * c};
}

Vec3 rotateZ(const Vec3 &v, double degrees)
{
    const double angle = radians(degrees);
    const double c = std::cos(angle);
    const double s = std::sin(angle);
    return {v.x * c - v.y * s, v.x * s + v.y * c, v.z};
}

Vec3 rotateAttitude(const Vec3 &body, double rollDegrees, double pitchDegrees, double yawDegrees)
{
    // 正航向 = 机头向右，正俯仰 = 抬头，正横滚 = 右翼下沉
    Vec3 result = rotateY(body, yawDegrees);
    result = rotateX(result, -pitchDegrees);
    result = rotateZ(result, -rollDegrees);
    return result;
}

Camera cameraFor(double yawDegrees, double pitchDegrees, double distance, const Vec3 &target)
{
    const double yaw = radians(yawDegrees);
    const double pitch = radians(pitchDegrees);
    const double horizontal = distance * std::cos(pitch);

    Camera camera;
    camera.position = target + Vec3{horizontal * std::sin(yaw), distance * std::sin(pitch),
                                    horizontal * std::cos(yaw)};
    camera.forward = normalized(target - camera.position);
    camera.right = normalized(cross(camera.forward, Vec3{0, 1, 0}));
    if (length(camera.right) < 0.5)  // 正上方 / 正下方看时和世界 Y 轴平行，换一个参考方向
        camera.right = Vec3{1, 0, 0};
    camera.up = cross(camera.right, camera.forward);
    return camera;
}

bool project(const Camera &camera, const Vec3 &world, double focal, double centerX, double centerY,
             double *screenX, double *screenY, double *viewZ)
{
    const Vec3 relative = world - camera.position;
    const double z = dot(relative, camera.forward);
    if (z <= 0.05)
        return false;

    const double x = dot(relative, camera.right);
    const double y = dot(relative, camera.up);
    if (screenX)
        *screenX = centerX + x / z * focal;
    if (screenY)
        *screenY = centerY - y / z * focal;
    if (viewZ)
        *viewZ = z;
    return true;
}

} // namespace Model3D
