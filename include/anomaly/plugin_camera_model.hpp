#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
namespace camera_capture {
using Vector=std::array<double,3>;
inline bool Finite(const Vector& v) { return std::all_of(v.begin(),v.end(),[](double n){return std::isfinite(n);}); }
struct Pose {
    Vector position{};
    Vector rotation{}; // UE pitch, yaw, roll in degrees.
    Vector scale{1, 1, 1};
    bool Valid() const {
        return Finite(position) && Finite(rotation) && Finite(scale) &&
            std::all_of(scale.begin(), scale.end(), [](double n) { return n >= 0.01 && n <= 1000; });
    }
};
struct Transform {
    std::array<double, 4> rotation{0, 0, 0, 1};
    Vector translation{};
    double padding{};
    Vector scale{1, 1, 1};
    double padding2{};
};
static_assert(sizeof(Transform)==96);
inline Transform NativeTransform(const Pose& pose) {
    const auto half = std::numbers::pi / 360.0;
    const auto sp = std::sin(pose.rotation[0] * half), cp = std::cos(pose.rotation[0] * half);
    const auto sy = std::sin(pose.rotation[1] * half), cy = std::cos(pose.rotation[1] * half);
    const auto sr = std::sin(pose.rotation[2] * half), cr = std::cos(pose.rotation[2] * half);
    Transform result;
    result.rotation = {cr * sp * sy - sr * cp * cy, -cr * sp * cy - sr * cp * sy,
                       cr * cp * sy - sr * sp * cy, cr * cp * cy + sr * sp * sy};
    result.translation = pose.position;
    result.scale = pose.scale;
    return result;
}
}
