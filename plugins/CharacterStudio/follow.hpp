#pragma once
#include "ue.hpp"
#include "formations.hpp"
#include <deque>

namespace character_studio {
struct FollowSettings {
    bool enabled{};
    double distance{200}, spacing{120}; // Centimeters along the player's trail.
    Formation formation{Formation::back};
    bool look_at_player{true};
};
inline double Distance(Vector a, Vector b) {
    return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z);
}
inline Vector Mix(Vector a, Vector b, double t) {
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
            a.z + (b.z - a.z) * t};
}
inline double TurnYaw(double current, double desired, double limit) {
    return std::remainder(current + std::clamp(std::remainder(desired - current, 360.0), -limit, limit), 360.0);
}
inline Vector TurnDirection(Vector current, Vector desired, double limit) {
    constexpr double radians = 3.14159265358979323846 / 180;
    const auto angle = TurnYaw(std::atan2(current.y, current.x) / radians,
                              std::atan2(desired.y, desired.x) / radians, limit) * radians;
    return {std::cos(angle), std::sin(angle), 0};
}
struct LeaderPose {
    Handle actor{};
    Vector position{}; // Visible mesh origin, so capsule height is not guessed.
    double yaw{}, mesh_yaw{};
    bool grounded{true};
};
// Game-domain route history. Distances and thresholds are movement policy, not UE layout.
class FollowTrail {
public:
    void Clear() { points_.clear(); leader_ = {}; speed_ = 0; }
    double speed() const { return speed_; }
    Vector heading() const { return heading_; }
    bool Update(const LeaderPose& leader, double reach, double delta) {
        auto position = leader.position;
        if (!leader.grounded && !points_.empty()) position.z = previous_.z;
        const bool reset = points_.empty() || !Same(leader_, leader.actor) ||
            Distance(previous_, position) > 2500 || delta > 0.25;
        if (reset) {
            Clear();
            const auto radians = leader.yaw * 3.14159265358979323846 / 180.0;
            heading_ = {std::cos(radians), std::sin(radians), 0};
            points_.push_back({position.x - heading_.x * reach, position.y - heading_.y * reach, position.z});
            points_.push_back(position);
        } else {
            const auto x = position.x - previous_.x, y = position.y - previous_.y;
            const auto length = std::hypot(x, y);
            const auto measured_speed = length / delta;
            speed_ += (measured_speed - speed_) * (1 - std::exp(-delta / 0.12));
            if (measured_speed > 30)
                heading_ = TurnDirection(heading_, {x / length, y / length, 0}, 180 * delta);
            if (std::hypot(points_.back().x - position.x, points_.back().y - position.y) >= 30)
                points_.push_back(position);
        }
        leader_ = leader.actor;
        previous_ = position;
        // Retain enough route for every model, including when the group grows.
        double length = Distance(previous_, points_.back());
        std::size_t first = points_.size() - 1;
        while (first && length < reach + 60) {
            length += Distance(points_[first], points_[first - 1]);
            --first;
        }
        while (first > 0) { points_.pop_front(); --first; }
        return reset;
    }
    Vector Target(double behind) const {
        auto previous = previous_;
        for (auto i = points_.rbegin(); i != points_.rend(); ++i) {
            const auto distance = Distance(previous, *i);
            if (distance >= behind && distance > 0) return Mix(previous, *i, behind / distance);
            behind -= distance;
            previous = *i;
        }
        // An increased group/spacing may need more history than was retained.
        if (points_.size() > 1) {
            const auto length = Distance(points_[0], points_[1]);
            if (length > 0) return Mix(points_[1], points_[0], 1 + behind / length);
        }
        return previous;
    }
    Vector Target(double behind, double sideways) const {
        auto position = Target(behind);
        const auto direction = Direction(behind);
        position.x -= direction.y * sideways;
        position.y += direction.x * sideways;
        return position;
    }
    Vector Direction(double behind) const {
        const auto ahead = Target(std::max(0.0, behind - 75));
        const auto back = Target(behind + 75);
        const auto length = std::hypot(ahead.x - back.x, ahead.y - back.y);
        return length > 0.1 ? Vector{(ahead.x - back.x) / length, (ahead.y - back.y) / length, 0} : heading_;
    }
private:
    std::deque<Vector> points_;
    Handle leader_{};
    Vector previous_{};
    Vector heading_{1, 0, 0};
    double speed_{};
};
struct FollowStep {
    Vector position{};
    double yaw{}, speed{};
};
inline FollowStep StepFollower(Vector position, double yaw, Vector target,
                               double leader_speed, double mesh_offset, double delta,
                               bool reset) {
    const auto distance = Distance(position, target);
    if (reset) return {target, yaw, 0};
    if (distance <= 2) return {position, yaw, 0};
    const auto speed = std::clamp(leader_speed + distance * 2, 90.0,
                                 std::max(600.0, leader_speed * 1.2));
    const auto horizontal = std::hypot(target.x - position.x, target.y - position.y);
    if (horizontal <= 2) return {Mix(position, target, std::min(1.0, speed * delta / distance)), yaw, 0};
    {
        const auto facing = std::atan2(target.y - position.y, target.x - position.x) *
            180.0 / 3.14159265358979323846 + mesh_offset;
        yaw = TurnYaw(yaw, facing, 240 * delta);
    }
    const auto angle = (yaw - mesh_offset) * 3.14159265358979323846 / 180;
    const auto dx = std::cos(angle), dy = std::sin(angle);
    const auto alignment = std::max(0.0, ((target.x - position.x) * dx + (target.y - position.y) * dy) / horizontal);
    // Turn the body and velocity together; slow down at a sharp corner instead
    // of sliding sideways, and limit travel to the forward projection of the goal.
    const auto travel = std::min(speed * delta, horizontal) * alignment;
    return {{position.x + dx * travel, position.y + dy * travel,
             position.z + (target.z - position.z) * travel / horizontal}, yaw, travel / delta};
}
} // namespace character_studio
