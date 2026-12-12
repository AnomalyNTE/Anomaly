#pragma once

#include "anomaly/liquid_glass.hpp"

#include <Windows.h>

#include <array>
#include <iterator>
#include <span>

namespace anomaly::glass::detail {

// Installed once when a renderer is created. ImGui records the backend's own
// callbacks, so each command has the same identity for planning and execution.
struct RendererCallbacks {
    ImDrawCallback capture{};
    ImDrawCallback surface{};
    void (*shutdown)() noexcept{};
};

extern RendererCallbacks g_callbacks;
extern bool g_palette_tint;

extern const std::span<const BYTE> full_screen_vs;
extern const std::span<const BYTE> surface_vs;
extern const std::span<const BYTE> downsample_ps;
extern const std::span<const BYTE> blur_ps;
extern const std::span<const BYTE> surface_ps;

struct alignas(16) GlassConstants final {
    float screen[4]{};
    float rect[4]{};
    float shape[4]{};
    float tint[4]{};
    float optics[4]{};
    float light[4]{};
    float shadow[4]{};
    float extra[4]{};
    float edge[4]{};
    float sector[4]{};  // ring center, mid angle, half aperture; zero aperture = box
    float ring[4]{};    // inner radius, outer radius
};

struct alignas(16) PassConstants final {
    float texel[4]{};
    float pass[4]{};
};

enum class CommandKind : std::uint8_t { Capture, Surface };

struct Command final {
    CommandKind kind{CommandKind::Surface};
    int frame{};
    bool clip{true};
    bool blur{true};
    bool deep{false};
    GlassConstants constants;
    ImRect sampled_region;
    ImRect blurred_region;
    bool bounded_copy{};
    bool can_reuse_surface_state{};
};

// The same schedule drives both backends and the calculation of each filter's input pixels.
enum BackdropLevel : std::size_t { Sharp, Half, HalfScratch, Quarter, QuarterScratch, LevelCount };
struct BlurPass final {
    BackdropLevel source;
    BackdropLevel target;
    float dx, dy, spread;  // zero spread selects the 2x2 downsample
};
inline constexpr BlurPass kBlurPasses[]{
    {Sharp, Half, 0, 0, 0}, {Half, HalfScratch, 1, 0, 1}, {HalfScratch, Half, 0, 1, 1},
    {Half, Quarter, 0, 0, 0},
    {Quarter, QuarterScratch, 1, 0, 1.2f}, {QuarterScratch, Quarter, 0, 1, 1.2f},
    {Quarter, QuarterScratch, 1, 0, 1.8f}, {QuarterScratch, Quarter, 0, 1, 1.8f},
    {Quarter, QuarterScratch, 1, 0, 2.6f}, {QuarterScratch, Quarter, 0, 1, 2.6f},
    {Quarter, QuarterScratch, 1, 0, 3.8f}, {QuarterScratch, Quarter, 0, 1, 3.8f},
};
struct Extent final { UINT width, height; };
struct CapturePlan final {
    RECT copy{};
    std::array<RECT, std::size(kBlurPasses)> passes{};
    std::size_t count{};
};

inline bool HasPixels(const RECT& r) noexcept { return r.left < r.right && r.top < r.bottom; }

CapturePlan PlanCapture(const Command& command, Extent full, Extent half, Extent quarter) noexcept;

}  // namespace anomaly::glass::detail
