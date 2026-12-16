#pragma once
// 纯时间换算：不依赖服务与游戏数据，可单独测试。

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace time_of_day {

constexpr double kMinutesPerDay = 1440.0;
constexpr double kSecondsPerDay = 86400.0;

// 游戏把一天的时间归一化到 [0, 1)；1.0 表示次日零点并回绕为 0。
inline float NormalizedFromClock(const std::uint32_t hour, const std::uint32_t minute) noexcept {
    const double total = static_cast<double>(hour % 24u) * 60.0 +
                         static_cast<double>(minute % 60u);
    return static_cast<float>(total / kMinutesPerDay);
}

// 四舍五入到最近的分钟；越界输入（含 NaN）按零点处理。
inline void ClockFromNormalized(const double normalized, std::uint32_t& hour,
                                std::uint32_t& minute) noexcept {
    double value = normalized;
    if (!std::isfinite(value)) value = 0.0;
    value -= std::floor(value);
    long total = static_cast<long>(std::floor(value * kMinutesPerDay + 0.5)) % 1440;
    if (total < 0) total += 1440;
    hour = static_cast<std::uint32_t>(total / 60);
    minute = static_cast<std::uint32_t>(total % 60);
}

// 周长为 1 的圆上的最短距离，因此 23:59 与 00:01 相距很近。
inline double CircularDistance(const double left, const double right) noexcept {
    double distance = std::fabs(left - right);
    distance -= std::floor(distance);
    return distance > 0.5 ? 1.0 - distance : distance;
}

inline void FormatClock(const std::uint32_t hour, const std::uint32_t minute, char* text,
                        const std::size_t capacity) noexcept {
    if (text == nullptr || capacity == 0) return;
    std::snprintf(text, capacity, "%02u:%02u", hour % 24u, minute % 60u);
}

}  // 命名空间 time_of_day
