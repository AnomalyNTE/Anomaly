#pragma once
#include <anomaly/sdk/cpp.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <string>
#include <string_view>

namespace classic {
constexpr auto kText = ANOMALY_RGBA_V1(213, 213, 214, 255);
constexpr auto kBrandAccent = ANOMALY_RGBA_V1(236, 142, 248, 255);
constexpr auto kAccent = ANOMALY_RGBA_V1(218, 170, 255, 255);
constexpr auto kUnit = ANOMALY_RGBA_V1(189, 189, 193, 255);
struct Item {
    std::string value;
    std::string_view unit{};
    std::string_view reserve{};
    std::uint32_t color{kText};
    float valueWidth{}, unitWidth{}, extra{};
};

// A single black alpha mask, stretched to the measured row. At the reference
// size the outer 54 pixels fade out, with a one-pixel lip above and below.
constexpr int kMaskWidth = 560;
constexpr int kMaskHeight = 26;
inline const auto& Backdrop() {
    static const auto pixels = [] {
        std::array<std::uint8_t, kMaskWidth * kMaskHeight * 4> data{};
        for (int y = 0; y < kMaskHeight; ++y) {
            const float a = y == 0 ? 0.77F : y == 25 ? 1.0F : 0.52F + 0.29F * (y - 1) / 23;
            for (int x = 0; x < kMaskWidth; ++x) {
                const float fade = std::min(1.0F, std::min(x, kMaskWidth - 1 - x) / 54.0F);
                data[4 * (y * kMaskWidth + x) + 3] = std::uint8_t(255 * a * fade + 0.5F);
            }
        }
        return data;
    }();
    return pixels;
}

inline void Render(const AnomalyUiServiceV1& ui, std::span<Item> items,
                   bool brand, const AnomalyTextureServiceV1* texture, AnomalyGenerationHandleV1 mask,
                   int position, int size, int spacing, int opacity, int margin, int inset, int dpi) {
    using anomaly::sdk::StringView;
    float vw{}, vh{};
    ui.overlay_viewport_size(ui.user, &vw, &vh);
    if (!(vw > 0 && vh > 0)) return;
    const float mx = std::min(float(margin), vw * 0.15F);
    const float my = std::min(float(inset), vh * 0.25F);
    const auto groups = items.size() + (brand ? 1 : 0);
    if (!groups) return;
    auto measure = [&](std::string_view text, float pixels) {
        if (text.empty()) return 0.0F;
        float width{}, line{};
        ui.overlay_measure_text(ui.user, StringView(text), pixels, &width, &line);
        return width;
    };
    // The host sizes fonts by the ascent-to-descent distance, not by em size.
    float scale = (size / 15.0F) * (dpi / 100.0F);
    float body{}, unit{}, gap{}, space{}, width{}, height{};
    float first{}, second{}, padLeft{}, padRight{};
    for (int pass = 0; pass < 3; ++pass) {
        body = 16.5F * scale;
        unit = 11.5F * scale;
        gap = std::round(21 * scale * spacing / 100);
        space = std::round(4 * scale);
        height = std::max(1.0F, std::round(kMaskHeight * scale));
        padLeft = std::round(30 * scale);
        padRight = std::round(20 * scale);
        if (brand) {
            first = measure("Ano", body);
            second = measure("maly", body);
        }
        width = padLeft + padRight + float(groups - 1) * gap + first + second;
        for (auto& item : items) {
            item.valueWidth = measure(item.value, body);
            item.unitWidth = measure(item.unit, unit);
            item.extra = std::max(0.0F, measure(item.reserve, body) - item.valueWidth);
            width += item.valueWidth + item.extra + (item.unit.empty() ? 0 : space + item.unitWidth);
        }
        width = std::ceil(width);
        const float fit = std::min((vw - 2 * mx) / width, (vh - 2 * my) / height);
        if (fit >= 1) break;
        if (pass == 2 || body * fit < 1) return;
        scale *= fit * 0.97F;
    }
    const int col = position % 3;
    const float x = std::round(col == 0 ? mx : col == 1 ? (vw - width) / 2 : vw - width - mx);
    const float y = std::round(position < 3 ? my : vh - height - my);
    const auto alpha = std::min(255, int(std::round(opacity * 2.86F)));
    if (opacity && !(texture && mask.id && anomaly::sdk::Succeeded(texture->draw_overlay(
            texture->user, mask, x, y, width, height, ANOMALY_RGBA_V1(255, 255, 255, alpha))))) {
        ui.overlay_rect_filled(ui.user, x, y, width, height, ANOMALY_RGBA_V1(0, 0, 0, alpha * 2 / 3), 0);
    }
    float cursor = x + padLeft;
    auto label = [&](std::string_view text, float advance, std::uint32_t color, float font) {
        const float left = std::round(cursor);
        const float top = y + std::round((height - font) / 2);
        ui.overlay_text(ui.user, left + 1, top + 1, StringView(text), ANOMALY_RGBA_V1(0, 0, 0, 165), font);
        ui.overlay_text(ui.user, left, top, StringView(text), color, font);
        cursor += advance;
    };
    if (brand) {
        label("Ano", first, kText, body);
        label("maly", second, kBrandAccent, body);
    }
    bool separate = brand;
    for (const auto& item : items) {
        if (separate) cursor += gap;
        cursor += item.extra * 0.5F;
        label(item.value, item.valueWidth, item.color, body);
        if (!item.unit.empty()) {
            cursor += space;
            label(item.unit, item.unitWidth, kUnit, unit);
        }
        cursor += item.extra * 0.5F;
        separate = true;
    }
}
} // namespace classic
