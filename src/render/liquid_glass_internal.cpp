#include "liquid_glass_internal.hpp"

#include <algorithm>
#include <cmath>

// Bytecode compiled from src/ui/shaders by fxc at build time. Both hosts draw
// with it: D3D12 accepts the same shader model 5.0 bytecode D3D11 does.
#include "anomaly/shaders/kGlassBlurPs.h"
#include "anomaly/shaders/kGlassDownsamplePs.h"
#include "anomaly/shaders/kGlassFullScreenVs.h"
#include "anomaly/shaders/kGlassSurfacePs.h"
#include "anomaly/shaders/kGlassSurfaceVs.h"

namespace anomaly::glass::detail {

constinit const std::span<const BYTE> full_screen_vs{kGlassFullScreenVs};
constinit const std::span<const BYTE> surface_vs{kGlassSurfaceVs};
constinit const std::span<const BYTE> downsample_ps{kGlassDownsamplePs};
constinit const std::span<const BYTE> blur_ps{kGlassBlurPs};
constinit const std::span<const BYTE> surface_ps{kGlassSurfacePs};

namespace {

// Project the destination's pixel edges into the source texture. Keep the viewport and
// UVs at their original sizes, including for odd dimensions. Only the scissor changes.
RECT PixelBounds(const ImRect& area, const Extent from, const Extent to,
    const float border_x = 0.0f, const float border_y = 0.0f) noexcept {
    if (area.Min.x >= area.Max.x || area.Min.y >= area.Max.y) return {};
    const float sx = static_cast<float>(to.width) / static_cast<float>(from.width);
    const float sy = static_cast<float>(to.height) / static_cast<float>(from.height);
    const auto pixel = [](const float value, const UINT limit) {
        return static_cast<LONG>(std::clamp(value, 0.0f, static_cast<float>(limit)));
    };
    return {pixel(std::floor(area.Min.x * sx - border_x), to.width),
        pixel(std::floor(area.Min.y * sy - border_y), to.height),
        pixel(std::ceil(area.Max.x * sx + border_x), to.width),
        pixel(std::ceil(area.Max.y * sy + border_y), to.height)};
}

}  // namespace

CapturePlan PlanCapture(const Command& command, const Extent full, const Extent half,
    const Extent quarter) noexcept {
    CapturePlan plan;
    const Extent sizes[LevelCount]{full, half, half, quarter, quarter};
    plan.count = command.blur ? (command.deep ? std::size(kBlurPasses) : 8) : 0;
    if (!command.bounded_copy) {
        plan.copy = {0, 0, static_cast<LONG>(full.width), static_cast<LONG>(full.height)};
        for (std::size_t i = 0; i < plan.count; ++i) {
            const Extent target = sizes[kBlurPasses[i].target];
            plan.passes[i] = {0, 0, static_cast<LONG>(target.width), static_cast<LONG>(target.height)};
        }
        return plan;
    }
    RECT needed[LevelCount]{};
    needed[Sharp] = PixelBounds(command.sampled_region, full, full);
    if (plan.count) {
        // The surface shader samples each level with a bilinear sampler.
        needed[Half] = PixelBounds(command.blurred_region, full, half, 1, 1);
        needed[Quarter] = PixelBounds(command.blurred_region, full, quarter, 1, 1);
    }
    for (std::size_t i = plan.count; i-- > 0;) {
        const BlurPass& pass = kBlurPasses[i];
        const RECT region = needed[pass.target];
        plan.passes[i] = region;
        needed[pass.target] = {}; // An earlier write to this ping-pong level has different readers.
        if (!HasPixels(region)) continue;
        // ps_down samples +/-1 texel on both axes. ps_blur's outermost sample is
        // 3.23077 * spread on one axis. Include the footprint of linear filtering.
        constexpr float outer_tap = 3.231f;
        const float x = pass.spread ? outer_tap * pass.spread * pass.dx : 1.0f;
        const float y = pass.spread ? outer_tap * pass.spread * pass.dy : 1.0f;
        const RECT reads = PixelBounds(ImRect(static_cast<float>(region.left), static_cast<float>(region.top),
            static_cast<float>(region.right), static_cast<float>(region.bottom)),
            sizes[pass.target], sizes[pass.source], x + 1.0f, y + 1.0f);
        UnionRect(&needed[pass.source], &needed[pass.source], &reads);
    }
    plan.copy = needed[Sharp];
    return plan;
}

}  // namespace anomaly::glass::detail
