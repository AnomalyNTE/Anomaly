#pragma once
#include <cstdint>
#include <vector>

namespace phone {
struct Vec3 { double x{}, y{}, z{}; };
struct Vec2 { double x{}, y{}; };
struct Color { std::uint8_t b{255}, g{255}, r{255}, a{255}; };
struct Tangent { Vec3 direction{1,0,0}; std::uint8_t flip{}; std::uint8_t padding[7]{}; };
static_assert(sizeof(Vec3)==24 && sizeof(Vec2)==16 && sizeof(Color)==4 && sizeof(Tangent)==32);
struct Mesh {
    std::vector<Vec3> positions;
    std::vector<std::int32_t> indices;
    std::vector<Vec3> normals;
    std::vector<Vec2> uv;
    std::vector<Color> colors;
    std::vector<Tangent> tangents;
    std::uint64_t revision{1};
};
struct Transform {
    double offset[3]{};
    // UE rotator order: pitch, yaw, roll, in degrees
    double rotation[3]{};
    double scale[3]{1,1,1};
};
}
