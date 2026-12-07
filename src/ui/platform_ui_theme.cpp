#include "anomaly/platform_ui_theme.hpp"

#include "anomaly/liquid_glass.hpp"

#include <imgui.h>

#include "platform_ui_gb2312.hpp"

#include <array>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <string_view>
#include <vector>
#include <atomic>

namespace ue5mem {
namespace {

constexpr PlatformUiColor Color(
    const float red, const float green, const float blue, const float alpha = 1.0f) {
    return {red, green, blue, alpha};
}

constexpr PlatformUiThemeColors kMoss{
    Color(0.949f, 0.957f, 0.965f), Color(0.451f, 0.490f, 0.533f),
    Color(0.078f, 0.090f, 0.102f), Color(0.106f, 0.125f, 0.145f),
    Color(0.137f, 0.165f, 0.192f), Color(0.204f, 0.235f, 0.271f),
    Color(0.106f, 0.125f, 0.145f), Color(0.137f, 0.165f, 0.192f),
    Color(0.150f, 0.180f, 0.208f), Color(0.106f, 0.125f, 0.145f),
    Color(0.137f, 0.165f, 0.192f), Color(0.180f, 0.260f, 0.255f),
    Color(0.345f, 0.718f, 0.647f), Color(0.415f, 0.773f, 0.706f),
    Color(0.290f, 0.635f, 0.570f), Color(0.345f, 0.718f, 0.647f, 0.16f),
    Color(0.380f, 0.788f, 0.545f), Color(0.882f, 0.675f, 0.322f),
    Color(0.898f, 0.435f, 0.447f), Color(0.431f, 0.659f, 0.996f),
    Color(0.063f, 0.129f, 0.122f), Color(0.063f, 0.075f, 0.090f),
    Color(0.086f, 0.102f, 0.118f), Color(0.090f, 0.106f, 0.122f),
    Color(0.118f, 0.141f, 0.165f), Color(0.125f, 0.149f, 0.173f),
    Color(0.094f, 0.114f, 0.133f), Color(0.298f, 0.337f, 0.380f),
    Color(0.851f, 0.973f, 0.945f), Color(0.125f, 0.149f, 0.173f),
    Color(0.306f, 0.349f, 0.396f), Color(0.118f, 0.141f, 0.165f, 0.98f),
};

constexpr PlatformUiThemeColors kAurora{
    Color(0.925f, 0.957f, 1.000f), Color(0.560f, 0.650f, 0.760f),
    Color(0.055f, 0.078f, 0.130f), Color(0.075f, 0.106f, 0.170f),
    Color(0.110f, 0.150f, 0.230f), Color(0.200f, 0.290f, 0.420f),
    Color(0.075f, 0.106f, 0.170f), Color(0.110f, 0.150f, 0.230f),
    Color(0.130f, 0.200f, 0.300f), Color(0.075f, 0.106f, 0.170f),
    Color(0.110f, 0.150f, 0.230f), Color(0.100f, 0.300f, 0.400f),
    Color(0.380f, 0.780f, 0.960f), Color(0.550f, 0.860f, 1.000f),
    Color(0.250f, 0.640f, 0.900f), Color(0.380f, 0.780f, 0.960f, 0.16f),
    Color(0.350f, 0.880f, 0.780f), Color(0.980f, 0.750f, 0.250f),
    Color(0.980f, 0.420f, 0.520f), Color(0.550f, 0.700f, 1.000f),
    Color(0.030f, 0.100f, 0.160f), Color(0.035f, 0.055f, 0.100f),
    Color(0.060f, 0.090f, 0.150f), Color(0.080f, 0.120f, 0.190f),
    Color(0.100f, 0.140f, 0.220f), Color(0.120f, 0.180f, 0.270f),
    Color(0.080f, 0.120f, 0.180f), Color(0.290f, 0.400f, 0.530f),
    Color(0.900f, 0.980f, 1.000f), Color(0.100f, 0.140f, 0.220f),
    Color(0.300f, 0.420f, 0.580f), Color(0.070f, 0.110f, 0.170f, 0.98f),
};

constexpr PlatformUiThemeColors kEmber{
    Color(1.000f, 0.950f, 0.910f), Color(0.710f, 0.630f, 0.580f),
    Color(0.090f, 0.065f, 0.050f), Color(0.140f, 0.090f, 0.070f),
    Color(0.210f, 0.130f, 0.100f), Color(0.320f, 0.220f, 0.170f),
    Color(0.140f, 0.090f, 0.070f), Color(0.210f, 0.130f, 0.100f),
    Color(0.250f, 0.150f, 0.110f), Color(0.140f, 0.090f, 0.070f),
    Color(0.210f, 0.130f, 0.100f), Color(0.360f, 0.190f, 0.130f),
    Color(0.940f, 0.480f, 0.320f), Color(1.000f, 0.620f, 0.450f),
    Color(0.780f, 0.300f, 0.200f), Color(0.940f, 0.480f, 0.320f, 0.16f),
    Color(0.400f, 0.820f, 0.630f), Color(0.960f, 0.730f, 0.350f),
    Color(1.000f, 0.400f, 0.380f), Color(0.550f, 0.700f, 0.930f),
    Color(0.170f, 0.060f, 0.030f), Color(0.065f, 0.045f, 0.035f),
    Color(0.120f, 0.075f, 0.060f), Color(0.160f, 0.100f, 0.080f),
    Color(0.190f, 0.120f, 0.095f), Color(0.230f, 0.140f, 0.105f),
    Color(0.150f, 0.090f, 0.070f), Color(0.430f, 0.300f, 0.240f),
    Color(0.990f, 0.910f, 0.860f), Color(0.170f, 0.110f, 0.085f),
    Color(0.450f, 0.300f, 0.230f), Color(0.150f, 0.095f, 0.075f, 0.98f),
};

constexpr PlatformUiThemeColors kPaper{
    Color(0.110f, 0.160f, 0.230f), Color(0.350f, 0.420f, 0.510f),
    Color(0.940f, 0.960f, 0.980f), Color(1.000f, 1.000f, 1.000f),
    Color(1.000f, 1.000f, 1.000f), Color(0.760f, 0.810f, 0.880f),
    Color(0.970f, 0.980f, 1.000f), Color(0.900f, 0.940f, 0.990f),
    Color(0.840f, 0.900f, 0.980f), Color(0.910f, 0.940f, 0.980f),
    Color(0.850f, 0.900f, 0.970f), Color(0.790f, 0.860f, 0.950f),
    Color(0.140f, 0.390f, 0.860f), Color(0.220f, 0.490f, 0.950f),
    Color(0.100f, 0.310f, 0.730f), Color(0.140f, 0.390f, 0.860f, 0.14f),
    Color(0.120f, 0.620f, 0.420f), Color(0.780f, 0.480f, 0.050f),
    Color(0.780f, 0.190f, 0.230f), Color(0.160f, 0.400f, 0.760f),
    Color(1.000f, 1.000f, 1.000f), Color(0.880f, 0.920f, 0.970f),
    Color(0.900f, 0.940f, 0.980f), Color(0.940f, 0.960f, 0.990f),
    Color(0.980f, 0.990f, 1.000f), Color(0.910f, 0.950f, 1.000f),
    Color(0.820f, 0.870f, 0.930f), Color(0.610f, 0.680f, 0.780f),
    Color(1.000f, 1.000f, 1.000f), Color(0.900f, 0.930f, 0.980f),
    Color(0.600f, 0.680f, 0.800f), Color(0.960f, 0.970f, 1.000f, 0.98f),
};

constexpr PlatformUiThemeColors kAnomalyHub{
    Color(0.950f, 0.950f, 0.950f), Color(0.700f, 0.700f, 0.700f),
    Color(0.106f, 0.106f, 0.106f), Color(0.161f, 0.161f, 0.161f),
    Color(0.161f, 0.161f, 0.161f), Color(0.350f, 0.350f, 0.350f),
    Color(0.161f, 0.161f, 0.161f), Color(0.161f, 0.161f, 0.161f),
    Color(0.161f, 0.161f, 0.161f), Color(0.161f, 0.161f, 0.161f),
    Color(0.161f, 0.161f, 0.161f), Color(0.161f, 0.161f, 0.161f),
    Color(1.000f, 0.639f, 0.102f), Color(1.000f, 0.725f, 0.302f),
    Color(0.820f, 0.420f, 0.020f), Color(1.000f, 0.639f, 0.102f, 0.16f),
    Color(0.360f, 0.820f, 0.560f), Color(1.000f, 0.639f, 0.102f),
    Color(0.940f, 0.320f, 0.300f), Color(0.420f, 0.660f, 0.960f),
    Color(0.106f, 0.106f, 0.106f), Color(0.106f, 0.106f, 0.106f),
    Color(0.161f, 0.161f, 0.161f), Color(0.161f, 0.161f, 0.161f),
    Color(0.161f, 0.161f, 0.161f), Color(0.161f, 0.161f, 0.161f),
    Color(0.106f, 0.106f, 0.106f), Color(0.350f, 0.350f, 0.350f),
    Color(1.000f, 0.930f, 0.800f), Color(0.161f, 0.161f, 0.161f),
    Color(0.350f, 0.350f, 0.350f), Color(0.161f, 0.161f, 0.161f, 0.98f),
};

// Naiwa (奶蛙) is a light, warm palette: the window surface is the cream
// #ffeeba and the accent is the saturated #fcce44 used by buttons, selection
// and focus. Text stays a dark cocoa so it keeps contrast on every cream tone.
constexpr PlatformUiThemeColors kNaiwa{
    Color(0.290f, 0.227f, 0.071f), Color(0.541f, 0.455f, 0.251f),
    Color(1.000f, 0.933f, 0.729f), Color(1.000f, 0.965f, 0.847f),
    Color(1.000f, 0.973f, 0.886f), Color(0.863f, 0.725f, 0.392f),
    Color(1.000f, 0.965f, 0.847f), Color(1.000f, 0.925f, 0.690f),
    Color(1.000f, 0.901f, 0.593f), Color(1.000f, 0.937f, 0.769f),
    Color(1.000f, 0.890f, 0.564f), Color(1.000f, 0.855f, 0.418f),
    Color(0.988f, 0.808f, 0.267f), Color(1.000f, 0.867f, 0.431f),
    Color(0.910f, 0.706f, 0.141f), Color(0.988f, 0.808f, 0.267f, 0.16f),
    Color(0.298f, 0.686f, 0.416f), Color(0.910f, 0.569f, 0.165f),
    Color(0.851f, 0.325f, 0.310f), Color(0.290f, 0.565f, 0.851f),
    Color(0.227f, 0.173f, 0.031f), Color(1.000f, 0.890f, 0.627f),
    Color(1.000f, 0.910f, 0.682f), Color(1.000f, 0.945f, 0.788f),
    Color(1.000f, 0.965f, 0.847f), Color(0.929f, 0.891f, 0.769f),
    Color(0.941f, 0.863f, 0.682f), Color(0.863f, 0.725f, 0.392f),
    Color(0.290f, 0.227f, 0.071f), Color(1.000f, 0.965f, 0.847f),
    Color(0.863f, 0.725f, 0.392f), Color(1.000f, 0.973f, 0.886f, 0.98f),
};

constexpr PlatformUiColor MixColor(
    const PlatformUiColor& from, const PlatformUiColor& to, const float amount) noexcept {
    return Color(
        from.red + (to.red - from.red) * amount,
        from.green + (to.green - from.green) * amount,
        from.blue + (to.blue - from.blue) * amount,
        from.alpha + (to.alpha - from.alpha) * amount);
}

PlatformUiThemeColors BuildCustomTheme(const PlatformUiCustomColors& colors) noexcept {
    PlatformUiThemeColors theme = kAnomalyHub;
    theme.text = colors.text;
    theme.text_muted = MixColor(colors.child_background, colors.text, 0.62f);
    theme.window_background = colors.window_background;
    theme.child_background = colors.child_background;
    theme.popup_background = colors.child_background;
    theme.border = colors.border;
    theme.frame = colors.child_background;
    theme.frame_hovered = MixColor(colors.child_background, colors.accent, 0.12f);
    theme.frame_active = MixColor(colors.child_background, colors.accent, 0.22f);
    theme.button = colors.child_background;
    theme.button_hovered = MixColor(colors.child_background, colors.accent, 0.12f);
    theme.button_active = MixColor(colors.child_background, colors.accent, 0.22f);
    theme.accent = colors.accent;
    theme.accent_hovered = MixColor(colors.accent, Color(1.0f, 1.0f, 1.0f), 0.18f);
    theme.accent_active = MixColor(colors.accent, Color(0.0f, 0.0f, 0.0f), 0.18f);
    theme.accent_soft = Color(colors.accent.red, colors.accent.green, colors.accent.blue, 0.16f);
    const float accent_luminance = 0.2126f * colors.accent.red +
        0.7152f * colors.accent.green + 0.0722f * colors.accent.blue;
    theme.inverse_text = accent_luminance >= 0.58f
        ? Color(0.06f, 0.06f, 0.06f) : Color(0.96f, 0.96f, 0.96f);
    theme.navigation_background = colors.window_background;
    theme.header_background = colors.child_background;
    theme.toolbar_background = colors.child_background;
    theme.panel_background = colors.child_background;
    theme.row_hovered = MixColor(colors.child_background, colors.text, 0.08f);
    theme.toggle_off = colors.window_background;
    theme.toggle_off_border = colors.border;
    theme.toggle_on_knob = colors.text;
    theme.icon_fill = colors.child_background;
    theme.icon_border = colors.border;
    theme.toast_background = Color(colors.child_background.red,
        colors.child_background.green, colors.child_background.blue, 0.98f);
    return theme;
}

PlatformUiCustomColors g_platform_ui_custom_colors;
PlatformUiThemeColors g_platform_ui_custom_theme =
    BuildCustomTheme(g_platform_ui_custom_colors);
std::atomic<PlatformUiPalette> g_platform_ui_palette{PlatformUiPalette::Naiwa};
std::atomic<float> g_platform_ui_surface_alpha{1.0f};
PlatformUiThemeColors g_platform_ui_surface_theme = kAnomalyHub;

const PlatformUiThemeColors& BasePlatformUiTheme() noexcept {
    switch (g_platform_ui_palette.load(std::memory_order_relaxed)) {
    case PlatformUiPalette::Aurora: return kAurora;
    case PlatformUiPalette::Ember: return kEmber;
    case PlatformUiPalette::Paper: return kPaper;
    case PlatformUiPalette::AnomalyHub: return kAnomalyHub;
    case PlatformUiPalette::Naiwa: return kNaiwa;
    case PlatformUiPalette::Custom: return g_platform_ui_custom_theme;
    case PlatformUiPalette::Moss: return kMoss;
    }
    return kNaiwa;
}

constexpr PlatformUiColor WithAlpha(
    const PlatformUiColor& color, const float alpha) noexcept {
    return {color.red, color.green, color.blue, color.alpha * alpha};
}

// A themed background image is painted first inside the shell window, followed
// by a single translucent veil of the surface color, the stickers, and finally
// the shell's own content. The host draws that one veil itself, below the
// stickers, so it is the veil -- not the panels -- that surfaceOpacity dims.
//
// That emptiness is the point: a panel that painted its own fill would land on
// top of the stickers, which sit between the veil and the content. Scaling these
// alphas instead of zeroing them does exactly that, which is why they stay empty
// and the veil carries the whole setting. Tokens that fill a control -- buttons,
// frames, toggles, icons, toasts, borders -- and popups keep their full opacity,
// so a label, a button or an open dropdown stays readable over a sticker.
void RefreshSurfaceTheme() noexcept {
    PlatformUiThemeColors theme = BasePlatformUiTheme();
    // The panel fills stay empty at every surface opacity, including 1.0. Restoring
    // them at 1.0 looked harmless but was not: panels are painted above the
    // stickers, so the slider's last step -- the one value that reaches 1.0 -- put an
    // opaque fill straight over the artwork, while 99% left it in plain sight. The
    // solid body a window needs comes from the veil the host paints under the
    // stickers, which is opaque whenever no wallpaper is being revealed.
    theme.window_background.alpha = 0.0f;
    theme.child_background.alpha = 0.0f;
    theme.navigation_background.alpha = 0.0f;
    theme.header_background.alpha = 0.0f;
    theme.toolbar_background.alpha = 0.0f;
    theme.panel_background.alpha = 0.0f;
    g_platform_ui_surface_theme = theme;
}

constexpr float kPlatformFontSizePixels = 13.0f;
// The host's bake ladder. In-game windows draw plugin text and localized documents at
// whatever interface scale the user picked, so the host bakes every size it can select
// and this set is not a memory knob for it. A surface with a fixed type scale passes
// its own PlatformUiFontBake instead (the launcher bakes one size), which is where the
// launcher's font memory was spent: each baked size keeps its own copy of the CJK
// source file and its own slice of the atlas.
constexpr std::array kPlatformFontBakeScales{
    1.00f, 1.25f, 1.50f, 1.75f, 2.00f};
constexpr std::string_view kPlatformFontNamePrefix{"Anomaly host "};

// The sizes actually baked by the last ConfigurePlatformUiFontAtlas call: a surface
// that bakes one size must still be able to select it by name.
std::vector<float> g_platform_font_bake_scales{
    kPlatformFontBakeScales.begin(), kPlatformFontBakeScales.end()};

std::vector<unsigned char> LoadFontBytes(const std::filesystem::path& path) noexcept {
    try {
        std::ifstream input(path, std::ios::binary);
        if (!input) return {};
        const std::istreambuf_iterator<char> first(input);
        const std::istreambuf_iterator<char> last;
        std::vector<unsigned char> bytes(first, last);
        if (bytes.empty() ||
            bytes.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) {
            return {};
        }
        return bytes;
    } catch (...) {
        return {};
    }
}

// ImGui copies any source it does not own into an atlas-owned block, so the bytes
// on the caller's side are only borrowed for the duration of the call.
ImFont* AddBorrowedFontFromMemory(
    ImFontAtlas& atlas,
    const std::vector<unsigned char>& bytes,
    const float size_pixels,
    ImFontConfig configuration,
    const ImWchar* glyph_ranges) noexcept {
    try {
        configuration.FontDataOwnedByAtlas = false;
        return atlas.AddFontFromMemoryTTF(const_cast<unsigned char*>(bytes.data()),
            static_cast<int>(bytes.size()), size_pixels, &configuration, glyph_ranges);
    } catch (...) {
        return nullptr;
    }
}

void SetPlatformFontName(ImFontConfig& configuration, const float scale) noexcept {
    std::snprintf(configuration.Name, std::size(configuration.Name), "%.*s%.2f",
        static_cast<int>(kPlatformFontNamePrefix.size()), kPlatformFontNamePrefix.data(), scale);
}

bool IsPlatformFont(const ImFont& font, const float scale) noexcept {
    char expected[40]{};
    std::snprintf(expected, std::size(expected), "%.*s%.2f",
        static_cast<int>(kPlatformFontNamePrefix.size()), kPlatformFontNamePrefix.data(), scale);
    return std::strcmp(font.GetDebugName(), expected) == 0;
}

const ImWchar* PlatformChineseGlyphRanges(
    ImFontAtlas& atlas, const bool symbol_blocks) noexcept {
    // Host and plugin windows draw localized text with the default font. Bake
    // every GB2312 ideograph plus the symbol blocks below so characters outside
    // ImGui's common 2500 glyphs do not render as the missing-glyph '?'.
    //
    // GB2312 carries the simplified orthography only, so text spelled the
    // traditional way falls outside the table: a game directory named with
    // U+7570 U+74B0 bakes neither character and the launcher draws its path as
    // '??'. Name both spellings explicitly so either one renders; the simplified
    // pair (U+5F02 U+73AF) is already in the table and costs nothing to repeat.
    //
    // ImGui's own range set stops at general punctuation (U+2000-U+206F) and the
    // ideograph table below covers no symbol row, so every arrow (U+2192), check
    // mark (U+2713) and enclosed numeral (U+2460) that shipped plugin text draws
    // fell outside all baked ranges and rendered as '?'. Bake the blocks that text
    // draws from. A block costs the range walk, not the atlas: the atlas build
    // skips codepoints the font has no glyph for, so wide blocks stay cheap.
    //
    // Only a surface that draws text it does not author takes them. The launcher
    // bakes the strings it writes itself and stays on general punctuation, so its
    // single-size atlas is exactly the atlas it had before these blocks existed.
    static constexpr ImWchar kAdditionalIdeographs[] = {0x5F02, 0x73AF, 0x7570, 0x74B0};
    static constexpr ImWchar kAdditionalSymbolBlocks[] = {
        0x2000, 0x206F,  // General Punctuation
        0x2190, 0x21FF,  // Arrows: arrow left/right, left-right arrow, double arrow
        0x2460, 0x24FF,  // Enclosed Alphanumerics: circled digits
        0x2500, 0x257F,  // Box Drawing: horizontal rules inside section headers
        0x25A0, 0x25FF,  // Geometric Shapes: solid/hollow circle and square, triangle
        0x2600, 0x26FF,  // Miscellaneous Symbols: filled/hollow star, heart
        0x2700, 0x27BF,  // Dingbats: check and cross marks
        0,
    };
    static constexpr ImWchar kGeneralPunctuation[] = {0x2000, 0x206F, 0};
    // ImGui reads a source's glyph ranges when it builds the atlas, so both lists have
    // to outlive the call: each surface resolves the one its bake asks for.
    static ImVector<ImWchar> host_text_ranges;
    static ImVector<ImWchar> own_text_ranges;
    ImVector<ImWchar>& ranges = symbol_blocks ? host_text_ranges : own_text_ranges;
    if (ranges.empty()) {
        ImFontGlyphRangesBuilder builder;
        builder.AddRanges(atlas.GetGlyphRangesChineseSimplifiedCommon());
        builder.AddRanges(symbol_blocks ? kAdditionalSymbolBlocks : kGeneralPunctuation);
        ImWchar codepoint = 0x4E00;
        for (const ImWchar offset : kGb2312IdeographOffsets) {
            codepoint = static_cast<ImWchar>(codepoint + offset);
            builder.AddChar(codepoint);
        }
        for (const ImWchar ideograph : kAdditionalIdeographs) {
            builder.AddChar(ideograph);
        }
        builder.BuildRanges(&ranges);
    }
    return ranges.Data;
}

// ImGui reads a source's glyph ranges when it builds the atlas, not when the font is
// added, so the list has to outlive this call. Only the next configure replaces it, and
// that clears the atlas sources pointing at it first.
const ImWchar* PlatformIconGlyphRanges(const std::span<const char32_t> icons) noexcept {
    static constexpr ImWchar kFullRange[] = {0xE700, 0xF8FF, 0};
    if (icons.empty()) return kFullRange;
    static ImVector<ImWchar> ranges;
    std::vector<ImWchar> glyphs;
    glyphs.reserve(icons.size());
    for (const char32_t glyph : icons) {
        if (glyph > 0 && glyph <= 0xFFFF) glyphs.push_back(static_cast<ImWchar>(glyph));
    }
    std::sort(glyphs.begin(), glyphs.end());
    glyphs.erase(std::unique(glyphs.begin(), glyphs.end()), glyphs.end());
    ranges.clear();
    for (const ImWchar glyph : glyphs) {
        ranges.push_back(glyph);
        ranges.push_back(glyph);
    }
    ranges.push_back(0);
    return ranges.Data;
}

}  // namespace

void SetPlatformUiPalette(const PlatformUiPalette palette) noexcept {
    g_platform_ui_palette.store(palette, std::memory_order_relaxed);
    RefreshSurfaceTheme();
}

PlatformUiPalette GetPlatformUiPalette() noexcept {
    return g_platform_ui_palette.load(std::memory_order_relaxed);
}

void SetPlatformUiCustomColors(const PlatformUiCustomColors& colors) noexcept {
    g_platform_ui_custom_colors = colors;
    g_platform_ui_custom_theme = BuildCustomTheme(colors);
    RefreshSurfaceTheme();
}

const PlatformUiCustomColors& GetPlatformUiCustomColors() noexcept {
    return g_platform_ui_custom_colors;
}

void SetPlatformUiSurfaceAlpha(const float alpha) noexcept {
    const float clamped = std::isfinite(alpha)
        ? std::clamp(alpha, kPlatformUiSurfaceAlphaMinimum, 1.0f) : 1.0f;
    g_platform_ui_surface_alpha.store(clamped, std::memory_order_relaxed);
    RefreshSurfaceTheme();
}

float GetPlatformUiSurfaceAlpha() noexcept {
    return g_platform_ui_surface_alpha.load(std::memory_order_relaxed);
}

PlatformUiColor PlatformUiSurfaceColor() noexcept {
    return BasePlatformUiTheme().window_background;
}

const PlatformUiThemeColors& PlatformUiTheme() noexcept {
    return g_platform_ui_surface_theme;
}

PlatformUiPalette ParsePlatformUiPalette(const std::string_view value) noexcept {
    // Every name ToString writes has a branch here: a name that round-trips to the
    // fallback would silently wear Naiwa instead of the palette that was stored.
    if (value == "moss") return PlatformUiPalette::Moss;
    if (value == "aurora") return PlatformUiPalette::Aurora;
    if (value == "ember") return PlatformUiPalette::Ember;
    if (value == "paper") return PlatformUiPalette::Paper;
    if (value == "anomalyhub") return PlatformUiPalette::AnomalyHub;
    if (value == "naiwa") return PlatformUiPalette::Naiwa;
    if (value == "custom") return PlatformUiPalette::Custom;
    // An unknown name falls back to the preset the shell ships wearing, not to the
    // palette the settings were once written against.
    return PlatformUiPalette::Naiwa;
}

std::string_view ToString(const PlatformUiPalette palette) noexcept {
    switch (palette) {
    case PlatformUiPalette::Aurora: return "aurora";
    case PlatformUiPalette::Ember: return "ember";
    case PlatformUiPalette::Paper: return "paper";
    case PlatformUiPalette::AnomalyHub: return "anomalyhub";
    case PlatformUiPalette::Naiwa: return "naiwa";
    case PlatformUiPalette::Custom: return "custom";
    case PlatformUiPalette::Moss: return "moss";
    }
    return "naiwa";
}

namespace {

ImVec4 ImGuiColor(const PlatformUiColor& color) noexcept {
    return {color.red, color.green, color.blue, color.alpha};
}

}  // namespace

void ApplyPlatformUiStyle() noexcept {
    ImGuiStyle& style = ImGui::GetStyle();
    style = ImGuiStyle{};
    const float scale = std::isfinite(ImGui::GetIO().FontGlobalScale) &&
            ImGui::GetIO().FontGlobalScale > 0.0f
        ? ImGui::GetIO().FontGlobalScale
        : 1.0f;
    const PlatformUiThemeColors& theme = PlatformUiTheme();
    // Liquid glass geometry: continuous, generous corners. Panels draw their
    // own material, so ImGui's child and frame borders are off and every frame
    // is a soft neutral fill derived from the text colour instead. That keeps a
    // field legible on any palette and on any glass tint without a hard outline.
    const bool glass = anomaly::glass::Active();
    style.WindowRounding = 18.0f;
    style.ChildRounding = 14.0f;
    style.FrameRounding = 9.0f;
    style.PopupRounding = 14.0f;
    style.ScrollbarRounding = 9.0f;
    style.GrabRounding = 9.0f;
    style.TabRounding = 9.0f;
    style.WindowBorderSize = glass ? 0.0f : 1.0f;
    style.PopupBorderSize = glass ? 0.0f : 1.0f;
    style.ChildBorderSize = 0.0f;
    style.FrameBorderSize = 0.0f;
    style.TabBorderSize = 0.0f;
    style.TabBarBorderSize = 1.0f;
    style.TabBarOverlineSize = 0.0f;
    style.SeparatorTextBorderSize = 1.0f;
    style.WindowPadding = ImVec2(14.0f, 14.0f);
    style.FramePadding = ImVec2(10.0f, 6.0f);
    style.ItemSpacing = ImVec2(8.0f, 7.0f);
    style.ItemInnerSpacing = ImVec2(8.0f, 5.0f);
    style.CellPadding = ImVec2(8.0f, 5.0f);
    style.IndentSpacing = 16.0f;
    style.ScrollbarSize = 10.0f;
    style.GrabMinSize = 12.0f;
    style.SelectableTextAlign = ImVec2(0.0f, 0.5f);
    const auto ink = [&theme](const float alpha) {
        return ImVec4(theme.text.red, theme.text.green, theme.text.blue, alpha);
    };
    const auto accent = [&theme](const float alpha) {
        return ImVec4(theme.accent.red, theme.accent.green, theme.accent.blue, alpha);
    };
    auto* colors = style.Colors;
    colors[ImGuiCol_Text] = ImGuiColor(theme.text);
    colors[ImGuiCol_TextDisabled] = ImGuiColor(theme.text_muted);
    colors[ImGuiCol_WindowBg] = ImGuiColor(theme.window_background);
    colors[ImGuiCol_ChildBg] = ImGuiColor(theme.child_background);
    // Popups, menus and tooltips receive a glass body from the renderer, so
    // their own fill must stay out of its way.
    colors[ImGuiCol_PopupBg] = glass
        ? ImVec4(theme.popup_background.red, theme.popup_background.green,
              theme.popup_background.blue, 0.0f)
        : ImGuiColor(theme.popup_background);
    colors[ImGuiCol_Border] = ink(0.12f);
    colors[ImGuiCol_BorderShadow] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    colors[ImGuiCol_FrameBg] = ink(0.075f);
    colors[ImGuiCol_FrameBgHovered] = ink(0.075f);
    colors[ImGuiCol_FrameBgActive] = ink(0.15f);
    colors[ImGuiCol_TitleBg] = ImGuiColor(theme.navigation_background);
    colors[ImGuiCol_TitleBgActive] = ImGuiColor(theme.window_background);
    colors[ImGuiCol_TitleBgCollapsed] = ImGuiColor(theme.navigation_background);
    colors[ImGuiCol_MenuBarBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    colors[ImGuiCol_Button] = ink(0.085f);
    colors[ImGuiCol_ButtonHovered] = ink(0.085f);
    colors[ImGuiCol_ButtonActive] = ink(0.18f);
    colors[ImGuiCol_Header] = accent(0.20f);
    // Hover never changes a background: on glass any fill under the pointer
    // reads as a shadow. Controls signal hover through their label instead.
    colors[ImGuiCol_HeaderHovered] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    colors[ImGuiCol_HeaderActive] = accent(0.30f);
    colors[ImGuiCol_CheckMark] = ImGuiColor(theme.accent);
    colors[ImGuiCol_SliderGrab] = ImGuiColor(theme.accent);
    colors[ImGuiCol_SliderGrabActive] = ImGuiColor(theme.accent_active);
    colors[ImGuiCol_Separator] = ink(0.10f);
    colors[ImGuiCol_SeparatorHovered] = accent(0.55f);
    colors[ImGuiCol_SeparatorActive] = accent(0.85f);
    colors[ImGuiCol_ScrollbarBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    colors[ImGuiCol_ScrollbarGrab] = ink(0.20f);
    colors[ImGuiCol_ScrollbarGrabHovered] = ink(0.30f);
    colors[ImGuiCol_ScrollbarGrabActive] = ink(0.40f);
    colors[ImGuiCol_ResizeGrip] = accent(0.0f);
    colors[ImGuiCol_ResizeGripHovered] = accent(0.45f);
    colors[ImGuiCol_ResizeGripActive] = accent(0.80f);
    colors[ImGuiCol_Tab] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    colors[ImGuiCol_TabHovered] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    colors[ImGuiCol_TabSelected] = ink(0.11f);
    colors[ImGuiCol_TabSelectedOverline] = ImGuiColor(theme.accent);
    colors[ImGuiCol_TabDimmed] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    colors[ImGuiCol_TabDimmedSelected] = ink(0.08f);
    colors[ImGuiCol_TableHeaderBg] = ink(0.05f);
    colors[ImGuiCol_TableBorderStrong] = ink(0.12f);
    colors[ImGuiCol_TableBorderLight] = ink(0.07f);
    colors[ImGuiCol_TableRowBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    colors[ImGuiCol_TableRowBgAlt] = ink(0.03f);
    colors[ImGuiCol_TextLink] = ImGuiColor(theme.info);
    colors[ImGuiCol_TextSelectedBg] = accent(0.32f);
    colors[ImGuiCol_NavCursor] = ImGuiColor(theme.accent);
    colors[ImGuiCol_ModalWindowDimBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.22f);
    colors[ImGuiCol_PlotLines] = ImGuiColor(theme.accent);
    colors[ImGuiCol_PlotHistogram] = ImGuiColor(theme.accent);
    style.ScaleAllSizes(scale);
}

bool ConfigurePlatformUiFontAtlas(const std::filesystem::path& runtime_root) noexcept {
    return ConfigurePlatformUiFontAtlas(runtime_root, PlatformUiFontBake{});
}

bool ConfigurePlatformUiFontAtlas(
    const std::filesystem::path& runtime_root, const PlatformUiFontBake& bake) noexcept {
    ImGuiIO& io = ImGui::GetIO();
    if (io.Fonts == nullptr) return false;
    const std::span<const float> scales = bake.scales.empty()
        ? std::span<const float>(kPlatformFontBakeScales)
        : bake.scales;
    io.FontDefault = nullptr;
    io.Fonts->Clear();
    // Drop the band of empty texture the power-of-two height adds. The host keeps it so
    // its atlas stays the texture it always was; a surface that names its own bake can
    // have the height the glyphs actually need.
    if (bake.tight_atlas) io.Fonts->Flags |= ImFontAtlasFlags_NoPowerOfTwoHeight;
    else io.Fonts->Flags &= ~ImFontAtlasFlags_NoPowerOfTwoHeight;
    // Read once for all baked sizes: the atlas makes its own copy per source anyway.
    const std::vector<unsigned char> cjk_bytes = LoadFontBytes(
        runtime_root / L"assets" / L"fonts" / L"NotoSansCJKsc-Regular.ttf");
    ImFontConfig cjk_configuration;
    const ImWchar* const icon_range = PlatformIconGlyphRanges(bake.icons);
    g_platform_font_bake_scales.assign(scales.begin(), scales.end());
    bool complete = true;
    for (const float scale : scales) {
        ImFontConfig configuration;
        configuration.OversampleH = 2;
        configuration.OversampleV = 1;
        SetPlatformFontName(configuration, scale);
        ImFont* const font = io.Fonts->AddFontFromFileTTF(
            "C:\\Windows\\Fonts\\segoeui.ttf",
            kPlatformFontSizePixels * scale, &configuration);
        if (io.FontDefault == nullptr && font != nullptr) io.FontDefault = font;
        if (font == nullptr) {
            complete = false;
            continue;
        }

        cjk_configuration = {};
        cjk_configuration.MergeMode = true;
        cjk_configuration.PixelSnapH = true;
        if (cjk_bytes.empty() ||
            AddBorrowedFontFromMemory(*io.Fonts, cjk_bytes,
                kPlatformFontSizePixels * scale, cjk_configuration,
                PlatformChineseGlyphRanges(*io.Fonts, bake.symbol_blocks)) == nullptr) {
            complete = false;
        }

        ImFontConfig icon_configuration;
        icon_configuration.MergeMode = true;
        icon_configuration.PixelSnapH = true;
        icon_configuration.GlyphOffset = ImVec2(0.0f, 2.0f * scale);
        icon_configuration.GlyphMinAdvanceX = kPlatformFontSizePixels * scale;
        if (io.Fonts->AddFontFromFileTTF(
                "C:\\Windows\\Fonts\\segmdl2.ttf", 14.0f * scale,
                &icon_configuration, icon_range) == nullptr) {
            complete = false;
        }
    }
    if (io.FontDefault == nullptr) {
        io.FontDefault = io.Fonts->AddFontDefault();
        complete = false;
    }
    return complete && ApplyPlatformUiFontScale(1.0f);
}

bool ApplyPlatformUiFontScale(const float scale) noexcept {
    if (!std::isfinite(scale) || scale <= 0.0f) return false;
    ImGuiIO& io = ImGui::GetIO();
    if (io.Fonts == nullptr) return false;
    float selected_scale = g_platform_font_bake_scales.back();
    for (const float baked_scale : g_platform_font_bake_scales) {
        if (baked_scale >= scale) {
            selected_scale = baked_scale;
            break;
        }
    }
    ImFont* selected = io.FontDefault != nullptr &&
            IsPlatformFont(*io.FontDefault, selected_scale)
        ? io.FontDefault
        : nullptr;
    if (selected == nullptr) {
        for (ImFont* const font : io.Fonts->Fonts) {
            if (font != nullptr && IsPlatformFont(*font, selected_scale)) {
                selected = font;
                break;
            }
        }
    }
    if (selected == nullptr) return false;
    const float desired_font_scale = selected->FontSize > 0.0f
        ? kPlatformFontSizePixels / selected->FontSize
        : 1.0f / selected_scale;
    if (io.FontDefault == selected &&
        std::abs(selected->Scale - desired_font_scale) <= 0.0001f &&
        std::abs(io.FontGlobalScale - scale) <= 0.0001f) {
        return true;
    }
    io.FontDefault = selected;
    selected->Scale = desired_font_scale;
    io.FontGlobalScale = scale;
    ApplyPlatformUiStyle();
    return true;
}

ImFont* PlatformUiFontForScale(const float scale) noexcept {
    if (ImGui::GetCurrentContext() == nullptr) return nullptr;
    ImGuiIO& io = ImGui::GetIO();
    if (io.Fonts == nullptr) return nullptr;
    ImFont* best = nullptr;
    ImFont* largest = nullptr;
    for (const float baked : g_platform_font_bake_scales) {
        ImFont* found = nullptr;
        for (ImFont* const font : io.Fonts->Fonts) {
            if (font != nullptr && IsPlatformFont(*font, baked)) {
                found = font;
                break;
            }
        }
        if (found == nullptr) continue;
        largest = found;
        if (best == nullptr && baked >= scale - 0.001f) best = found;
    }
    if (best != nullptr) return best;
    return largest != nullptr ? largest : io.FontDefault;
}

float PlatformUiBaseFontSize() noexcept { return kPlatformFontSizePixels; }

void ReleasePlatformUiFontAtlas(const PlatformUiFontRetention retention) noexcept {
    if (ImGui::GetCurrentContext() == nullptr) return;
    ImGuiIO& io = ImGui::GetIO();
    if (io.Fonts == nullptr) return;
    // Drops the alpha map and the RGBA32 copy the D3D backends ask ImGui for, which
    // together are five times the atlas area. The sources stay behind, so a backend
    // that re-creates the texture after a lost device rebuilds them on demand.
    io.Fonts->ClearTexData();
    if (retention != PlatformUiFontRetention::Minimal) return;
    // Also drops the font files, which are already rasterized into the uploaded
    // texture: nothing reads them again unless the atlas is rebuilt, so a caller that
    // asks for this must not rebuild it.
    io.Fonts->ClearInputData();
}

}  // namespace ue5mem
