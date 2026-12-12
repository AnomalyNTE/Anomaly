#pragma once

#include <miniz.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

namespace teleport_camera {

// Periodic value noise. The two scrolling layers share one seamless alpha
// texture, generated once per plugin load without any game or mod assets.
inline std::vector<std::uint8_t> CloudTexture() {
    constexpr int side = 256;
    std::vector<std::uint8_t> rgba(side * side * 4, 255);
    auto smooth = [](double t) { return t * t * (3. - 2. * t); };
    auto lattice = [](int x, int y, int period) {
        std::uint32_t h = (x % period) * 0x9e3779b9u ^ (y % period) * 0x85ebca6bu ^ period;
        h = (h ^ (h >> 16)) * 0x7feb352du;
        h = (h ^ (h >> 15)) * 0x846ca68bu;
        return (h ^ (h >> 16)) / 4294967295.;
    };
    for (int y = 0; y < side; ++y) {
        for (int x = 0; x < side; ++x) {
            double density = 0., weight = 0.5;
            for (int grid = 4; grid <= 128; grid *= 2) {
                const double u = double(x * grid) / side, v = double(y * grid) / side;
                const int i = static_cast<int>(u), j = static_cast<int>(v);
                const double mix = smooth(u - i);
                const auto row = [&](int k) {
                    return std::lerp(lattice(i, k, grid), lattice(i + 1, k, grid), mix);
                };
                density += weight * std::lerp(row(j), row(j + 1), smooth(v - j));
                weight *= 0.54;
            }
            const double alpha = smooth(std::clamp((density - 0.49) / 0.31, 0., 1.));
            rgba[4 * (side * y + x) + 3] = static_cast<std::uint8_t>(255. * alpha);
        }
    }
    size_t length{};
    std::unique_ptr<void, decltype(&mz_free)> png(
        tdefl_write_image_to_png_file_in_memory(rgba.data(), side, side, 4, &length), mz_free);
    if (!png) return {};
    const auto* data = static_cast<const std::uint8_t*>(png.get());
    return {data, data + length};
}

} // namespace teleport_camera
