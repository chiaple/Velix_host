#pragma once

// 3D 姿态视图用的向量 / 旋转 / 透视投影。和界面无关，放 analysis/ 里，单元测试不用开窗口。
// 机身坐标：X 向右(右翼)，Y 向上，Z 向前(机头)。
// 角度单位：度。正横滚 = 右翼下沉，正俯仰 = 抬头，正航向 = 机头向右。
namespace Model3D {

struct Vec3
{
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;

    Vec3() = default;
    Vec3(double x, double y, double z)
        : x(x)
        , y(y)
        , z(z)
    {
    }
};

Vec3 operator+(const Vec3 &a, const Vec3 &b);
Vec3 operator-(const Vec3 &a, const Vec3 &b);
Vec3 operator-(const Vec3 &a);
Vec3 operator*(const Vec3 &a, double scalar);
Vec3 operator*(double scalar, const Vec3 &a);

double dot(const Vec3 &a, const Vec3 &b);
Vec3 cross(const Vec3 &a, const Vec3 &b);
double length(const Vec3 &a);
Vec3 normalized(const Vec3 &a);  // 零向量返回 (0, 0, 0)

// 绕坐标轴转，角度制
Vec3 rotateX(const Vec3 &v, double degrees);
Vec3 rotateY(const Vec3 &v, double degrees);
Vec3 rotateZ(const Vec3 &v, double degrees);

// 机身姿态 → 世界坐标：先航向、再俯仰、最后横滚
Vec3 rotateAttitude(const Vec3 &body, double rollDegrees, double pitchDegrees, double yawDegrees);

// 绕着目标点看：yaw 是水平方向，pitch 是抬头 / 低头，distance 是离目标的距离
struct Camera
{
    Vec3 position;
    Vec3 forward;  // 从相机指向目标
    Vec3 right;
    Vec3 up;
};

Camera cameraFor(double yawDegrees, double pitchDegrees, double distance, const Vec3 &target = {});

// 透视投影；点在相机后面(或太近)返回 false
bool project(const Camera &camera, const Vec3 &world, double focal, double centerX, double centerY,
             double *screenX, double *screenY, double *viewZ);

} // namespace Model3D
