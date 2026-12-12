#pragma once
#include <cstdint>

namespace volleyball {
struct ScorePlan {
    std::int32_t local_points{};
    std::int32_t opponent_points{};
};
constexpr bool PlanScores(std::int32_t team, std::int32_t local,
                          std::int32_t opponent, std::int32_t target,
                          ScorePlan& plan) noexcept {
    plan = {};
    if ((team != 0 && team != 1) || local < 0 || local >= 7 ||
        opponent < 0 || opponent > 4 || target < opponent || target > 4) return false;
    plan = {7 - local, target - opponent};
    return true;
}
}
