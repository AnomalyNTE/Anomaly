#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <vector>

namespace auto_drive {

using Point = std::array<double, 3>;

struct Inputs {
    float throttle{}, brake{}, steering{};
    double target_kmh{}, error_cm{}, progress_cm{};
    double vertical_cm{}, heading_error_degrees{};
    bool finished{};
};

class Guidance {
public:
    bool Set(std::vector<Point> points, bool loop, double speed_kmh, bool push = false) {
        nodes_.clear();
        Reset();
        if (!(speed_kmh > 0 && speed_kmh <= 260)) return false;
        loop_ = loop;
        push_ = push;
        if (loop && !points.empty() && Distance(points.front(), points.back()) < 1.0)
            points.pop_back();
        if (points.size() < (loop ? 3u : 2u)) return false;
        if (loop) points.push_back(points.front());

        const double speed = speed_kmh / 3.6;
        nodes_.reserve(points.size());
        double s = 0;
        for (const auto& p : points) {
            const double segment = nodes_.empty() ? 0 : Distance(nodes_.back().point, p);
            s += segment;
            if (!std::isfinite(s) || !std::isfinite(p[2]) || (!nodes_.empty() && segment < 1.0)) {
                nodes_.clear();
                return false;
            }
            nodes_.push_back({p, s, speed * speed});
        }

        // Sample at fixed distances so densely recorded turns do not amplify rounding noise.
        for (auto& node : nodes_) {
            const double span = push_ ? 1150.0 : 700.0;
            const Point a = Sample(node.s - span).point;
            const Point b = node.point;
            const Point c = Sample(node.s + span).point;
            const double area2 = std::abs((b[0] - a[0]) * (c[1] - a[1]) -
                                          (b[1] - a[1]) * (c[0] - a[0]));
            if (area2 == 0) continue;
            double radius_m = Distance(a, b) * Distance(b, c) * Distance(a, c) / (200 * area2);
            // Follow two road sections on sweeping curves, but keep the
            // shorter sample at a hairpin where a long chord cuts the apex.
            if (push_ && radius_m < 36) {
                const auto left = Sample(node.s - 575).point;
                const auto right = Sample(node.s + 575).point;
                const double cross = std::abs((b[0]-left[0])*(right[1]-left[1]) -
                                              (b[1]-left[1])*(right[0]-left[0]));
                if (cross > 0)
                    radius_m = std::min(radius_m, Distance(left,b)*Distance(b,right)*Distance(left,right)/(200*cross));
            }
            const double lateral_accel = push_ ? 15.8 : 5.5;  // m/s²
            node.speed2 = std::min(node.speed2, std::max(16.0, lateral_accel * radius_m));
        }

        // Propagate braking constraints backwards, including through the start/finish seam.
        if (!loop) nodes_.back().speed2 = 0;
        for (int pass = 0; pass < (loop ? 2 : 1); ++pass) {
            if (loop) nodes_.back().speed2 = nodes_.front().speed2;
            for (size_t i = nodes_.size() - 1; i > 0; --i) {
                auto& before = nodes_[i - 1];
                const auto& after = nodes_[i];
                before.speed2 = std::min(before.speed2, BrakeLimit(after, before.s));
            }
        }
        return true;
    }

    void Reset() { progress_ = -1; }
    double Length() const { return nodes_.empty() ? 0 : nodes_.back().s; }

    Inputs Step(Point position, double yaw_degrees, double signed_speed_kmh) {
        Inputs out{};
        if (nodes_.empty()) return out;
        double road_yaw{};
        out.progress_cm = progress_ = Project(position, road_yaw);
        const auto current = Sample(progress_);
        out.error_cm = Distance(position, current.point);
        out.vertical_cm = position[2] - current.point[2];
        out.heading_error_degrees = std::remainder(yaw_degrees - road_yaw, 360.);
        if (!loop_ && Length() - progress_ <= 100) {
            out.brake = 1;
            out.finished = std::abs(signed_speed_kmh) < 1;
            return out;
        }

        // Pure pursuit. UE yaw increases towards +Y, which is positive steering.
        const double speed = std::abs(signed_speed_kmh) / 3.6;
        const double lookahead = 500 + 55 * speed;
        const auto ahead = Sample(progress_ + lookahead);
        const double yaw = yaw_degrees * std::numbers::pi / 180;
        const double dx = ahead.point[0] - position[0], dy = ahead.point[1] - position[1];
        const double lateral = dy * std::cos(yaw) - dx * std::sin(yaw);
        constexpr double wheelbase_cm = 270;
        constexpr double full_lock = 0.55;  // radians
        double angle = std::atan2(2 * wheelbase_cm * lateral, dx * dx + dy * dy);
        if (push_ && speed > 12) {
            // Compensate for measured high-speed understeer only on bends.
            // Leave the feedback gain for lateral/heading error unchanged.
            const auto mid = Sample(progress_ + lookahead * .5).point;
            const auto& a = current.point;
            const auto& b = ahead.point;
            const double cross = (mid[0]-a[0])*(b[1]-a[1]) - (mid[1]-a[1])*(b[0]-a[0]);
            const double feed = std::atan2(2 * wheelbase_cm * cross,
                                           Distance(a,mid)*Distance(mid,b)*Distance(a,b));
            angle += std::clamp((speed-12)/24, 0., 1.) * .28 * feed;
        }
        out.steering = static_cast<float>(std::clamp(angle / full_lock, -1., 1.));

        // Preview the braking envelope by the approximate actuator response time.
        const auto preview = Sample(progress_ + (push_ ? 23 : 40) * speed);
        // Pick up the throttle just after the apex, while limiting the
        // increase until the steering unwinds and the car is back on line.
        double target2 = std::min(current.speed2, preview.speed2);
        if (push_ && out.error_cm < 300 && std::abs(out.heading_error_degrees) < 12 &&
            preview.speed2 > current.speed2) {
            const double exit = Sample(progress_ + 20 * speed).speed2;
            target2 = std::min(exit, current.speed2 + 2 * 12.0 * .20 * speed);
        }
        out.target_kmh = 3.6 * std::sqrt(target2);
        const double deficit = out.target_kmh - signed_speed_kmh;
        out.throttle = static_cast<float>(std::clamp(deficit / (push_ ? 9 : 12), 0., 1.));
        out.brake = static_cast<float>(std::clamp(-deficit / 10, 0., 1.));
        return out;
    }

private:
    struct Node {
        Point point;
        double s;       // horizontal arc length in cm
        double speed2;  // (m/s)²
    };

    static double Distance(Point a, Point b) {
        return std::hypot(a[0] - b[0], a[1] - b[1]);
    }

    double BrakeLimit(const Node& next, double s) const {
        const double decel = push_ ? 16.0 : 4.5;  // m/s²
        return next.speed2 + 2 * decel * (next.s - s) / 100;
    }

    Node Sample(double s) const {
        if (loop_) {
            s = std::fmod(s, Length());
            if (s < 0) s += Length();
        }
        if (s <= 0) return nodes_.front();
        if (s >= Length()) return nodes_.back();
        const auto it = std::lower_bound(nodes_.begin(), nodes_.end(), s,
            [](const Node& node, double d) { return node.s < d; });
        const auto& a = *(it - 1);
        const auto& b = *it;
        const double t = (s - a.s) / (b.s - a.s);
        Point p{};
        for (size_t i = 0; i < 3; ++i) p[i] = std::lerp(a.point[i], b.point[i], t);
        // On a long straight hold cruise speed until the actual braking point.
        const double speed2 = a.speed2 > b.speed2 ? std::min(a.speed2, BrakeLimit(b, s))
                                                 : std::lerp(a.speed2, b.speed2, t);
        return {p, s, speed2};
    }

    double Project(Point p, double& yaw) const {
        double score = std::numeric_limits<double>::infinity(), nearest = 0;
        size_t segment = 1;
        for (size_t i = 1; i < nodes_.size(); ++i) {
            const auto& a = nodes_[i - 1];
            const auto& b = nodes_[i];
            const double dx = b.point[0] - a.point[0], dy = b.point[1] - a.point[1];
            const double x = p[0] - a.point[0], y = p[1] - a.point[1];
            const double t = std::clamp((x * dx + y * dy) / (dx * dx + dy * dy), 0., 1.);
            const double s = std::lerp(a.s, b.s, t);
            const double ex = x - t * dx, ey = y - t * dy;
            const double ez = p[2] - std::lerp(a.point[2], b.point[2], t);
            double d2 = ex * ex + ey * ey + ez * ez;
            // Prefer the same branch at crossings and overlapping endpoints.
            if (progress_ >= 0) {
                const double delta = std::abs(s - progress_);
                if ((loop_ ? std::min(delta, Length() - delta) : delta) > 5000)
                    d2 += 500 * 500;
            }
            if (d2 < score) {
                score = d2;
                nearest = s;
                segment = i;
            }
        }
        const auto& a = nodes_[segment - 1].point;
        const auto& b = nodes_[segment].point;
        yaw = std::atan2(b[1] - a[1], b[0] - a[0]) * 180 / std::numbers::pi;
        return nearest;
    }

    std::vector<Node> nodes_;
    double progress_{-1};
    bool loop_{}, push_{};
};

}  // namespace auto_drive
