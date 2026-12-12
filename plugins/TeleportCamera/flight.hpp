#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <optional>

namespace teleport_camera {

struct Vector {
    double x{}, y{}, z{};
    Vector Above(double centimetres) const { return {x, y, z + centimetres}; }
    double Distance(Vector other) const { return std::hypot(x - other.x, y - other.y, z - other.z); }
    bool Finite() const { return std::isfinite(x) && std::isfinite(y) && std::isfinite(z); }
};

struct View {
    Vector pawn, position, rotation;
    float fov{};
    std::uint64_t world{};
};

// A jump can precede creation of the transfer widget. Keep the outgoing view
// through the loading gap, but never take control on position changes alone.
class Detector {
public:
    bool Observe(const View& view, double now) {
        if (previous_ && view.world != previous_->world) Reset();
        const bool jumped = previous_ && view.pawn.Distance(previous_->pawn) > 3000.;
        if (jumped) {
            departure_ = previous_;
            arrival_ = view.pawn;
            deadline_ = now + 1.;
        } else if (departure_ && (now >= deadline_ || view.pawn.Distance(arrival_) > 300.)) {
            // A delayed widget belongs to this landing only while the player is still nearby.
            departure_.reset();
        }
        previous_ = view;
        return jumped;
    }
    bool Pending() const { return departure_.has_value(); }
    const View& Departure() const { return departure_.value(); }
    void Reset() { previous_.reset(); departure_.reset(); }

private:
    std::optional<View> previous_, departure_;
    Vector arrival_{};
    double deadline_{};
};

inline Vector AerialRotation(Vector rotation) {
    constexpr double radians = std::numbers::pi / 180.;
    // Keep a small forward component so a vertical view retains the old heading.
    return {-std::atan2(1., 0.03 * std::cos(rotation.x * radians)) / radians, rotation.y, 0.};
}

enum class Stage {
    Idle, RiseLow, RiseMiddle, RiseHigh, Glide, Hover, Exposure, Cover, Frozen,
    Resume, Dissolve, DiveMiddle, DiveLow, Return
};

inline float Approach(float value, float target, double step) {
    return value + std::clamp(target - value, -static_cast<float>(step), static_cast<float>(step));
}

struct Color { float r{}, g{}, b{}, a{1.f}; };

} // namespace teleport_camera
