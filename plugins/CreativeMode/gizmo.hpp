#pragma once
#include "model.hpp"
#include <anomaly/sdk/services/ue5.h>
#include <anomaly/sdk/services/ui_resources.h>
#include <anomaly/sdk/rotation_gizmo.hpp>
#include <memory>
#include <optional>
#include <span>

namespace creative_mode::editor {
// Projection-independent ring/arrow picking and drag math.
// UE projection, resource ownership and transform intents belong to this plugin.
namespace geometry = anomaly::sdk::gizmo;
using Point = geometry::Vec2;
using Quaternion = std::array<double, 4>;
enum class Mode : std::uint32_t { Move, Rotate, Scale };
inline constexpr std::array<std::array<unsigned, 2>, 12> Edges{{
    {0,1},{2,3},{4,5},{6,7},{0,2},{1,3},{4,6},{5,7},{0,4},{1,5},{2,6},{3,7}}};
inline Vector Rotated(const Quaternion& q, const Vector& v) {
    const Vector xyz{q[0], q[1], q[2]};
    const auto twice_cross = geometry::Scale(geometry::Cross(xyz, v), 2);
    return geometry::Add(v, geometry::Add(geometry::Scale(twice_cross, q[3]), geometry::Cross(xyz, twice_cross)));
}
inline Vector TransformPoint(const Transform& t, Vector v) {
    for (std::size_t i = 0; i < 3; ++i) v[i] *= t.scale[i];
    return geometry::Add(t.translation, Rotated(t.rotation, v));
}
inline Quaternion Multiply(const Quaternion& a, const Quaternion& b) {
    return {a[3]*b[0]+a[0]*b[3]+a[1]*b[2]-a[2]*b[1],
            a[3]*b[1]-a[0]*b[2]+a[1]*b[3]+a[2]*b[0],
            a[3]*b[2]+a[0]*b[1]-a[1]*b[0]+a[2]*b[3],
            a[3]*b[3]-a[0]*b[0]-a[1]*b[1]-a[2]*b[2]};
}
inline Vector Euler(const Quaternion& q) {
    // UE Rotator is Rz(yaw) * Ry(-pitch) * Rx(-roll).
    const double pitch = std::asin(std::clamp(2*(q[3]*q[1]-q[2]*q[0]), -1.0, 1.0));
    double roll{}, yaw{};
    if (std::abs(std::cos(pitch)) > 1e-7) {
        roll = std::atan2(2*(q[3]*q[0]+q[1]*q[2]), 1-2*(q[0]*q[0]+q[1]*q[1]));
        yaw = std::atan2(2*(q[3]*q[2]+q[0]*q[1]), 1-2*(q[1]*q[1]+q[2]*q[2]));
    } else {
        yaw = std::atan2(2*(q[3]*q[2]-q[0]*q[1]), 1-2*(q[0]*q[0]+q[2]*q[2]));
    }
    constexpr double degrees = 180.0 / std::numbers::pi;
    return {-pitch*degrees, yaw*degrees, -roll*degrees};
}
inline Pose RotatedPose(Pose pose, const Vector& axis, double angle) {
    const auto sine = std::sin(angle/2);
    pose.rotation = Euler(Multiply({axis[0]*sine, axis[1]*sine, axis[2]*sine, std::cos(angle/2)}, NativeTransform(pose).rotation));
    return pose;
}
inline Pose RotatedAround(Pose pose, const Vector& anchor, const Vector& axis, double angle) {
    const auto sine = std::sin(angle/2);
    const Quaternion dq{axis[0]*sine, axis[1]*sine, axis[2]*sine, std::cos(angle/2)};
    pose.rotation = Euler(Multiply(dq, NativeTransform(pose).rotation));
    pose.position = geometry::Add(anchor, Rotated(dq, geometry::Sub(pose.position, anchor)));
    return pose;
}
inline Pose ScaledAround(Pose pose, const Vector& anchor, const Vector& new_scale) {
    const auto q = NativeTransform(pose).rotation;
    const Quaternion inv{-q[0], -q[1], -q[2], q[3]};
    auto local = Rotated(inv, geometry::Sub(anchor, pose.position));
    for (std::size_t i = 0; i < 3; ++i) local[i] *= new_scale[i] / pose.scale[i];
    pose.position = geometry::Sub(anchor, Rotated(q, local));
    pose.scale = new_scale;
    return pose;
}
inline Pose PoseFromAnchor(const Pose& current, const Vector& current_anchor, const Pose& target_anchor_pose) {
    const auto q0 = NativeTransform(current).rotation;
    const Quaternion inv{-q0[0], -q0[1], -q0[2], q0[3]};
    auto local = Rotated(inv, geometry::Sub(current_anchor, current.position));
    for (std::size_t i = 0; i < 3; ++i) local[i] *= target_anchor_pose.scale[i] / current.scale[i];
    Pose result = target_anchor_pose;
    result.position = geometry::Sub(target_anchor_pose.position, Rotated(NativeTransform(target_anchor_pose).rotation, local));
    return result;
}
struct RepeatStep {
    Vector local_step{};
    Quaternion local_rot{0, 0, 0, 1};
};
inline Quaternion Inverse(const Quaternion& q) { return {-q[0], -q[1], -q[2], q[3]}; }
using Matrix44 = std::array<double, 16>;
inline Matrix44 TransformToMatrix(const Transform& t) {
    const auto r0 = geometry::Scale(Rotated(t.rotation, {1.0, 0.0, 0.0}), t.scale[0]);
    const auto r1 = geometry::Scale(Rotated(t.rotation, {0.0, 1.0, 0.0}), t.scale[1]);
    const auto r2 = geometry::Scale(Rotated(t.rotation, {0.0, 0.0, 1.0}), t.scale[2]);
    return {
        r0[0], r0[1], r0[2], 0.0,
        r1[0], r1[1], r1[2], 0.0,
        r2[0], r2[1], r2[2], 0.0,
        t.translation[0], t.translation[1], t.translation[2], 1.0
    };
}
inline Transform MatrixToTransform(const Matrix44& m) {
    Transform out{};
    out.translation = {m[12], m[13], m[14]};
    Vector r0{m[0], m[1], m[2]};
    Vector r1{m[4], m[5], m[6]};
    Vector r2{m[8], m[9], m[10]};
    double sx = geometry::Length(r0);
    double sy = geometry::Length(r1);
    double sz = geometry::Length(r2);
    const double det = geometry::Dot(geometry::Cross(r0, r1), r2);
    if (det < 0.0) {
        sz = -sz;
        r2 = {-r2[0], -r2[1], -r2[2]};
    }
    out.scale = {sx, sy, sz};
    const double asx = std::abs(sx), asy = std::abs(sy), asz = std::abs(sz);
    if (asx < 1e-9 || asy < 1e-9 || asz < 1e-9) {
        out.rotation = {0.0, 0.0, 0.0, 1.0};
        return out;
    }
    const Vector u0 = geometry::Scale(r0, 1.0 / asx);
    const Vector u1 = geometry::Scale(r1, 1.0 / asy);
    const Vector u2 = geometry::Scale(r2, 1.0 / asz);
    const double trace = u0[0] + u1[1] + u2[2];
    Quaternion q{0.0, 0.0, 0.0, 1.0};
    if (trace > 0.0) {
        const double s = std::sqrt(std::max(0.0, trace + 1.0)) * 2.0;
        q = {(u1[2] - u2[1]) / s, (u2[0] - u0[2]) / s, (u0[1] - u1[0]) / s, 0.25 * s};
    } else if (u0[0] >= u1[1] && u0[0] >= u2[2]) {
        const double s = std::sqrt(std::max(0.0, 1.0 + u0[0] - u1[1] - u2[2])) * 2.0;
        q = {0.25 * s, (u0[1] + u1[0]) / s, (u2[0] + u0[2]) / s, (u1[2] - u2[1]) / s};
    } else if (u1[1] >= u2[2]) {
        const double s = std::sqrt(std::max(0.0, 1.0 + u1[1] - u0[0] - u2[2])) * 2.0;
        q = {(u0[1] + u1[0]) / s, 0.25 * s, (u1[2] + u2[1]) / s, (u2[0] - u0[2]) / s};
    } else {
        const double s = std::sqrt(std::max(0.0, 1.0 + u2[2] - u0[0] - u1[1])) * 2.0;
        q = {(u2[0] + u0[2]) / s, (u1[2] + u2[1]) / s, 0.25 * s, (u0[1] - u1[0]) / s};
    }
    const double len = std::sqrt(q[0]*q[0] + q[1]*q[1] + q[2]*q[2] + q[3]*q[3]);
    if (len > 1e-12) for (auto& v : q) v /= len;
    else q = {0.0, 0.0, 0.0, 1.0};
    out.rotation = q;
    return out;
}
inline Matrix44 MultiplyMatrix(const Matrix44& a, const Matrix44& b) {
    Matrix44 r{};
    for (std::size_t row = 0; row < 4; ++row) {
        for (std::size_t col = 0; col < 4; ++col) {
            double sum = 0.0;
            for (std::size_t k = 0; k < 4; ++k) sum += a[row * 4 + k] * b[k * 4 + col];
            r[row * 4 + col] = sum;
        }
    }
    return r;
}
inline std::optional<Matrix44> InvertAffineMatrix(const Matrix44& m) {
    const double a00 = m[0], a01 = m[1], a02 = m[2];
    const double a10 = m[4], a11 = m[5], a12 = m[6];
    const double a20 = m[8], a21 = m[9], a22 = m[10];
    const double c00 = a11 * a22 - a12 * a21;
    const double c01 = -(a10 * a22 - a12 * a20);
    const double c02 = a10 * a21 - a11 * a20;
    const double det = a00 * c00 + a01 * c01 + a02 * c02;
    if (!std::isfinite(det) || std::abs(det) < 1e-12) return std::nullopt;
    const double inv = 1.0 / det;
    const double i00 = c00 * inv;
    const double i01 = -(a01 * a22 - a02 * a21) * inv;
    const double i02 = (a01 * a12 - a02 * a11) * inv;
    const double i10 = c01 * inv;
    const double i11 = (a00 * a22 - a02 * a20) * inv;
    const double i12 = -(a00 * a12 - a02 * a10) * inv;
    const double i20 = c02 * inv;
    const double i21 = -(a00 * a21 - a01 * a20) * inv;
    const double i22 = (a00 * a11 - a01 * a10) * inv;
    const double tx = m[12], ty = m[13], tz = m[14];
    return Matrix44{
        i00, i01, i02, 0.0,
        i10, i11, i12, 0.0,
        i20, i21, i22, 0.0,
        -(tx * i00 + ty * i10 + tz * i20),
        -(tx * i01 + ty * i11 + tz * i21),
        -(tx * i02 + ty * i12 + tz * i22),
        1.0
    };
}
inline bool SameRotation(const Quaternion& a, const Quaternion& b, double eps = 1e-4) {
    return std::abs(a[0]*b[0] + a[1]*b[1] + a[2]*b[2] + a[3]*b[3]) >= 1.0 - eps;
}
inline RepeatStep ComputeRepeatStep(const Vector& source_anchor, const Quaternion& source_rot,
                                    const Vector& target_anchor, const Quaternion& target_rot) {
    const auto inv = Inverse(source_rot);
    auto rel_rot = Multiply(inv, target_rot);
    if (rel_rot[3] < 0) for (auto& v : rel_rot) v = -v;
    return {Rotated(inv, geometry::Sub(target_anchor, source_anchor)), rel_rot};
}
inline std::pair<Vector, Quaternion> ApplyRepeatStep(const Vector& anchor, const Quaternion& rot, const RepeatStep& step) {
    const auto next_anchor = geometry::Add(anchor, Rotated(rot, step.local_step));
    auto next_rot = Multiply(rot, step.local_rot);
    if (next_rot[3] < 0) for (auto& v : next_rot) v = -v;
    return {next_anchor, next_rot};
}
inline Pose TransformPoseRigid(const Pose& pose, const Vector& pivot, const Vector& next_pivot, const Quaternion& world_delta_rot) {
    Pose result = pose;
    result.position = geometry::Add(next_pivot, Rotated(world_delta_rot, geometry::Sub(pose.position, pivot)));
    result.rotation = Euler(Multiply(world_delta_rot, NativeTransform(pose).rotation));
    return result;
}
inline Vector AlignRotationToNormal(const Vector& base_rotation, const Vector& raw_normal) {
    const auto n = geometry::Normalize(raw_normal);
    if (geometry::Length(n) <= 1e-6) return base_rotation;
    const Vector up{0.0, 0.0, 1.0};
    const double dot = std::clamp(geometry::Dot(up, n), -1.0, 1.0);
    Quaternion align{0.0, 0.0, 0.0, 1.0};
    if (dot < -0.999999) {
        align = {1.0, 0.0, 0.0, 0.0};
    } else if (dot < 0.999999) {
        const auto axis = geometry::Cross(up, n);
        const double w = 1.0 + dot;
        const double len = std::sqrt(axis[0]*axis[0] + axis[1]*axis[1] + axis[2]*axis[2] + w*w);
        if (len > 1e-9) align = {axis[0]/len, axis[1]/len, axis[2]/len, w/len};
    }
    const auto base = NativeTransform(Pose{{}, base_rotation, {1, 1, 1}}).rotation;
    return Euler(Multiply(align, base));
}
inline Pose AlignPoseToSurface(const Pose& current, const Vector& current_anchor,
                               const std::array<Vector, 8>& current_corners,
                               const Vector& surface_point, const Vector& surface_normal,
                               double target_yaw) {
    const Vector aligned_rot = AlignRotationToNormal({0.0, target_yaw, 0.0}, surface_normal);
    Pose tilted = PoseFromAnchor(current, current_anchor, {current_anchor, aligned_rot, current.scale});
    const auto dq = Multiply(NativeTransform(tilted).rotation, Inverse(NativeTransform(current).rotation));
    std::array<Vector, 8> tilted_corners{};
    for (std::size_t i = 0; i < 8; ++i) {
        tilted_corners[i] = geometry::Add(current_anchor, Rotated(dq, geometry::Sub(current_corners[i], current_anchor)));
    }
    const auto n = geometry::Normalize(surface_normal);
    if (geometry::Length(n) > 1e-6) {
        double support = std::numeric_limits<double>::max();
        for (const auto& corner : tilted_corners) support = std::min(support, geometry::Dot(geometry::Sub(corner, surface_point), n));
        if (n[2] > 0.25) tilted.position[2] += -support / n[2];
        else tilted.position = geometry::Add(tilted.position, geometry::Scale(n, -support));
    }
    return tilted;
}
inline Vector DropOffset(const Vector& center, const std::array<Vector,8>& corners, const Vector& target, const Vector& normal) {
    const auto offset = geometry::Sub(center, target);
    const auto tangential = geometry::Sub(offset, geometry::Scale(normal, geometry::Dot(offset, normal)));
    double support = std::numeric_limits<double>::max();
    for (const auto& corner : corners) support = std::min(support, geometry::Dot(geometry::Sub(corner, target), normal));
    return geometry::Sub(geometry::Scale(normal, -support), tangential);
}
struct Box {
    std::array<Point, 8> points{};
    std::array<bool, 8> visible{};
    double depth{};
    bool complete{};
};
inline bool Project(const AnomalyUe5AhudFrameV1& frame, const Vector& world, Point& screen, double* depth = nullptr) {
    double z{};
    if (!frame.project(frame.user, world.data(), screen.data(), &z) || !(z > 0) ||
        !std::isfinite(z) || !std::isfinite(screen[0]) || !std::isfinite(screen[1])) return false;
    if (depth) *depth = z;
    return true;
}
inline Box ProjectBox(const AnomalyUe5AhudFrameV1& frame, const std::array<Vector,8>& corners) {
    Box box; box.complete = true;
    for (std::size_t i = 0; i < 8; ++i) {
        double depth{};
        box.visible[i] = Project(frame, corners[i], box.points[i], &depth);
        box.complete &= box.visible[i]; box.depth += depth / 8;
    }
    return box;
}
inline bool InTriangle(Point p, Point a, Point b, Point c) {
    const auto cross = [](Point x, Point y, Point z) { return (y[0]-x[0])*(z[1]-x[1])-(y[1]-x[1])*(z[0]-x[0]); };
    const auto area = cross(a,b,c);
    if (std::abs(area) < 0.1f) return false;
    const auto d0 = cross(a,b,p), d1 = cross(b,c,p), d2 = cross(c,a,p);
    return (d0 >= 0 && d1 >= 0 && d2 >= 0) || (d0 <= 0 && d1 <= 0 && d2 <= 0);
}
inline bool HitBox(const Box& box, Point cursor) {
    constexpr std::array<std::array<unsigned,4>,6> faces{{{0,1,3,2},{4,5,7,6},{0,1,5,4},{2,3,7,6},{0,2,6,4},{1,3,7,5}}};
    if (!box.complete) return false;
    for (const auto& f : faces)
        if (InTriangle(cursor,box.points[f[0]],box.points[f[1]],box.points[f[2]]) ||
            InTriangle(cursor,box.points[f[0]],box.points[f[2]],box.points[f[3]])) return true;
    return false;
}
struct Gizmo {
    Point origin{};
    std::array<Vector,3> axes{};
    std::array<geometry::ScreenArrow,3> arrows{};
    std::array<geometry::ScreenRing,3> rings;
    Vector toward{};
    double length{};
    bool visible{};
};
inline Gizmo BuildGizmo(const AnomalyUe5AhudFrameV1& frame, const Pose& pose, const Vector& anchor, Mode mode, bool local_move = false) {
    Gizmo gizmo;
    if (!Project(frame, anchor, gizmo.origin)) return gizmo;
    Vector dx{}, dy{};
    double largest{};
    for (std::size_t i = 0; i < 3; ++i) {
        auto point = anchor; point[i] += 10;
        Point probe{};
        if (!Project(frame, point, probe)) return gizmo;
        dx[i] = (probe[0]-gizmo.origin[0])/10; dy[i] = (probe[1]-gizmo.origin[1])/10;
        largest = std::max(largest, std::hypot(dx[i],dy[i]));
    }
    if (!(largest > 1e-6)) return gizmo;
    gizmo.length = (mode == Mode::Rotate ? 65.0 : mode == Mode::Scale ? 122.0 : 90.0) / largest;
    gizmo.toward = geometry::Normalize(geometry::Cross(dx,dy));
    const auto rotation = NativeTransform(pose).rotation;
    for (std::size_t i = 0; i < 3; ++i) {
        Vector axis{}; axis[i] = 1;
        gizmo.axes[i] = (mode == Mode::Move && !local_move) ? axis : Rotated(rotation, axis);
        auto& arrow = gizmo.arrows[i]; arrow.base = gizmo.origin;
        arrow.visible = Project(frame, geometry::Add(anchor, geometry::Scale(gizmo.axes[i],gizmo.length)), arrow.tip);
        if (mode != Mode::Rotate) continue;
        auto& ring = gizmo.rings[i];
        const auto points = geometry::RingPoints(anchor, gizmo.axes[i], gizmo.length);
        for (std::size_t sample = 0; sample < points.size(); sample += 2) {
            const auto& world = points[sample];
            Point p{}; ring.visible.push_back(Project(frame,world,p) ? 1 : 0); ring.points.push_back(p);
            ring.front.push_back(geometry::FacesCamera(world,anchor,gizmo.toward) ? 1 : 0);
        }
    }
    gizmo.visible = true; return gizmo;
}
inline double SnapAxisAmount(double start_value, double raw_amount, double grid, std::optional<double> reference = std::nullopt) {
    if (std::abs(raw_amount) <= 1e-8) return raw_amount;
    if (reference) return *reference + std::round((start_value + raw_amount - *reference) / grid) * grid - start_value;
    return std::round((start_value + raw_amount) / grid) * grid - start_value;
}
inline double SnapMoveAmount(const Vector& anchor, const std::optional<double>& ground_z, bool local_move, const Vector& axis_dir, int axis, double raw_amount, double grid) {
    if (std::abs(raw_amount) <= 1e-8) return raw_amount;
    if (!local_move) {
        const auto reference = axis == 2 ? std::optional<double>{ground_z.value_or(anchor[2])} : std::nullopt;
        return SnapAxisAmount(anchor[axis], raw_amount, grid, reference);
    }
    if (axis == 2 && std::abs(axis_dir[2]) > 0.25) {
        const double reference = ground_z.value_or(anchor[2]);
        const double dz = SnapAxisAmount(anchor[2], raw_amount * axis_dir[2], grid, reference);
        return dz / axis_dir[2];
    }
    return std::round(raw_amount / grid) * grid;
}
inline std::optional<double> SnapEdgeAmount(const std::array<Vector, 8>& active_corners,
                                            std::span<const std::array<Vector, 8>> targets,
                                            bool include_self_as_target,
                                            const Vector& axis_dir,
                                            double raw_amount,
                                            double grid) {
    if (std::abs(raw_amount) <= 1e-8) return std::nullopt;
    const auto u = geometry::Normalize(axis_dir);
    if (geometry::Length(u) <= 1e-6) return std::nullopt;
    const Vector ref = std::abs(u[2]) < 0.9 ? Vector{0.0, 0.0, 1.0} : Vector{1.0, 0.0, 0.0};
    const auto v1 = geometry::Normalize(geometry::Cross(u, ref));
    const auto v2 = geometry::Normalize(geometry::Cross(u, v1));
    const auto project_range = [](const std::array<Vector, 8>& corners, const Vector& dir) -> std::pair<double, double> {
        double low = geometry::Dot(corners[0], dir), high = low;
        for (std::size_t i = 1; i < 8; ++i) {
            const double d = geometry::Dot(corners[i], dir);
            low = std::min(low, d);
            high = std::max(high, d);
        }
        return {low, high};
    };
    const auto [a_min, a_max] = project_range(active_corners, u);
    const double a_mid = (a_min + a_max) * 0.5;
    const auto [a1_min, a1_max] = project_range(active_corners, v1);
    const auto [a2_min, a2_max] = project_range(active_corners, v2);
    const double threshold = std::clamp(grid * 0.4, 8.0, 25.0);
    const double transverse_margin = std::max(150.0, grid * 3.0);
    double best_err = threshold;
    std::optional<double> best_amount;
    const auto consider_box = [&](const std::array<Vector, 8>& box) {
        const auto [b1_min, b1_max] = project_range(box, v1);
        const double gap1 = std::max({0.0, a1_min - b1_max, b1_min - a1_max});
        if (gap1 > transverse_margin) return;
        const auto [b2_min, b2_max] = project_range(box, v2);
        const double gap2 = std::max({0.0, a2_min - b2_max, b2_min - a2_max});
        if (gap2 > transverse_margin) return;
        const auto [b_min, b_max] = project_range(box, u);
        const double b_mid = (b_min + b_max) * 0.5;
        const std::array<double, 5> candidates{
            b_min - a_max, // active max flush against target min
            b_max - a_min, // active min flush against target max
            b_min - a_min, // min edges aligned
            b_max - a_max, // max edges aligned
            b_mid - a_mid  // centers aligned
        };
        for (const double cand : candidates) {
            const double err = std::abs(cand - raw_amount);
            if (err < best_err) {
                best_err = err;
                best_amount = cand;
            }
        }
    };
    if (include_self_as_target) consider_box(active_corners);
    for (const auto& box : targets) consider_box(box);
    return best_amount;
}
struct Frame {
    AnomalyGenerationHandleV1 world{};
    std::uint64_t id{};
    std::uint64_t scene_revision{};
    Pose pose;
    Vector anchor{};
    std::optional<double> ground_z;
    std::optional<Vector> ground_point, ground_normal;
    std::array<Vector, 8> active_corners{};
    bool has_active_corners{};
    std::vector<std::array<Vector, 8>> snap_targets;
    bool preview{}, selected{}, uniform_scale_only{}, local_move{}, native_world{};
    std::uint32_t width{}, height{};
    Box selected_box, preview_box;
    std::array<Gizmo,3> gizmos;
    std::vector<std::pair<Point,Point>> snap_grid;
    std::vector<std::pair<Point,Point>> terrain_ring;
    float terrain_spacing{};
    std::array<bool,3> handle_visibility{};
    bool snap_guides{}, snap_enabled{};
    double grid_step{};
};
inline void BuildHandles(Frame& result,const AnomalyUe5AhudFrameV1& native,const Settings& settings) {
    const std::array shown{settings.move_handles,settings.rotate_handles,settings.scale_handles};
    for (std::size_t i = 0; i < shown.size(); ++i)
        result.gizmos[i] = shown[i] ? BuildGizmo(native,result.pose,result.anchor,static_cast<Mode>(i),result.local_move) : Gizmo{};
}
struct PickedHandle { Mode mode{}; int axis{-1}; };
inline PickedHandle PickHandle(const Frame& frame,Point mouse) {
    if (!frame.selected) return {};
    const auto& scale = frame.gizmos[static_cast<std::size_t>(Mode::Scale)];
    if (scale.visible) {
        const auto& box = frame.preview ? frame.preview_box : frame.selected_box;
        for (std::size_t i = 0; i < box.points.size(); ++i)
            if (box.visible[i] && std::hypot(mouse[0]-box.points[i][0],mouse[1]-box.points[i][1]) < 8)
                return {Mode::Scale,3};
        if (std::hypot(mouse[0]-scale.origin[0],mouse[1]-scale.origin[1]) < 8) return {Mode::Scale,3};
        for (int axis = 0; !frame.uniform_scale_only && axis < 3; ++axis) {
            const auto& arrow = scale.arrows[axis];
            if (arrow.visible && std::hypot(arrow.tip[0]-arrow.base[0],arrow.tip[1]-arrow.base[1]) >= 12 &&
                std::hypot(mouse[0]-arrow.tip[0],mouse[1]-arrow.tip[1]) < 9) return {Mode::Scale,axis};
        }
    }
    const auto& move = frame.gizmos[static_cast<std::size_t>(Mode::Move)];
    if (move.visible) {
        const auto axis = geometry::PickArrow(move.arrows,mouse,7);
        if (axis >= 0) return {Mode::Move,axis};
    }
    const auto& rotate = frame.gizmos[static_cast<std::size_t>(Mode::Rotate)];
    if (rotate.visible) return {Mode::Rotate,geometry::PickRing(rotate.rings,mouse,7)};
    return {};
}
struct TransformIntent {
    AnomalyGenerationHandleV1 world{};
    std::uint64_t id{};
    bool preview{};
    Pose pose;
    std::uint64_t gesture{};
    bool complete{};
    bool clone{};
    bool cancel{};
    bool native_world{};
};
enum class SnapKind { none, grid, ground, slope, edge, angle, scale };
struct Drag {
    std::shared_ptr<const Frame> start;
    Point cursor{};
    int axis{-1};
    Mode mode{};
    geometry::Drag ring;
    Pose last_pose;
    std::uint64_t gesture{};
    bool clone{};
    double last_delta{};
    SnapKind last_snap{SnapKind::none};
    bool last_fine{};
    bool Active() const { return start != nullptr; }
    void Clear() { start.reset(); axis = -1; gesture = 0; clone = false; last_delta = 0; last_snap = SnapKind::none; last_fine = false; }
    bool Begin(std::shared_ptr<const Frame> frame, Point mouse) {
        const auto pick = PickHandle(*frame,mouse); axis = pick.axis; mode = pick.mode;
        if (axis < 0) return false;
        const auto& g = frame->gizmos[static_cast<std::size_t>(mode)];
        if (mode == Mode::Rotate) {
            const auto& circle = g.rings[axis];
            std::size_t best = circle.points.size(); float distance = 1e9f;
            for (std::size_t i = 0; i+1 < circle.points.size(); ++i) {
                if (!circle.visible[i] || !circle.visible[i+1] || !circle.front[i]) continue;
                const auto d = std::hypot(mouse[0]-circle.points[i][0],mouse[1]-circle.points[i][1]);
                if (d < distance) { distance = d; best = i; }
            }
            if (best == circle.points.size()) { axis = -1; return false; }
            ring = {}; ring.axis = g.axes[axis]; ring.ring = axis;
            ring.centre_screen = g.origin; ring.radius_pixels = 65;
            ring.openness = geometry::Openness(ring.axis,g.toward);
            geometry::BeginDrag(ring,mouse,circle.points[best],circle.points[best+1]);
        }
        cursor = mouse; start = std::move(frame); last_pose = start->pose; last_delta = mode == Mode::Scale ? 1.0 : 0.0; last_snap = SnapKind::none; last_fine = false; return true;
    }
    TransformIntent Intent(const Pose& pose,bool complete = false,bool cancel = false) const {
        return {start->world,start->id,start->preview,pose,gesture,complete,clone,cancel,start->native_world};
    }
    TransformIntent Move(Point mouse, bool fine, bool snap, const Settings& settings) {
        auto pose = start->pose;
        const auto& g = start->gizmos[static_cast<std::size_t>(mode)];
        const auto factor = fine ? 0.1 : 1.0;
        last_fine = fine;
        last_snap = SnapKind::none;
        if (mode == Mode::Move) {
            auto amount = geometry::ArrowTravel(g.arrows[axis].base,g.arrows[axis].tip,g.length,cursor,mouse)*factor;
            bool snapped_to_ground{};
            if (snap) {
                if (const auto edge = start->has_active_corners
                    ? SnapEdgeAmount(start->active_corners, start->snap_targets, clone, g.axes[axis], amount, settings.grid)
                    : std::nullopt) {
                    amount = *edge;
                    last_snap = SnapKind::edge;
                } else {
                    amount = SnapMoveAmount(start->anchor, start->ground_z, start->local_move, g.axes[axis], axis, amount, settings.grid);
                    const bool hit_ground = start->ground_z && axis == 2 && std::abs(g.axes[axis][2]) > 0.25 &&
                        std::abs(start->anchor[2] + g.axes[axis][2] * amount - *start->ground_z) <= 1e-3;
                    if (hit_ground && settings.align_surface && start->ground_point && start->ground_normal && start->has_active_corners) {
                        snapped_to_ground = true;
                        last_snap = SnapKind::slope;
                    } else if (hit_ground) {
                        last_snap = SnapKind::ground;
                    } else {
                        last_snap = SnapKind::grid;
                    }
                }
            }
            if (snapped_to_ground) {
                pose = AlignPoseToSurface(start->pose, start->anchor, start->active_corners, *start->ground_point, *start->ground_normal, start->pose.rotation[1]);
                amount = geometry::Dot(geometry::Sub(pose.position, start->pose.position), g.axes[axis]);
            } else {
                for (std::size_t i = 0; i < 3; ++i) pose.position[i] += g.axes[axis][i]*amount;
            }
            last_delta = amount;
        } else if (mode == Mode::Scale) {
            double travel{};
            if (axis == 3) {
                const double x = static_cast<double>(cursor[0])-g.origin[0],y = static_cast<double>(cursor[1])-g.origin[1];
                const double dx = static_cast<double>(mouse[0])-cursor[0],dy = static_cast<double>(mouse[1])-cursor[1];
                const auto length_squared = x*x+y*y;
                travel = length_squared >= 64 ? (dx*x+dy*y)/length_squared : (dx-dy)/120;
            } else travel = geometry::ArrowTravel(g.arrows[axis].base,g.arrows[axis].tip,1,cursor,mouse);
            auto ratio = std::max(0.01, 1+travel*factor);
            if (snap) {
                ratio = std::max(0.1, std::round(ratio*10)/10);
                last_snap = SnapKind::scale;
            }
            auto scaled = start->pose.scale;
            if (axis == 3) ScaleUniformly(scaled,ratio);
            else scaled[axis] = std::clamp(start->pose.scale[axis]*ratio,0.01,1000.0);
            pose = ScaledAround(pose,start->anchor,scaled);
            last_delta = ratio;
        } else {
            auto angle = geometry::DragAngle(ring,mouse)*factor;
            if (snap) {
                const auto step = settings.angle_step*std::numbers::pi/180;
                angle = std::round(angle/step)*step;
                last_snap = SnapKind::angle;
            }
            pose = RotatedAround(pose,start->anchor,g.axes[axis],angle);
            last_delta = angle * 180.0 / std::numbers::pi;
        }
        last_pose = pose; return Intent(pose);
    }
};
}
