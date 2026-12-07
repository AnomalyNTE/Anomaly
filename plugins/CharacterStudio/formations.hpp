#pragma once
#include "ue.hpp"

namespace character_studio {
enum class Formation : std::uint32_t {
    back, around, diamond, front, line, columns, wall, vee, wedge, scatter,
    abreast, arrow, escort, left, right, halfback, halffront, square, cross,
    star, spiral, heart, count
};
inline bool UsesTrail(Formation formation) {
    return formation == Formation::back || (formation >= Formation::line && formation <= Formation::scatter);
}
// Local coordinates: X forward, Y sideways, in centimeters. Geometry follows
// the reference's 22 formations; these numbers are layout policy, not game offsets.
inline std::vector<Vector> FormationSlots(Formation formation, std::size_t count,
                                          double distance, double spacing) {
    constexpr double pi = 3.14159265358979323846;
    std::vector<Vector> result;
    result.reserve(count);
    const auto side = [](std::size_t i) { return i % 2 ? -1.0 : 1.0; };
    const auto back = [&](std::size_t i) -> Vector {
        constexpr std::array<Vector, 6> slots{{{0, 140, 0}, {0, -140, 0}, {180, 0, 0},
            {320, 170, 0}, {320, -170, 0}, {480, 0, 0}}};
        const auto p = i < slots.size() ? slots[i] : Vector{480 + 160.0 * (i - 5), side(i) * 150, 0};
        return {-(distance + p.x * spacing / 150), p.y * spacing / 150, 0};
    };
    if (formation == Formation::back || formation == Formation::front) {
        for (std::size_t i = 0; i < count; ++i) {
            auto p = back(i);
            if (formation == Formation::front) p.x = -p.x;
            result.push_back(p);
        }
    } else if (formation == Formation::line || formation == Formation::columns ||
               formation == Formation::wall || formation == Formation::vee ||
               formation == Formation::wedge || formation == Formation::scatter) {
        std::size_t row = 1, column = 0;
        for (std::size_t i = 0; i < count; ++i) {
            Vector p;
            if (formation == Formation::line) p = {-distance - spacing * i, 0, 0};
            else if (formation == Formation::columns)
                p = {-distance - spacing * (i / 2), side(i) * spacing * 0.6, 0};
            else if (formation == Formation::wall) {
                const auto in_row = std::min(std::size_t{5}, count - i / 5 * 5);
                p = {-distance - spacing * (i / 5),
                     (double(i % 5) - (in_row - 1) / 2.0) * spacing, 0};
            } else if (formation == Formation::vee) {
                const auto rank = i / 2;
                p = {-distance - spacing * rank, side(i) * spacing * (rank + 1), 0};
            } else if (formation == Formation::wedge) {
                if (column > row) { ++row; column = 0; }
                p = {-distance - spacing * (row - 1), (column - row / 2.0) * spacing, 0};
                ++column;
            } else {
                const auto angle = pi + (std::fmod((i + 1) * 137.5, 120.0) - 60) * pi / 180;
                const auto radius = distance + spacing * std::sqrt(double(i + 1));
                p = {radius * std::cos(angle), radius * std::sin(angle), 0};
            }
            result.push_back(p);
        }
    } else if (formation == Formation::abreast || formation == Formation::arrow ||
               formation == Formation::escort || formation == Formation::left ||
               formation == Formation::right || formation == Formation::spiral ||
               formation == Formation::heart) {
        for (std::size_t i = 0; i < count; ++i) {
            Vector p;
            if (formation == Formation::abreast)
                p = {-spacing * (i / 8), side(i % 8) * (distance + spacing * ((i % 8) / 2)), 0};
            else if (formation == Formation::arrow) {
                if (!i) p = {distance, 0, 0};
                else p = {distance - spacing * ((i + 1) / 2), side(i - 1) * spacing * ((i + 1) / 2), 0};
            } else if (formation == Formation::escort)
                p = {spacing * (0.8 - double(i / 2)), side(i) * distance, 0};
            else if (formation == Formation::left || formation == Formation::right)
                p = {spacing * (0.5 - double(i % 6)),
                    (formation == Formation::left ? 1 : -1) * (distance + spacing * (i / 6)), 0};
            else if (formation == Formation::spiral) {
                const auto angle = pi + (i + 1) * 0.9;
                const auto radius = distance + spacing * 0.3 * (i + 1);
                p = {radius * std::cos(angle), radius * std::sin(angle), 0};
            } else {
                const auto points = std::max(count, std::size_t{6});
                const auto scale = std::max(distance / 16, spacing * points / 92);
                const auto t = 2 * pi * i / points + pi;
                const auto sine = std::sin(t);
                p = {(13 * std::cos(t) - 5 * std::cos(2 * t) - 2 * std::cos(3 * t) -
                       std::cos(4 * t) + 2) * scale, -16 * sine * sine * sine * scale, 0};
            }
            result.push_back(p);
        }
    } else {
        for (std::size_t ring_index = 1; result.size() < count; ++ring_index) {
            std::vector<Vector> ring;
            const auto radius = distance + spacing * (ring_index - 1);
            if (formation == Formation::around || formation == Formation::halfback ||
                formation == Formation::halffront || formation == Formation::cross || formation == Formation::star) {
                const bool half = formation == Formation::halfback || formation == Formation::halffront;
                const auto slots = formation == Formation::around ? 6 + 4 * (ring_index - 1) :
                    half ? 5 + 3 * (ring_index - 1) : formation == Formation::cross ? 4 : 5;
                for (std::size_t i = 0; i < slots; ++i) {
                    const auto angle = half ? (formation == Formation::halfback ? pi / 2 : -pi / 2) + pi * i / (slots - 1)
                        : pi + 2 * pi * i / slots +
                            (formation == Formation::around && ring_index % 2 == 0 ? pi / slots : 0);
                    ring.push_back({radius * std::cos(angle), radius * std::sin(angle), 0});
                }
                if (half) std::stable_sort(ring.begin(), ring.end(),
                    [](Vector a, Vector b) { return std::abs(a.y) < std::abs(b.y); });
            } else if (formation == Formation::square) {
                const auto k = static_cast<int>(ring_index);
                for (int x = -k; x <= k; ++x) for (int y = -k; y <= k; ++y)
                    if (std::max(std::abs(x), std::abs(y)) == k)
                        ring.push_back({x * radius / k, y * radius / k, 0});
                std::stable_sort(ring.begin(), ring.end(), [](Vector a, Vector b) {
                    return a.x < b.x || (a.x == b.x && std::abs(a.y) < std::abs(b.y));
                });
            } else { // Diamond: evenly spaced points on |X| + |Y| = radius.
                for (unsigned quarter = 0; quarter < 4; ++quarter)
                    for (std::size_t i = 0; i < ring_index; ++i) {
                        double x = radius * (ring_index - i) / ring_index, y = radius * i / ring_index;
                        for (unsigned q = 0; q < (quarter + 2) % 4; ++q) { const auto previous = x; x = -y; y = previous; }
                        ring.push_back({x, y, 0});
                    }
            }
            const auto needed = std::min(count - result.size(), ring.size());
            for (std::size_t i = 0; i < needed; ++i) result.push_back(ring[i * ring.size() / needed]);
        }
    }
    return result;
}
} // namespace character_studio
