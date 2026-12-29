#include "anomaly/host_ui_service.hpp"
#include "anomaly/liquid_glass.hpp"
#include "anomaly/platform_ui_theme.hpp"
#include "anomaly/thread_local_value.hpp"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cctype>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace anomaly {
namespace {

std::atomic_bool g_menus_collapsed{};
std::atomic_bool g_all_hidden{};
std::atomic_bool g_menu_state_pending{true};
std::atomic_bool g_management_expansion_requested{};
std::atomic_bool g_developer_mode{};
std::atomic_bool g_plugin_draw_suppressed{};
std::atomic<PlatformInputCapturePolicy> g_input_capture_policy{
    PlatformInputCapturePolicy::Automatic};
std::mutex g_external_url_mutex;
std::optional<std::string> g_pending_external_url;
ThreadLocalScalar<bool> g_apply_menu_state;
ThreadLocalScalar<bool> g_frame_menus_collapsed;
std::unordered_map<ImGuiID, bool> g_window_locks;

struct HostUiWindowScope {
    bool plugin_body_child_open{};
    ImGuiWindow* plugin_body_window{};
};

ThreadLocalObject<std::vector<HostUiWindowScope>> g_host_ui_window_scopes;

constexpr float kPluginWindowHeaderHeight = 42.0F;
constexpr float kPluginWindowBodyPadding = 12.0F;
constexpr float kPluginWindowActionSize = 30.0F;
constexpr float kPluginWindowActionGap = 4.0F;
constexpr float kPluginWindowActionRightInset = 12.0F;
struct PluginWindowChromeState {
    bool manually_collapsed{};
    bool host_collapsed{};
    bool pinned{};
    bool auto_fit_after_expand{};
    bool auto_fit_recovery{};
    std::uint8_t body_auto_fit_frames_x{};
    std::uint8_t body_auto_fit_frames_y{};
    ImVec2 expanded_size{};
};

std::unordered_map<ImGuiID, PluginWindowChromeState> g_plugin_window_chrome;

bool IsWindowLocked(const ImGuiID id) noexcept {
    const auto found = g_window_locks.find(id);
    return found != g_window_locks.end() && found->second;
}

bool IsPluginWindowCollapsed(const PluginWindowChromeState& state) noexcept {
    return state.manually_collapsed || state.host_collapsed;
}

bool HasPluginWindowExpandedSize(const PluginWindowChromeState& state) noexcept {
    return state.expanded_size.x > 0.0F ||
        state.expanded_size.y > kPluginWindowHeaderHeight;
}

bool PluginWindowHasPendingAutoFit(const ImGuiWindow& window) noexcept {
    return window.AutoFitFramesX > 0 || window.AutoFitFramesY > 0;
}

bool CapturePluginWindowExpandedSize(
    PluginWindowChromeState& state, const ImGuiWindow& window) noexcept {
    const bool auto_fit_x = window.AutoFitFramesX > 0;
    const bool auto_fit_y = window.AutoFitFramesY > 0;
    // A zero dimension tells ImGui to preserve auto-fit on that axis. Retain
    // fixed dimensions independently so a 360x0 request does not become 0x0.
    if (auto_fit_x) {
        state.expanded_size.x = 0.0F;
    } else if (window.SizeFull.x > 0.0F) {
        state.expanded_size.x = window.SizeFull.x;
    }
    if (auto_fit_y) {
        state.expanded_size.y = 0.0F;
    } else if (window.SizeFull.y > kPluginWindowHeaderHeight) {
        state.expanded_size.y = window.SizeFull.y;
    }
    return auto_fit_x || auto_fit_y;
}

bool PluginWindowNeedsAutoFitRecovery(const PluginWindowChromeState& state) noexcept {
    return state.auto_fit_after_expand || state.expanded_size.x <= 0.0F ||
        state.expanded_size.y <= 0.0F;
}

bool SynchronizePluginWindowHostCollapse(
    PluginWindowChromeState& state, const ImGuiWindow& window) noexcept {
    const bool was_collapsed = IsPluginWindowCollapsed(state);
    const bool host_was_collapsed = state.host_collapsed;
    state.host_collapsed =
        g_frame_menus_collapsed.Get() && !state.pinned && !IsWindowLocked(window.ID);
    const bool collapsed = IsPluginWindowCollapsed(state);
    if (!host_was_collapsed && state.host_collapsed && !state.manually_collapsed) {
        state.auto_fit_after_expand = CapturePluginWindowExpandedSize(state, window);
    }
    return was_collapsed != collapsed;
}

void SetNextPluginWindowCollapsedSize(const ImGuiWindow& window) {
    ImGui::SetNextWindowSize(
        ImVec2(window.SizeFull.x, kPluginWindowHeaderHeight), ImGuiCond_Always);
    ImGui::SetNextWindowSizeConstraints(
        ImVec2(0.0F, kPluginWindowHeaderHeight),
        ImVec2((std::numeric_limits<float>::max)(), kPluginWindowHeaderHeight));
}

void SetPluginWindowSizeFromChromeState(
    ImGuiWindow& window, PluginWindowChromeState& state) {
    if (IsPluginWindowCollapsed(state)) {
        ImGui::SetWindowSize(
            &window, ImVec2(window.SizeFull.x, kPluginWindowHeaderHeight), ImGuiCond_Always);
    } else if (HasPluginWindowExpandedSize(state) || state.auto_fit_after_expand) {
        state.auto_fit_recovery = PluginWindowNeedsAutoFitRecovery(state);
        state.auto_fit_after_expand = false;
        ImGui::SetWindowSize(&window, state.expanded_size, ImGuiCond_Always);
    }
}

void SetNextPluginWindowSizeFromChromeState(
    const ImGuiWindow& window, PluginWindowChromeState& state) {
    if (IsPluginWindowCollapsed(state)) {
        SetNextPluginWindowCollapsedSize(window);
    } else if (HasPluginWindowExpandedSize(state) || state.auto_fit_after_expand) {
        state.auto_fit_recovery = PluginWindowNeedsAutoFitRecovery(state);
        state.auto_fit_after_expand = false;
        ImGui::SetNextWindowSize(state.expanded_size, ImGuiCond_Always);
    }
}

enum class PluginWindowChromeGlyph {
    ChevronDown,
    ChevronUp,
    Pin,
    Close,
};

ImVec2 Offset(const ImVec2 value, const float x, const float y) noexcept {
    return {value.x + x, value.y + y};
}

ImU32 ToU32(const ImVec4& color) noexcept {
    return ImGui::ColorConvertFloat4ToU32(color);
}

ImVec4 ThemeColor(const PlatformUiColor& color) noexcept {
    return {color.red, color.green, color.blue, color.alpha};
}

ImVec4 ThemeColorWithAlpha(const PlatformUiColor& color, const float alpha) noexcept {
    return {color.red, color.green, color.blue, alpha};
}

const char* PluginWindowChromeGlyphText(const PluginWindowChromeGlyph glyph) noexcept {
    switch (glyph) {
    case PluginWindowChromeGlyph::ChevronDown: return "\xEE\x9C\x8D";
    case PluginWindowChromeGlyph::ChevronUp: return "\xEE\x9C\x8E";
    case PluginWindowChromeGlyph::Pin: return "\xEE\x9C\x98";
    case PluginWindowChromeGlyph::Close: return "\xEE\x9C\x91";
    }
    return "";
}

bool IsManagementShellTitle(const std::string_view title) noexcept {
    return title.find("###management-shell") != std::string_view::npos ||
        title.find(";management-shell;") != std::string_view::npos;
}

std::string EllipsizeWindowTitle(const std::string_view value, const float available) {
    if (available <= 0.0F) return {};
    if (ImGui::CalcTextSize(value.data(), value.data() + value.size()).x <= available) {
        return std::string(value);
    }
    constexpr std::string_view suffix{"..."};
    const float suffix_width =
        ImGui::CalcTextSize(suffix.data(), suffix.data() + suffix.size()).x;
    if (suffix_width > available) return {};
    const float target = available - suffix_width;
    std::size_t lo = 0U;
    std::size_t hi = value.size();
    while (lo < hi) {
        std::size_t mid = lo + (hi - lo + 1U) / 2U;
        while (mid > lo && (static_cast<unsigned char>(value[mid]) & 0xc0U) == 0x80U) {
            --mid;
        }
        if (mid == lo) {
            mid = lo + 1U;
            while (mid < hi && (static_cast<unsigned char>(value[mid]) & 0xc0U) == 0x80U) {
                ++mid;
            }
        }
        if (ImGui::CalcTextSize(value.data(), value.data() + mid).x <= target) {
            lo = mid;
        } else {
            std::size_t prev = mid - 1U;
            while (prev > lo && (static_cast<unsigned char>(value[prev]) & 0xc0U) == 0x80U) {
                --prev;
            }
            hi = prev;
        }
    }
    std::string result;
    result.reserve(lo + suffix.size());
    result.append(value.data(), lo);
    result.append(suffix);
    while (lo > 0U &&
           ImGui::CalcTextSize(result.data(), result.data() + result.size()).x > available) {
        --lo;
        while (lo > 0U && (static_cast<unsigned char>(value[lo]) & 0xc0U) == 0x80U) {
            --lo;
        }
        result.assign(value.data(), lo);
        result.append(suffix);
    }
    return result;
}

bool DrawPluginWindowChromeButton(
    ImGuiWindow& window, const ImRect& bounds, const char* const id_label,
    const PluginWindowChromeGlyph glyph, const char* const tooltip,
    const bool enabled, const bool selected = false) {
    const ImGuiID id = window.GetID(id_label);
    bool hovered{};
    bool held{};
    bool pressed{};
    if (enabled) {
        ImGui::KeepAliveID(id);
        pressed = ImGui::ButtonBehavior(bounds, id, &hovered, &held, ImGuiButtonFlags_NoNavFocus);
    } else {
        hovered = ImGui::IsMouseHoveringRect(bounds.Min, bounds.Max);
    }

    const auto& theme = PlatformUiTheme();
    const ImVec4 raised = ThemeColorWithAlpha(theme.text, 0.09F);
    const ImVec4 active = ThemeColorWithAlpha(theme.text, 0.15F);
    const ImVec4 accent = ThemeColor(theme.accent);
    const ImVec4 transparent(0.0F, 0.0F, 0.0F, 0.0F);
    static_cast<void>(raised);
    static_cast<void>(active);
    const ImVec4 background = selected ? ThemeColorWithAlpha(theme.accent, 0.16F) : transparent;
    // Hover only brightens the glyph; the glass under it never changes.
    const ImVec4 text = !enabled ? ThemeColorWithAlpha(theme.text_muted, 0.55F)
        : selected ? accent
        : hovered || held ? ThemeColor(theme.text) : ThemeColor(theme.text_muted);
    ImDrawList* const draw_list = window.DrawList;
    draw_list->AddRectFilled(bounds.Min, bounds.Max, ToU32(background), bounds.GetHeight() * 0.36F);
    const char* const glyph_text = PluginWindowChromeGlyphText(glyph);
    // Plugin content can select a CJK font, but these are host-owned icon glyphs.
    ImFont* const glyph_font = ImGui::GetIO().FontDefault;
    const float glyph_font_size = glyph_font != nullptr ? glyph_font->FontSize : ImGui::GetFontSize();
    const ImVec2 ink_center =
        glass::GlyphInkCenter(glyph_font, glyph_font_size, glyph_text);
    const ImVec2 button_center = bounds.GetCenter();
    draw_list->AddText(glyph_font, glyph_font_size,
        ImVec2(std::round(button_center.x - ink_center.x),
            std::round(button_center.y - ink_center.y)),
        ToU32(text), glyph_text);
    if (hovered && tooltip != nullptr) ImGui::SetTooltip("%s", tooltip);
    return pressed;
}

void DrawPluginWindowDragRegion(ImGuiWindow& window, const ImRect& bounds, const bool movable) {
    if (!movable || bounds.GetWidth() <= 0.0F) return;
    bool hovered{};
    bool held{};
    const ImGuiID id = window.GetID("#ANOMALY_PLUGIN_WINDOW_DRAG");
    ImGui::KeepAliveID(id);
    const bool pressed = ImGui::ButtonBehavior(
        bounds, id, &hovered, &held,
        ImGuiButtonFlags_NoNavFocus | ImGuiButtonFlags_PressedOnClick);
    if (pressed) ImGui::StartMouseMovingWindow(&window);
}

bool DrawPluginWindowChrome(
    ImGuiWindow& window, const std::string_view title, int* const open,
    const ImGuiWindowFlags flags, PluginWindowChromeState& state) {
    const ImVec2 origin = window.Pos;
    const ImVec2 size = window.Size;
    ImDrawList* const draw_list = window.DrawList;
    const ImRect header(origin, Offset(origin, size.x, kPluginWindowHeaderHeight));
    const auto& theme = PlatformUiTheme();
    const bool collapsed = IsPluginWindowCollapsed(state);
    // The window body is glass, so the header is only a hairline under the
    // title rather than a band of its own. A collapsed window has no body to
    // separate from: its whole height is the header, so the hairline would land
    // on the rounded bottom edge of the pill and read as a stray line.
    if (!collapsed) {
        draw_list->AddLine(
            Offset(origin, 14.0F, kPluginWindowHeaderHeight - 1.0F),
            Offset(origin, size.x - 14.0F, kPluginWindowHeaderHeight - 1.0F),
            ToU32(ThemeColorWithAlpha(theme.text, 0.10F)));
    }

    const float close_x = size.x - kPluginWindowActionRightInset - kPluginWindowActionSize;
    const float pin_x = close_x - kPluginWindowActionGap - kPluginWindowActionSize;
    const float collapse_x = pin_x - kPluginWindowActionGap - kPluginWindowActionSize;
    const float title_width = (std::max)(0.0F, collapse_x - 20.0F);
    const std::size_t id_marker = title.find("###");
    const std::string visible_title = EllipsizeWindowTitle(
        id_marker == std::string_view::npos ? title : title.substr(0U, id_marker), title_width);
    draw_list->AddText(Offset(origin, kPluginWindowBodyPadding, 13.0F),
        ToU32(ThemeColor(theme.text)), visible_title.c_str());

    ImGui::PushClipRect(header.Min, header.Max, true);
    DrawPluginWindowDragRegion(window,
        ImRect(origin, Offset(origin, (std::max)(0.0F, collapse_x - 4.0F), kPluginWindowHeaderHeight)),
        (flags & ImGuiWindowFlags_NoMove) == 0);
    // A host-wide collapse owns the window height until the host is expanded
    // again. Do not turn that temporary state into a persistent manual collapse.
    const bool host_collapse_owns_state = state.host_collapsed;
    const bool collapse_enabled =
        (flags & ImGuiWindowFlags_NoCollapse) == 0 && !host_collapse_owns_state;
    const char* const collapse_tooltip = (flags & ImGuiWindowFlags_NoCollapse) != 0
        ? "This window cannot be collapsed"
        : host_collapse_owns_state
        ? "Expand the host interface first"
        : IsPluginWindowCollapsed(state) ? "Expand window" : "Collapse window";
    if (DrawPluginWindowChromeButton(window,
            ImRect(Offset(origin, collapse_x, 6.0F),
                Offset(origin, collapse_x + kPluginWindowActionSize, 6.0F + kPluginWindowActionSize)),
            "#ANOMALY_PLUGIN_WINDOW_COLLAPSE",
            IsPluginWindowCollapsed(state) ? PluginWindowChromeGlyph::ChevronUp
                                           : PluginWindowChromeGlyph::ChevronDown,
            collapse_tooltip,
            collapse_enabled)) {
        const bool was_collapsed = IsPluginWindowCollapsed(state);
        if (state.manually_collapsed) {
            state.manually_collapsed = false;
        } else {
            if (!was_collapsed) {
                state.auto_fit_after_expand = CapturePluginWindowExpandedSize(state, window);
            }
            state.manually_collapsed = true;
        }
        if (was_collapsed != IsPluginWindowCollapsed(state)) {
            SetPluginWindowSizeFromChromeState(window, state);
        }
    }
    if (DrawPluginWindowChromeButton(window,
            ImRect(Offset(origin, pin_x, 6.0F),
                Offset(origin, pin_x + kPluginWindowActionSize, 6.0F + kPluginWindowActionSize)),
            "#ANOMALY_PLUGIN_WINDOW_PIN", PluginWindowChromeGlyph::Pin,
            state.pinned ? "Remove from top" : "Keep above other plugin windows", true, state.pinned)) {
        state.pinned = !state.pinned;
        if (SynchronizePluginWindowHostCollapse(state, window)) {
            SetPluginWindowSizeFromChromeState(window, state);
        }
        if (state.pinned) ImGui::FocusWindow(&window);
    }
    if (DrawPluginWindowChromeButton(window,
            ImRect(Offset(origin, close_x, 6.0F),
                Offset(origin, close_x + kPluginWindowActionSize, 6.0F + kPluginWindowActionSize)),
            "#ANOMALY_PLUGIN_WINDOW_CLOSE", PluginWindowChromeGlyph::Close,
            open != nullptr ? "Close window" : "This window cannot be closed", open != nullptr)) {
        *open = 0;
    }
    ImGui::PopClipRect();

    if (state.pinned) ImGui::BringWindowToDisplayFront(&window);
    return open == nullptr || *open != 0;
}

ImGuiWindow* CurrentHostWindow() noexcept {
    if (GImGui == nullptr) return nullptr;
    ImGuiWindow* const current = ImGui::GetCurrentWindow();
    if (current == nullptr) return nullptr;
    return current->RootWindow != nullptr ? current->RootWindow : current;
}

bool DrawWindowLockButton(ImGuiWindow& window, bool locked) {
    ImGuiContext& context = *GImGui;
    const ImGuiStyle& style = context.Style;
    const ImRect title_bar = window.TitleBarRect();
    const float size = context.FontSize;
    const ImVec2 minimum(
        title_bar.Min.x + style.FramePadding.x + size + style.ItemInnerSpacing.x,
        title_bar.Min.y + style.FramePadding.y);
    const ImRect bounds(minimum, ImVec2(minimum.x + size, minimum.y + size));
    bool hovered{};
    bool held{};
    const ImGuiID id = window.GetID("#HOST_WINDOW_LOCK");
    ImGui::PushClipRect(title_bar.Min, title_bar.Max, false);
    ImGui::KeepAliveID(id);
    const bool pressed = ImGui::ButtonBehavior(
        bounds, id, &hovered, &held,
        ImGuiButtonFlags_NoNavFocus | ImGuiButtonFlags_PressedOnClick);

    ImDrawList* draw_list = window.DrawList;
    if (hovered || held) {
        draw_list->AddRectFilled(
            bounds.Min, bounds.Max,
            ImGui::GetColorU32(held ? ImGuiCol_ButtonActive : ImGuiCol_ButtonHovered),
            style.FrameRounding);
    }
    const ImU32 color = ImGui::GetColorU32(
        locked ? ImGuiCol_CheckMark : ImGuiCol_TextDisabled);
    const float left = bounds.Min.x + size * 0.27F;
    const float right = bounds.Max.x - size * 0.27F;
    const float body_top = bounds.Min.y + size * 0.48F;
    const float bottom = bounds.Max.y - size * 0.18F;
    draw_list->AddRect(
        ImVec2(left, body_top), ImVec2(right, bottom), color, 1.0F, 0, 1.5F);
    const float shackle_right = locked ? right - size * 0.08F : right + size * 0.10F;
    draw_list->PathLineTo(ImVec2(left + size * 0.10F, body_top));
    draw_list->PathBezierCubicCurveTo(
        ImVec2(left + size * 0.10F, bounds.Min.y + size * 0.20F),
        ImVec2(shackle_right, bounds.Min.y + size * 0.20F),
        ImVec2(shackle_right, body_top));
    draw_list->PathStroke(color, 0, 1.5F);
    ImGui::PopClipRect();
    if (hovered) ImGui::SetTooltip(locked ? "Unlock this window" : "Lock this window open");
    return pressed;
}

std::string Copy(AnomalyStringViewV1 value) {
    return value.data == nullptr ? std::string{} : std::string(value.data, value.size);
}

bool IsExternalHttpUrl(const std::string_view value) noexcept {
    constexpr std::string_view kHttpPrefix = "http://";
    constexpr std::string_view kHttpsPrefix = "https://";
    return (value.size() > kHttpPrefix.size() && value.starts_with(kHttpPrefix)) ||
        (value.size() > kHttpsPrefix.size() && value.starts_with(kHttpsPrefix));
}

bool QueueExternalUrl(std::string value) noexcept {
    if (!IsExternalHttpUrl(value)) return false;
    try {
        std::scoped_lock lock(g_external_url_mutex);
        g_pending_external_url = std::move(value);
        return true;
    } catch (...) {
        return false;
    }
}

void ANOMALY_CALL SetNextWindowSize(void*, float width, float height, std::uint32_t condition) {
    ImGui::SetNextWindowSize(ImVec2(width, height), static_cast<ImGuiCond>(condition));
}

int ANOMALY_CALL BeginWindow(
    void*, AnomalyStringViewV1 title, int* open, std::uint32_t flags) {
    const ImVec2 requested_size =
        (GImGui->NextWindowData.HasFlags & ImGuiNextWindowDataFlags_HasSize) != 0
        ? GImGui->NextWindowData.SizeVal : ImVec2(0.0F, 0.0F);
    const std::string id = Copy(title);
    std::string text = id;
    if (id.find("###") == std::string::npos) {
        text += "###";
        text += id;
    }
    const bool management_shell = IsManagementShellTitle(text);
    ImGuiWindowFlags window_flags = static_cast<ImGuiWindowFlags>(flags);
    ImGuiWindow* const existing = ImGui::FindWindowByName(text.c_str());
    if (!management_shell) {
        window_flags |= ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar |
            ImGuiWindowFlags_NoScrollWithMouse;
        if (existing != nullptr) {
            PluginWindowChromeState& chrome = g_plugin_window_chrome[existing->ID];
            const bool collapse_changed = SynchronizePluginWindowHostCollapse(chrome, *existing);
            if (IsPluginWindowCollapsed(chrome) ||
                (collapse_changed &&
                    (HasPluginWindowExpandedSize(chrome) || chrome.auto_fit_after_expand))) {
                SetNextPluginWindowSizeFromChromeState(*existing, chrome);
            }
        }
    }
    if ((window_flags & ImGuiWindowFlags_NoTitleBar) != 0 && existing != nullptr &&
        existing->Collapsed) {
        ImGui::SetWindowCollapsed(existing, false, ImGuiCond_Always);
    }
    bool visible = open == nullptr || *open != 0;
    if (!management_shell) {
        // A plugin window is a floating body of its own, so it keeps an opaque
        // surface. The themed surface tokens are transparent while a background
        // image is active -- the shell paints its own veil instead -- and using
        // one here would leave the window with no background at all.
        // With the glass renderer installed the body is drawn by the renderer
        // under the window, so the fill stays empty.
        const PlatformUiColor surface = anomaly::PlatformUiSurfaceColor();
        ImGui::PushStyleColor(ImGuiCol_WindowBg, glass::Active()
            ? ImVec4(surface.red, surface.green, surface.blue, 0.0F)
            : ThemeColor(surface));
        ImGui::PushStyleVar(
            ImGuiStyleVar_WindowPadding, ImVec2(kPluginWindowBodyPadding, kPluginWindowBodyPadding));
    }
    const bool result = ImGui::Begin(text.c_str(), open == nullptr ? nullptr : &visible, window_flags);
    if (!management_shell) {
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        glass::SurfaceOptions body;
        body.variant = glass::Variant::Regular;
        body.rounding = ImGui::GetStyle().WindowRounding;
        body.clip = false;
        // A plugin window floats on the game frame itself: no themed veil stands
        // between its face and a moving scene, so it asks for the deep backdrop
        // and the heavy face, and carries slightly more of the palette than the
        // shell's own surfaces do. A label has to stay readable against the
        // scene, and a light blur leaves its silhouettes running through the text.
        body.face_blur = 2.0F;
        // The rim stays nearly as soft as the face: the shipped clamp samples a
        // much sharper copy along the bevel, which over a deep face drew a hard
        // ring inside the window -- the outer glass and the blurred body read as
        // two materials meeting at an edge instead of one pane.
        body.rim_blur = 1.7F;
        body.deep_backdrop = true;
        body.tint_strength = glass::DarkAppearance() ? 0.62F : 0.52F;
        glass::RegisterWindowSurface(body);
    }
    g_host_ui_window_scopes.Get().emplace_back();
    if (open != nullptr) *open = visible ? 1 : 0;
    const bool window_available = UpdateHostUiWindowState();
    if (management_shell || !result || !window_available || (open != nullptr && *open == 0)) {
        return result && window_available && (open == nullptr || *open != 0) ? 1 : 0;
    }

    ImGuiWindow* const window = ImGui::GetCurrentWindow();
    if (window == nullptr) return 0;
    PluginWindowChromeState& chrome = g_plugin_window_chrome[window->ID];
    const bool collapse_changed = SynchronizePluginWindowHostCollapse(chrome, *window);
    if (collapse_changed) SetPluginWindowSizeFromChromeState(*window, chrome);
    const bool body_auto_fit_pending = chrome.body_auto_fit_frames_x > 0 ||
        chrome.body_auto_fit_frames_y > 0;
    const bool auto_fit_pending = PluginWindowHasPendingAutoFit(*window) || body_auto_fit_pending;
    if (!IsPluginWindowCollapsed(chrome) && !auto_fit_pending &&
        window->SizeFull.y <= kPluginWindowHeaderHeight) {
        // Older settings may contain the custom collapsed size. FirstUseEver
        // cannot repair it because ImGui has already accepted that saved size.
        // Keep a usable width and remeasure only the lost axes when no explicit
        // initial size was supplied by the plugin.
        ImGui::SetWindowSize(window,
            ImVec2(window->SizeFull.x > kPluginWindowHeaderHeight
                    ? window->SizeFull.x : requested_size.x,
                requested_size.y),
            ImGuiCond_Always);
        chrome.auto_fit_recovery = true;
    }
    if (!IsPluginWindowCollapsed(chrome) && !auto_fit_pending &&
        window->SizeFull.y > kPluginWindowHeaderHeight) {
        static_cast<void>(CapturePluginWindowExpandedSize(chrome, *window));
        chrome.auto_fit_recovery = false;
    }
    const bool open_after_header = DrawPluginWindowChrome(*window, text, open, window_flags, chrome);
    if (open != nullptr) *open = open_after_header ? 1 : 0;
    if (!open_after_header || IsPluginWindowCollapsed(chrome)) {
        chrome.body_auto_fit_frames_x = 0;
        chrome.body_auto_fit_frames_y = 0;
        return 0;
    }
    ImGui::SetCursorPos(ImVec2(kPluginWindowBodyPadding, kPluginWindowHeaderHeight));
    const bool root_auto_fit_x = window->AutoFitFramesX > 0;
    const bool root_auto_fit_y = window->AutoFitFramesY > 0;
    const bool root_always_auto_resize =
        (window->Flags & ImGuiWindowFlags_AlwaysAutoResize) != 0;
    if (root_auto_fit_x && chrome.body_auto_fit_frames_x == 0) {
        chrome.body_auto_fit_frames_x = 2;
    }
    if (root_auto_fit_y && chrome.body_auto_fit_frames_y == 0) {
        chrome.body_auto_fit_frames_y = 2;
    }
    const bool body_auto_fit_x = root_always_auto_resize || root_auto_fit_x ||
        chrome.body_auto_fit_frames_x > 0;
    const bool body_auto_fit_y = root_always_auto_resize || root_auto_fit_y ||
        chrome.body_auto_fit_frames_y > 0;
    ImGuiChildFlags body_flags = ImGuiChildFlags_AlwaysUseWindowPadding;
    if (body_auto_fit_x) body_flags |= ImGuiChildFlags_AutoResizeX;
    if (body_auto_fit_y) body_flags |= ImGuiChildFlags_AutoResizeY;
    ImGui::PushStyleVar(
        ImGuiStyleVar_WindowPadding, ImVec2(0.0F, kPluginWindowBodyPadding));
    const bool body_visible = ImGui::BeginChild(
        "##anomaly-plugin-window-body", ImVec2(0.0F, 0.0F),
        body_flags);
    ImGui::PopStyleVar();
    g_host_ui_window_scopes.Get().back().plugin_body_child_open = true;
    g_host_ui_window_scopes.Get().back().plugin_body_window = ImGui::GetCurrentWindow();
    if (chrome.body_auto_fit_frames_x > 0) {
        --chrome.body_auto_fit_frames_x;
        if (window->AutoFitFramesX == 0) window->AutoFitFramesX = 1;
    }
    if (chrome.body_auto_fit_frames_y > 0) {
        --chrome.body_auto_fit_frames_y;
        if (window->AutoFitFramesY == 0) window->AutoFitFramesY = 1;
    }
    return body_visible ? 1 : 0;
}

void ANOMALY_CALL EndWindow(void*) {
    bool plugin_body_child_open{};
    if (!g_host_ui_window_scopes.Get().empty()) {
        plugin_body_child_open =
            g_host_ui_window_scopes.Get().back().plugin_body_child_open;
        g_host_ui_window_scopes.Get().pop_back();
    }
    if (plugin_body_child_open) ImGui::EndChild();
    ImGuiWindow* const window = ImGui::GetCurrentWindow();
    const auto chrome = g_plugin_window_chrome.find(window->ID);
    if (chrome != g_plugin_window_chrome.end() &&
        IsPluginWindowCollapsed(chrome->second) &&
        (window->Flags & ImGuiWindowFlags_NoSavedSettings) == 0) {
        // Native collapsed windows retain SizeFull. Our custom chrome instead
        // shrinks SizeFull to the header, so snapshot the expanded dimensions
        // and exclude that temporary geometry from ImGui's settings writer.
        ImGuiWindowSettings* settings = ImGui::FindWindowSettingsByWindow(window);
        if (settings == nullptr) {
            settings = ImGui::CreateNewWindowSettings(window->Name);
            window->SettingsOffset = GImGui->SettingsWindows.offset_from_ptr(settings);
        }
        settings->Pos = ImVec2ih(window->Pos);
        settings->Size = ImVec2ih(chrome->second.expanded_size);
        settings->Collapsed = false;
        window->Flags |= ImGuiWindowFlags_NoSavedSettings;
    }
    ImGui::End();
}

class SmallCString final {
public:
    explicit SmallCString(AnomalyStringViewV1 value) {
        if (value.data == nullptr || value.size == 0) {
            inline_buf_[0] = '\0';
            ptr_ = inline_buf_;
            size_ = 0;
        } else if (value.size < sizeof(inline_buf_)) {
            std::memcpy(inline_buf_, value.data, value.size);
            inline_buf_[value.size] = '\0';
            ptr_ = inline_buf_;
            size_ = value.size;
        } else {
            heap_.assign(value.data, value.size);
            ptr_ = heap_.c_str();
            size_ = heap_.size();
        }
    }

    [[nodiscard]] const char* c_str() const noexcept { return ptr_; }
    [[nodiscard]] std::size_t size() const noexcept { return size_; }

private:
    char inline_buf_[256];
    std::string heap_;
    const char* ptr_{};
    std::size_t size_{};
};

void ANOMALY_CALL Text(void*, AnomalyStringViewV1 value) {
    if (value.data == nullptr || value.size == 0) {
        ImGui::TextUnformatted("", "");
        return;
    }
    ImGui::TextUnformatted(value.data, value.data + value.size);
}

void ANOMALY_CALL TextWrapped(void*, AnomalyStringViewV1 value) {
    const SmallCString text(value);
    ImGui::TextWrapped("%s", text.c_str());
}

// A plugin names its button widths in fixed pixels while the host scales the
// font and the frame padding with the interface scale. Once the label stops
// fitting inside the requested width, ImGui gives up on centring it: it pins the
// text to the left padding and clips the overhang against the frame, so a reset
// chip that reads centred at 100% reads left-aligned and cut off at 150%. A
// width is therefore a floor for plugin buttons -- never less than the label it
// has to show. A non-positive width already means auto-size or fill-the-row.
ImVec2 PluginButtonSize(
    const char* text, const float width, const float height) {
    if (!(width > 0.0F)) return ImVec2(width, height);
    const ImVec2 label_size = ImGui::CalcTextSize(text, nullptr, true);
    const float required = label_size.x + ImGui::GetStyle().FramePadding.x * 2.0F;
    return ImVec2(width > required ? width : required, height);
}

int ANOMALY_CALL Button(
    void*, AnomalyStringViewV1 label, float width, float height) {
    const SmallCString text(label);
    return ImGui::Button(text.c_str(), PluginButtonSize(text.c_str(), width, height)) ? 1 : 0;
}

int ANOMALY_CALL ButtonEnabled(
    void*, AnomalyStringViewV1 label, float width, float height, int enabled) {
    const SmallCString text(label);
    ImGui::BeginDisabled(enabled == 0);
    const bool pressed =
        ImGui::Button(text.c_str(), PluginButtonSize(text.c_str(), width, height));
    ImGui::EndDisabled();
    return enabled != 0 && pressed ? 1 : 0;
}

int ANOMALY_CALL ButtonSelected(
    void*, AnomalyStringViewV1 label, float width, float height,
    int selected, int enabled) {
    const std::string text = Copy(label);
    const char* const visible_end = ImGui::FindRenderedTextEnd(text.c_str());
    const auto& style = ImGui::GetStyle();
    const float natural_width = ImGui::CalcTextSize(text.c_str(),visible_end).x + style.FramePadding.x*2;
    const float resolved_width = ImGui::CalcItemSize(ImVec2(width,height),natural_width,ImGui::GetFrameHeight()).x;
    const float wrap_width = (std::max)(1.0F,resolved_width-style.FramePadding.x*2);
    std::string wrapped;
    for (const char* cursor = text.c_str(); cursor < visible_end;) {
        const char* end = ImGui::GetFont()->CalcWordWrapPositionA(
            ImGui::GetFontSize()/ImGui::GetFont()->FontSize,cursor,visible_end,wrap_width);
        if (end == cursor) {
            unsigned int character{};
            end += (std::max)(1,ImTextCharFromUtf8(&character,cursor,visible_end));
        }
        wrapped.append(cursor,end);
        cursor = end;
        while (cursor < visible_end && (*cursor == ' ' || *cursor == '\t')) ++cursor;
        if (cursor < visible_end && *cursor == '\n') ++cursor;
        if (cursor < visible_end) wrapped.push_back('\n');
    }
    // Preserve the original ID when wrapping or changing selection state.
    wrapped += "###";
    wrapped += text;
    if (selected != 0) {
        const auto& theme = PlatformUiTheme();
        ImGui::PushStyleColor(ImGuiCol_Button,ThemeColor(theme.accent));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,ThemeColor(theme.accent_hovered));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,ThemeColor(theme.accent_active));
        ImGui::PushStyleColor(ImGuiCol_Text,ThemeColor(theme.inverse_text));
    }
    ImGui::BeginDisabled(enabled == 0);
    const bool pressed = ImGui::Button(wrapped.c_str(),ImVec2(resolved_width,height));
    ImGui::EndDisabled();
    if (selected != 0) ImGui::PopStyleColor(4);
    return enabled != 0 && pressed ? 1 : 0;
}

int ANOMALY_CALL ButtonOverLastItem(void*, AnomalyStringViewV1 label) {
    if (!ImGui::GetCurrentContext() || !label.data || !label.size) return 0;
    ImGuiWindow* const window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return 0;
    const ImRect bounds(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    const ImGuiID id = window->GetID(label.data, label.data + label.size);
    if (!ImGui::ItemAdd(bounds, id, nullptr, ImGuiItemFlags_NoNav)) return 0;
    bool hovered{}, held{};
    return ImGui::ButtonBehavior(bounds, id, &hovered, &held,
        ImGuiButtonFlags_NoNavFocus | ImGuiButtonFlags_PressedOnClick) ? 1 : 0;
}

void ANOMALY_CALL SameLine(
    void*, const float offset_from_start_x, const float spacing) {
    if (!std::isfinite(offset_from_start_x) || !std::isfinite(spacing)) return;
    ImGui::SameLine(offset_from_start_x, spacing);
}

void ANOMALY_CALL SetCursorPosX(void*, const float local_x) {
    if (!std::isfinite(local_x)) return;
    ImGui::SetCursorPosX(local_x);
}

int ANOMALY_CALL TextLink(
    void*, AnomalyStringViewV1 label, AnomalyStringViewV1 url) {
    try {
        const std::string destination = Copy(url);
        if (!IsExternalHttpUrl(destination)) return 0;
        const std::string text = Copy(label);
        return ImGui::TextLink(text.c_str()) && QueueExternalUrl(destination) ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

ImGuiTabBarFlags ToImGuiTabBarFlags(const std::uint32_t flags) noexcept {
    ImGuiTabBarFlags result = ImGuiTabBarFlags_None;
    if ((flags & ANOMALY_UI_TAB_BAR_V1_REORDERABLE) != 0) {
        result |= ImGuiTabBarFlags_Reorderable;
    }
    if ((flags & ANOMALY_UI_TAB_BAR_V1_AUTO_SELECT_NEW_TABS) != 0) {
        result |= ImGuiTabBarFlags_AutoSelectNewTabs;
    }
    if ((flags & ANOMALY_UI_TAB_BAR_V1_NO_TAB_LIST_SCROLLING_BUTTONS) != 0) {
        result |= ImGuiTabBarFlags_NoTabListScrollingButtons;
    }
    if ((flags & ANOMALY_UI_TAB_BAR_V1_NO_TOOLTIP) != 0) {
        result |= ImGuiTabBarFlags_NoTooltip;
    }
    if ((flags & ANOMALY_UI_TAB_BAR_V1_FITTING_POLICY_RESIZE_DOWN) != 0) {
        result |= ImGuiTabBarFlags_FittingPolicyResizeDown;
    } else if ((flags & ANOMALY_UI_TAB_BAR_V1_FITTING_POLICY_SCROLL) != 0) {
        result |= ImGuiTabBarFlags_FittingPolicyScroll;
    }
    return result;
}

ImGuiTabItemFlags ToImGuiTabItemFlags(const std::uint32_t flags) noexcept {
    ImGuiTabItemFlags result = ImGuiTabItemFlags_None;
    if ((flags & ANOMALY_UI_TAB_ITEM_V1_UNSAVED_DOCUMENT) != 0) {
        result |= ImGuiTabItemFlags_UnsavedDocument;
    }
    if ((flags & ANOMALY_UI_TAB_ITEM_V1_SET_SELECTED) != 0) {
        result |= ImGuiTabItemFlags_SetSelected;
    }
    if ((flags & ANOMALY_UI_TAB_ITEM_V1_NO_CLOSE_WITH_MIDDLE_MOUSE_BUTTON) != 0) {
        result |= ImGuiTabItemFlags_NoCloseWithMiddleMouseButton;
    }
    if ((flags & ANOMALY_UI_TAB_ITEM_V1_NO_PUSH_ID) != 0) {
        result |= ImGuiTabItemFlags_NoPushId;
    }
    if ((flags & ANOMALY_UI_TAB_ITEM_V1_NO_TOOLTIP) != 0) {
        result |= ImGuiTabItemFlags_NoTooltip;
    }
    return result;
}

int ANOMALY_CALL BeginTabBar(
    void*, AnomalyStringViewV1 id, const std::uint32_t flags) {
    const std::string text = Copy(id);
    return glass::BeginTabBar(text.c_str(), ToImGuiTabBarFlags(flags)) ? 1 : 0;
}

int ANOMALY_CALL BeginTabItem(
    void*, AnomalyStringViewV1 label, int* open, const std::uint32_t flags,
    const int enabled) {
    const std::string text = Copy(label);
    bool visible = open == nullptr || *open != 0;
    if (enabled == 0) ImGui::BeginDisabled();
    const bool result = ImGui::BeginTabItem(
        text.c_str(), open == nullptr ? nullptr : &visible, ToImGuiTabItemFlags(flags));
    if (enabled == 0) {
        ImGui::EndDisabled();
        if (result) ImGui::EndTabItem();
        if (open != nullptr) *open = visible ? 1 : 0;
        return 0;
    }
    if (open != nullptr) *open = visible ? 1 : 0;
    return result ? 1 : 0;
}

void ANOMALY_CALL EndTabItem(void*) { ImGui::EndTabItem(); }

void ANOMALY_CALL EndTabBar(void*) { glass::EndTabBar(); }

int ANOMALY_CALL Checkbox(void*, AnomalyStringViewV1 label, int* value) {
    if (value == nullptr) return 0;
    const std::string text = Copy(label);
    bool checked = *value != 0;
    const bool changed = glass::Switch(text.c_str(), &checked);
    *value = checked ? 1 : 0;
    return changed ? 1 : 0;
}

int ANOMALY_CALL CheckboxSquare(void*, AnomalyStringViewV1 label, int* value) {
    if (value == nullptr) return 0;
    const std::string text = Copy(label);
    bool checked = *value != 0;
    const bool changed = ImGui::Checkbox(text.c_str(), &checked);
    *value = checked ? 1 : 0;
    return changed ? 1 : 0;
}

int ANOMALY_CALL SliderFloat(
    void*, AnomalyStringViewV1 label, float* value, float minimum, float maximum) {
    if (value == nullptr || !std::isfinite(minimum) || !std::isfinite(maximum) ||
        minimum >= maximum) return 0;
    const std::string text = Copy(label);
    return glass::SliderFloat(text.c_str(), value, minimum, maximum) ? 1 : 0;
}

int ANOMALY_CALL SliderFloatEnabled(
    void*, AnomalyStringViewV1 label, float* value,
    float minimum, float maximum, int enabled) {
    if (value == nullptr || !std::isfinite(minimum) || !std::isfinite(maximum) ||
        minimum >= maximum) return 0;
    const std::string text = Copy(label);
    ImGui::BeginDisabled(enabled == 0);
    const bool changed = glass::SliderFloat(text.c_str(), value, minimum, maximum);
    ImGui::EndDisabled();
    return enabled != 0 && changed ? 1 : 0;
}

int ANOMALY_CALL InputUInt32(
    void*, AnomalyStringViewV1 label, std::uint32_t* value,
    std::uint32_t step, std::uint32_t step_fast) {
    if (value == nullptr) return 0;
    const std::string text = Copy(label);
    // Parse through a wider signed value first. Feeding unsigned data straight
    // to InputScalar makes sscanf("%u") wrap negative text (for example -1
    // becomes UINT32_MAX) before an owning plugin can clamp it to its minimum.
    ImS64 input = static_cast<ImS64>(*value);
    const ImS64 small_step = static_cast<ImS64>(step);
    const ImS64 fast_step = static_cast<ImS64>(step_fast);
#if defined(_MSC_VER)
    constexpr const char* kInt64Format = "%I64d";
#else
    constexpr const char* kInt64Format = "%lld";
#endif
    const bool changed = ImGui::InputScalar(
        text.c_str(), ImGuiDataType_S64, &input,
        step == 0U ? nullptr : &small_step,
        step_fast == 0U ? nullptr : &fast_step,
        kInt64Format);
    if (changed) {
        *value = input <= 0 ? 0U : input >= static_cast<ImS64>(
            (std::numeric_limits<std::uint32_t>::max)())
            ? (std::numeric_limits<std::uint32_t>::max)()
            : static_cast<std::uint32_t>(input);
    }
    return changed ? 1 : 0;
}

void ANOMALY_CALL SetNextItemWidth(void*, float width) {
    ImGui::SetNextItemWidth(width);
}

int ANOMALY_CALL InputDouble(
    void*, AnomalyStringViewV1 label, double* value, double step, double step_fast) {
    if (value == nullptr) return 0;
    const std::string text = Copy(label);
    // Keep the editable double unchanged; 15 significant digits suppress binary
    // rounding tails such as 0.76000000000000001 in the host-owned field.
    return ImGui::InputDouble(text.c_str(), value, step, step_fast, "%.15g") ? 1 : 0;
}

int DigitInputFilter(ImGuiInputTextCallbackData* data) {
    if (data == nullptr || data->EventChar == 0) return 0;
    return data->EventChar >= static_cast<ImWchar>('0') &&
            data->EventChar <= static_cast<ImWchar>('9')
        ? 0 : 1;
}

int ANOMALY_CALL InputText(
    void*, AnomalyStringViewV1 label, char* buffer,
    std::size_t buffer_capacity, std::uint32_t flags) {
    constexpr std::uint32_t kKnownFlags =
        ANOMALY_UI_TEXT_INPUT_V1_DIGITS | ANOMALY_UI_TEXT_INPUT_V1_PASSWORD;
    if (buffer == nullptr || buffer_capacity == 0 ||
        (flags & ~kKnownFlags) != 0 ||
        std::find(buffer, buffer + buffer_capacity, '\0') == buffer + buffer_capacity) {
        return 0;
    }
    const std::string text = Copy(label);
    ImGuiInputTextFlags imgui_flags = ImGuiInputTextFlags_None;
    ImGuiInputTextCallback callback{};
    if ((flags & ANOMALY_UI_TEXT_INPUT_V1_DIGITS) != 0) {
        imgui_flags |= ImGuiInputTextFlags_CallbackCharFilter;
        callback = DigitInputFilter;
    }
    if ((flags & ANOMALY_UI_TEXT_INPUT_V1_PASSWORD) != 0) {
        imgui_flags |= ImGuiInputTextFlags_Password;
    }
    return ImGui::InputText(
        text.c_str(), buffer, buffer_capacity, imgui_flags, callback) ? 1 : 0;
}

int ANOMALY_CALL DeveloperModeEnabled(void*) {
    return g_developer_mode.load() ? 1 : 0;
}

int ANOMALY_CALL ColorEdit4(void*, AnomalyStringViewV1 label, float rgba[4]) {
    if (rgba == nullptr) return 0;
    const std::string text = Copy(label);
    return ImGui::ColorEdit4(text.c_str(), rgba) ? 1 : 0;
}

void ANOMALY_CALL Separator(void*) { ImGui::Separator(); }

int ANOMALY_CALL BeginChild(
    void*, AnomalyStringViewV1 id, float width, float height, std::uint32_t flags) {
    const std::string text = Copy(id);
    return ImGui::BeginChild(
        text.c_str(), ImVec2(width, height), static_cast<ImGuiChildFlags>(flags)) ? 1 : 0;
}

int ANOMALY_CALL BeginChildAutoFitY(
    void*, AnomalyStringViewV1 id, float width, float max_height) {
    const std::string text = Copy(id);
    const float available_height = ImGui::GetContentRegionAvail().y;
    float height_limit = std::isfinite(available_height)
        ? (std::max)(1.0F, available_height) : 1.0F;
    if (std::isfinite(max_height) && max_height > 0.0F) {
        height_limit = (std::min)(height_limit, max_height);
    }
    ImGui::SetNextWindowSizeConstraints(
        ImVec2(1.0F, 1.0F),
        ImVec2((std::numeric_limits<float>::max)(), height_limit));
    return ImGui::BeginChild(
        text.c_str(), ImVec2(width, 0.0F),
        ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY) ? 1 : 0;
}

void ANOMALY_CALL EndChild(void*) { ImGui::EndChild(); }

int ANOMALY_CALL BeginTable(
    void*, AnomalyStringViewV1 id, std::int32_t columns, std::uint32_t flags,
    float outer_width, float outer_height) {
    constexpr std::uint32_t kKnownFlags =
        ANOMALY_UI_TABLE_V1_SIZING_FIXED_FIT |
        ANOMALY_UI_TABLE_V1_SIZING_STRETCH_PROP;
    if (columns <= 0 || (flags & ~kKnownFlags) != 0 ||
        (flags & kKnownFlags) == kKnownFlags) return 0;
    const std::string text = Copy(id);
    ImGuiTableFlags imgui_flags = ImGuiTableFlags_None;
    if ((flags & ANOMALY_UI_TABLE_V1_SIZING_FIXED_FIT) != 0) {
        imgui_flags |= ImGuiTableFlags_SizingFixedFit;
    }
    if ((flags & ANOMALY_UI_TABLE_V1_SIZING_STRETCH_PROP) != 0) {
        imgui_flags |= ImGuiTableFlags_SizingStretchProp;
    }
    return ImGui::BeginTable(
        text.c_str(), columns, imgui_flags,
        ImVec2(outer_width, outer_height)) ? 1 : 0;
}

void ANOMALY_CALL TableNextRow(void*) { ImGui::TableNextRow(); }

int ANOMALY_CALL TableNextColumn(void*) { return ImGui::TableNextColumn() ? 1 : 0; }

void ANOMALY_CALL EndTable(void*) { ImGui::EndTable(); }

int ANOMALY_CALL BeginMenu(void*, AnomalyStringViewV1 label, int enabled) {
    const std::string text = Copy(label);
    return ImGui::BeginMenu(text.c_str(), enabled != 0) ? 1 : 0;
}

void ANOMALY_CALL EndMenu(void*) { ImGui::EndMenu(); }

void ANOMALY_CALL OpenPopup(void*, AnomalyStringViewV1 id) {
    const std::string text = Copy(id);
    ImGui::OpenPopup(text.c_str());
}

int ANOMALY_CALL BeginPopupModal(
    void*, AnomalyStringViewV1 id, int* open, std::uint32_t flags) {
    const std::string text = Copy(id);
    bool visible = open == nullptr || *open != 0;
    const int result = ImGui::BeginPopupModal(
        text.c_str(), open == nullptr ? nullptr : &visible, static_cast<ImGuiWindowFlags>(flags)) ? 1 : 0;
    if (open != nullptr) *open = visible ? 1 : 0;
    return result;
}

void ANOMALY_CALL EndPopup(void*) { ImGui::EndPopup(); }

void ANOMALY_CALL CloseCurrentPopup(void*) { ImGui::CloseCurrentPopup(); }

int ANOMALY_CALL FilterMatch(
    void*, AnomalyStringViewV1 filter, AnomalyStringViewV1 value) {
    std::string needle = Copy(filter);
    const std::string_view haystack = value.data == nullptr
        ? std::string_view{} : std::string_view(value.data, value.size);
    if (needle.empty()) return 1;
    // Fold the query once; a catalog search compares it against every byte of
    // each path. Keep the same locale-aware byte matching without copying paths.
    for (char& byte : needle) {
        byte = static_cast<char>(std::tolower(static_cast<unsigned char>(byte)));
    }
    const auto equal_folded = [](const char left, const char right) {
        return std::tolower(static_cast<unsigned char>(left)) ==
            static_cast<unsigned char>(right);
    };
    const auto found = std::search(
        haystack.begin(), haystack.end(), needle.begin(), needle.end(), equal_folded);
    return found != haystack.end() ? 1 : 0;
}

std::uint32_t ANOMALY_CALL FrameState(void*) {
    if (ImGui::GetCurrentContext() == nullptr) return ANOMALY_UI_FRAME_V1_NONE;
    const ImGuiIO& io = ImGui::GetIO();
    std::uint32_t state = ANOMALY_UI_FRAME_V1_NONE;
    if (ImGui::IsItemHovered()) state |= ANOMALY_UI_FRAME_V1_ITEM_HOVERED;
    if (ImGui::IsWindowFocused()) state |= ANOMALY_UI_FRAME_V1_WINDOW_FOCUSED;
    if (ImGui::IsItemActive()) state |= ANOMALY_UI_FRAME_V1_ITEM_ACTIVE;
    if (io.WantCaptureMouse) state |= ANOMALY_UI_FRAME_V1_WANT_CAPTURE_MOUSE;
    if (io.WantCaptureKeyboard) state |= ANOMALY_UI_FRAME_V1_WANT_CAPTURE_KEYBOARD;
    if (io.WantTextInput) state |= ANOMALY_UI_FRAME_V1_WANT_TEXT_INPUT;
    return state;
}

void ANOMALY_CALL SetNextWindowSizeConstraints(
    void*, const float minimum_width, const float minimum_height,
    const float maximum_width, const float maximum_height) {
    const ImVec2 minimum((std::max)(0.0F, minimum_width), (std::max)(0.0F, minimum_height));
    const ImVec2 maximum(
        maximum_width > 0.0F ? maximum_width : FLT_MAX,
        maximum_height > 0.0F ? maximum_height : FLT_MAX);
    ImGui::SetNextWindowSizeConstraints(minimum, maximum);
}

void ANOMALY_CALL GetWindowSize(void*, float* width, float* height) {
    if (width == nullptr || height == nullptr || ImGui::GetCurrentContext() == nullptr) return;
    ImVec2 size = ImGui::GetWindowSize();
    if (ImGuiWindow* const window = CurrentHostWindow()) {
        if (!g_host_ui_window_scopes.Get().empty() &&
            g_host_ui_window_scopes.Get().back().plugin_body_window ==
                ImGui::GetCurrentWindow()) {
            size = window->Size;
        }
        const auto found = IsManagementShellTitle(window->Name) ? g_plugin_window_chrome.end()
            : g_plugin_window_chrome.find(window->ID);
        if (found != g_plugin_window_chrome.end()) {
            PluginWindowChromeState& chrome = found->second;
            if (IsPluginWindowCollapsed(chrome)) {
                size = chrome.expanded_size;
            } else if (chrome.auto_fit_recovery) {
                if (PluginWindowHasPendingAutoFit(*window)) {
                    size = chrome.expanded_size;
                } else {
                    chrome.auto_fit_recovery = false;
                }
            }
        }
    }
    *width = size.x;
    *height = size.y;
}

bool Finite3(const double (&value)[3]) noexcept {
    return std::isfinite(value[0]) && std::isfinite(value[1]) && std::isfinite(value[2]);
}

struct ProjectedEntityBox {
    std::array<ImVec2, 8> corners{};
    float minimum_x{};
    float minimum_y{};
    float maximum_x{};
    float maximum_y{};
};

struct ProjectionFrameCache {
    ImGuiContext* context{};
    int frame{-1};
    ImVec2 display{};
    AnomalyEspCameraV1 camera{};
    std::array<double, 3> forward{};
    std::array<double, 3> right{};
    std::array<double, 3> up{};
    double focal{};
    bool camera_valid{};
    AnomalyEspEntityBoundsV1 bounds{};
    ProjectedEntityBox projected{};
    bool bounds_cached{};
    bool bounds_visible{};
};

ThreadLocalObject<ProjectionFrameCache> g_projection_cache;

bool Same3(const double (&left)[3], const double (&right)[3]) noexcept {
    return left[0] == right[0] && left[1] == right[1] && left[2] == right[2];
}

bool SameCamera(
    const AnomalyEspCameraV1& left, const AnomalyEspCameraV1& right) noexcept {
    return Same3(left.position, right.position) && Same3(left.rotation, right.rotation) &&
        left.horizontal_fov_degrees == right.horizontal_fov_degrees;
}

bool SameBounds(
    const AnomalyEspEntityBoundsV1& left,
    const AnomalyEspEntityBoundsV1& right) noexcept {
    return Same3(left.center, right.center) && Same3(left.extent, right.extent);
}

ProjectionFrameCache& PrepareProjectionFrame(const AnomalyEspCameraV1& camera) {
    ProjectionFrameCache& cache = g_projection_cache.Get();
    ImGuiContext* context = ImGui::GetCurrentContext();
    const int frame = ImGui::GetFrameCount();
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    if (cache.context == context && cache.frame == frame && cache.display.x == display.x &&
        cache.display.y == display.y && SameCamera(cache.camera, camera)) {
        return cache;
    }

    cache = {};
    cache.context = context;
    cache.frame = frame;
    cache.display = display;
    cache.camera = camera;
    if (!Finite3(camera.position) || !Finite3(camera.rotation) ||
        !std::isfinite(camera.horizontal_fov_degrees) ||
        camera.horizontal_fov_degrees <= 5.0F || camera.horizontal_fov_degrees >= 175.0F ||
        !std::isfinite(display.x) || !std::isfinite(display.y) ||
        display.x <= 1.0F || display.y <= 1.0F) {
        return cache;
    }

    constexpr double kDegreesToRadians = 3.14159265358979323846 / 180.0;
    const double pitch = camera.rotation[0] * kDegreesToRadians;
    const double yaw = camera.rotation[1] * kDegreesToRadians;
    const double roll = camera.rotation[2] * kDegreesToRadians;
    const double cp = std::cos(pitch);
    const double sp = std::sin(pitch);
    const double cy = std::cos(yaw);
    const double sy = std::sin(yaw);
    const double cr = std::cos(roll);
    const double sr = std::sin(roll);
    cache.forward = {cp * cy, cp * sy, sp};
    cache.right = {sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, -sr};
    cache.up = {-(cr * sp * cy + sr * sy), cy * sr - cr * sp * sy, cr * cp};
    cache.focal = static_cast<double>(display.x) * 0.5 /
        std::tan(static_cast<double>(camera.horizontal_fov_degrees) *
                 kDegreesToRadians * 0.5);
    cache.camera_valid = std::isfinite(cache.focal);
    return cache;
}

const ProjectedEntityBox* ProjectEntityBox(
    const AnomalyEspCameraV1* camera, const AnomalyEspEntityBoundsV1* bounds) {
    if (camera == nullptr || camera->struct_size < sizeof(*camera) ||
        bounds == nullptr || bounds->struct_size < sizeof(*bounds) ||
        ImGui::GetCurrentContext() == nullptr || !Finite3(bounds->center) ||
        !Finite3(bounds->extent) ||
        bounds->extent[0] <= 0.0 || bounds->extent[1] <= 0.0 || bounds->extent[2] <= 0.0) {
        return nullptr;
    }

    ProjectionFrameCache& cache = PrepareProjectionFrame(*camera);
    if (!cache.camera_valid) return nullptr;
    if (cache.bounds_cached && SameBounds(cache.bounds, *bounds)) {
        return cache.bounds_visible ? &cache.projected : nullptr;
    }

    cache.bounds = *bounds;
    cache.bounds_cached = true;
    cache.bounds_visible = false;
    ProjectedEntityBox& projected = cache.projected;
    projected.minimum_x = (std::numeric_limits<float>::max)();
    projected.minimum_y = (std::numeric_limits<float>::max)();
    projected.maximum_x = (std::numeric_limits<float>::lowest)();
    projected.maximum_y = (std::numeric_limits<float>::lowest)();

    const std::array<double, 3> center_delta{
        bounds->center[0] - camera->position[0],
        bounds->center[1] - camera->position[1],
        bounds->center[2] - camera->position[2]};
    const auto dot = [&center_delta](const std::array<double, 3>& axis) {
        return center_delta[0] * axis[0] + center_delta[1] * axis[1] +
            center_delta[2] * axis[2];
    };
    const double center_depth = dot(cache.forward);
    const double center_right = dot(cache.right);
    const double center_up = dot(cache.up);
    const double near_radius =
        std::abs(cache.forward[0]) * bounds->extent[0] +
        std::abs(cache.forward[1]) * bounds->extent[1] +
        std::abs(cache.forward[2]) * bounds->extent[2];
    if (!std::isfinite(center_depth) || center_depth - near_radius <= 1.0) return nullptr;

    for (unsigned corner = 0; corner < 8; ++corner) {
        const double x = (corner & 1u) == 0 ? -bounds->extent[0] : bounds->extent[0];
        const double y = (corner & 2u) == 0 ? -bounds->extent[1] : bounds->extent[1];
        const double z = (corner & 4u) == 0 ? -bounds->extent[2] : bounds->extent[2];
        const double depth = center_depth + x * cache.forward[0] +
            y * cache.forward[1] + z * cache.forward[2];
        const double horizontal = center_right + x * cache.right[0] +
            y * cache.right[1] + z * cache.right[2];
        const double vertical = center_up + x * cache.up[0] +
            y * cache.up[1] + z * cache.up[2];
        const double screen_x = static_cast<double>(cache.display.x) * 0.5 +
            horizontal * cache.focal / depth;
        const double screen_y = static_cast<double>(cache.display.y) * 0.5 -
            vertical * cache.focal / depth;
        if (!std::isfinite(screen_x) || !std::isfinite(screen_y)) return nullptr;
        const ImVec2 point(static_cast<float>(screen_x), static_cast<float>(screen_y));
        projected.corners[corner] = point;
        projected.minimum_x = (std::min)(projected.minimum_x, point.x);
        projected.minimum_y = (std::min)(projected.minimum_y, point.y);
        projected.maximum_x = (std::max)(projected.maximum_x, point.x);
        projected.maximum_y = (std::max)(projected.maximum_y, point.y);
    }
    if (projected.maximum_x - projected.minimum_x < 1.0F ||
        projected.maximum_y - projected.minimum_y < 1.0F || projected.maximum_x < 0.0F ||
        projected.maximum_y < 0.0F || projected.minimum_x > cache.display.x ||
        projected.minimum_y > cache.display.y) {
        return nullptr;
    }
    cache.bounds_visible = true;
    return &projected;
}

bool ValidStyle(const AnomalyEspBoxStyleV1* style) noexcept {
    return style == nullptr || style->struct_size >= sizeof(*style);
}

float LineThickness(const AnomalyEspBoxStyleV1* style) noexcept {
    return style != nullptr && std::isfinite(style->thickness) && style->thickness > 0.0F
        ? style->thickness : 1.5F;
}

float OutlineThickness(const AnomalyEspBoxStyleV1* style) noexcept {
    return style != nullptr && std::isfinite(style->outline_thickness) &&
            style->outline_thickness > 0.0F
        ? style->outline_thickness : 1.0F;
}

int ANOMALY_CALL DrawEntityBbox(
    void*, const AnomalyEspCameraV1* camera,
    const AnomalyEspEntityBoundsV1* bounds, const AnomalyEspBoxStyleV1* style) {
    if (!ValidStyle(style)) return 0;
    const ProjectedEntityBox* projected = ProjectEntityBox(camera, bounds);
    if (projected == nullptr) return 0;

    const std::uint32_t color = style == nullptr
        ? ANOMALY_RGBA_V1(80, 220, 120, 255) : style->color_rgba;
    const float thickness = LineThickness(style);
    const ImVec2 minimum(projected->minimum_x, projected->minimum_y);
    const ImVec2 maximum(projected->maximum_x, projected->maximum_y);
    ImDrawList* draw_list = ImGui::GetForegroundDrawList();
    if (style != nullptr && (style->flags & ANOMALY_ESP_BOX_V1_OUTLINE) != 0) {
        const float outline = OutlineThickness(style);
        draw_list->AddRect(
            minimum, maximum, style->outline_color_rgba, 0.0F, 0, thickness + outline * 2.0F);
    }
    draw_list->AddRect(minimum, maximum, color, 0.0F, 0, thickness);
    return 1;
}

int ANOMALY_CALL DrawEntityBox3d(
    void*, const AnomalyEspCameraV1* camera,
    const AnomalyEspEntityBoundsV1* bounds, const AnomalyEspBoxStyleV1* style) {
    if (!ValidStyle(style)) return 0;
    const ProjectedEntityBox* projected = ProjectEntityBox(camera, bounds);
    if (projected == nullptr) return 0;

    constexpr std::array<std::array<unsigned, 2>, 12> edges{{
        {{0, 1}}, {{0, 2}}, {{0, 4}}, {{1, 3}}, {{1, 5}}, {{2, 3}},
        {{2, 6}}, {{3, 7}}, {{4, 5}}, {{4, 6}}, {{5, 7}}, {{6, 7}}}};
    const std::uint32_t color = style == nullptr
        ? ANOMALY_RGBA_V1(80, 220, 120, 255) : style->color_rgba;
    const float thickness = LineThickness(style);
    ImDrawList* draw_list = ImGui::GetForegroundDrawList();
    if (style != nullptr && (style->flags & ANOMALY_ESP_BOX_V1_OUTLINE) != 0) {
        const float outline_thickness = thickness + OutlineThickness(style) * 2.0F;
        for (const auto& edge : edges) {
            draw_list->AddLine(
                projected->corners[edge[0]], projected->corners[edge[1]], style->outline_color_rgba,
                outline_thickness);
        }
    }
    for (const auto& edge : edges) {
        draw_list->AddLine(
            projected->corners[edge[0]], projected->corners[edge[1]], color, thickness);
    }
    return 1;
}

int ANOMALY_CALL DrawEntityLabel(
    void*, const AnomalyEspCameraV1* camera, const AnomalyEspEntityBoundsV1* bounds,
    AnomalyStringViewV1 value, std::uint32_t color) {
    if (value.data == nullptr || value.size == 0) return 0;
    const ProjectedEntityBox* projected = ProjectEntityBox(camera, bounds);
    if (projected == nullptr) return 0;
    const char* const text_end = value.data + value.size;
    const ImVec2 size = ImGui::CalcTextSize(value.data, text_end);
    const ImVec2 position(
        (projected->minimum_x + projected->maximum_x - size.x) * 0.5F,
        projected->minimum_y - size.y - 4.0F);
    ImDrawList* draw_list = ImGui::GetForegroundDrawList();
    draw_list->AddRectFilled(
        ImVec2(position.x - 3.0F, position.y - 2.0F),
        ImVec2(position.x + size.x + 3.0F, position.y + size.y + 2.0F),
        ANOMALY_RGBA_V1(0, 0, 0, 180), 2.0F);
    draw_list->AddText(nullptr, 0.0F, position, color, value.data, text_end);
    return 1;
}

// Overlay calls draw on the foreground list of the main viewport in viewport-local pixels.
ImVec2 OverlayPoint(const float x, const float y) noexcept {
    const ImVec2 origin = ImGui::GetMainViewport()->Pos;
    return ImVec2(origin.x + x, origin.y + y);
}

ImVec4 OverlayColor(const std::uint32_t rgba) noexcept {
    return ImVec4(static_cast<float>(rgba & 0xffU) / 255.0F,
        static_cast<float>((rgba >> 8U) & 0xffU) / 255.0F,
        static_cast<float>((rgba >> 16U) & 0xffU) / 255.0F,
        static_cast<float>((rgba >> 24U) & 0xffU) / 255.0F);
}

void ANOMALY_CALL OverlayViewportSize(void*, float* width, float* height) {
    const ImVec2 size = ImGui::GetMainViewport()->Size;
    if (width != nullptr) *width = size.x;
    if (height != nullptr) *height = size.y;
}

constexpr std::size_t kGlassStyleMinimumSize =
    offsetof(AnomalyUiGlassStyleV1, scale) + sizeof(AnomalyUiGlassStyleV1::scale);

// Reads a plugin glass style. Returns false for a style the host cannot use.
bool OverlayGlassOptions(const AnomalyUiGlassStyleV1* style, glass::SurfaceOptions& options,
    float& opacity) noexcept {
    if (style == nullptr || style->struct_size < kGlassStyleMinimumSize ||
        style->variant > ANOMALY_UI_GLASS_V1_THUMB) {
        return false;
    }
    options.variant = static_cast<glass::Variant>(style->variant);
    options.rounding = (std::max)(0.0F, style->rounding);
    options.scale = style->scale > 0.0F ? style->scale : 1.0F;
    options.shadow = (style->flags & ANOMALY_UI_GLASS_V1_NO_SHADOW) == 0;
    options.clip = false;
    if ((style->tint_rgba >> 24U) != 0) options.tint = OverlayColor(style->tint_rgba);
    options.rim = (style->flags & ANOMALY_UI_GLASS_V1_NO_RIM) == 0;
    options.edge_feather = 1.5F;
    if (style->struct_size >= offsetof(AnomalyUiGlassStyleV1, refraction_scale) +
            sizeof(style->refraction_scale) &&
        std::isfinite(style->refraction_scale) && style->refraction_scale > 0.0F) {
        options.refraction_scale = (std::min)(style->refraction_scale, 4.0F);
    }
    opacity = 1.0F;
    if (style->struct_size >= offsetof(AnomalyUiGlassStyleV1, opacity) + sizeof(style->opacity) &&
        std::isfinite(style->opacity)) {
        opacity = std::clamp(style->opacity, 0.0F, 1.0F);
    }
    return opacity > 0.0F;
}

// The surface refracts what the frame holds at this point, earlier overlay calls included.
// The thumb only needs the sharp copy. Opacity rides on the style alpha the material reads.
template <typename DrawFn>
int DrawOverlayGlass(const glass::SurfaceOptions& options, const float opacity, DrawFn draw) {
    ImDrawList* const list = ImGui::GetForegroundDrawList();
    glass::CaptureBackdrop(list, options.variant != glass::Variant::Thumb);
    float& alpha = ImGui::GetStyle().Alpha;
    const float saved = alpha;
    alpha *= opacity;
    draw(list);
    alpha = saved;
    return glass::Active() ? 1 : 0;
}

int ANOMALY_CALL OverlayGlass(void*, float x, float y, float width, float height,
    const AnomalyUiGlassStyleV1* style) {
    glass::SurfaceOptions options;
    float opacity{};
    if (!OverlayGlassOptions(style, options, opacity)) return 0;
    return DrawOverlayGlass(options, opacity, [&](ImDrawList* list) {
        glass::DrawSurface(list, OverlayPoint(x, y), OverlayPoint(x + width, y + height), options);
    });
}

int ANOMALY_CALL OverlayGlassRingSector(void*, float center_x, float center_y,
    float inner_radius, float outer_radius, float angle_start, float angle_end,
    const AnomalyUiGlassStyleV1* style) {
    glass::SurfaceOptions options;
    float opacity{};
    if (!OverlayGlassOptions(style, options, opacity) || !std::isfinite(center_x) ||
        !std::isfinite(center_y) || !std::isfinite(angle_start) || !std::isfinite(angle_end)) {
        return 0;
    }
    return DrawOverlayGlass(options, opacity, [&](ImDrawList* list) {
        glass::DrawSectorSurface(list, OverlayPoint(center_x, center_y), inner_radius,
            outer_radius, angle_start, angle_end, options);
    });
}

void ANOMALY_CALL OverlayRectFilled(void*, float x, float y, float width, float height,
    std::uint32_t color, float rounding) {
    ImGui::GetForegroundDrawList()->AddRectFilled(
        OverlayPoint(x, y), OverlayPoint(x + width, y + height), color, rounding);
}

void ANOMALY_CALL OverlayLine(void*, float x0, float y0, float x1, float y1,
    std::uint32_t color, float thickness) {
    ImGui::GetForegroundDrawList()->AddLine(
        OverlayPoint(x0, y0), OverlayPoint(x1, y1), color, thickness);
}

void ANOMALY_CALL OverlayCircle(void*, float center_x, float center_y, float radius,
    std::uint32_t color, float thickness) {
    ImGui::GetForegroundDrawList()->AddCircle(
        OverlayPoint(center_x, center_y), radius, color, 0, thickness);
}

void ANOMALY_CALL OverlayRingSector(void*, float center_x, float center_y,
    float inner_radius, float outer_radius, float angle_start, float angle_end,
    std::uint32_t color) {
    if (!(outer_radius > inner_radius) || !(inner_radius >= 0.0F) ||
        !(angle_end > angle_start)) {
        return;
    }
    ImDrawList* const list = ImGui::GetForegroundDrawList();
    const ImVec2 center = OverlayPoint(center_x, center_y);
    const int segments = (std::max)(
        4, static_cast<int>((angle_end - angle_start) * outer_radius / 6.0F));
    list->PathArcTo(center, outer_radius, angle_start, angle_end, segments);
    list->PathArcTo(center, inner_radius, angle_end, angle_start, segments);
    list->PathFillConcave(color);
}

void ANOMALY_CALL OverlayMeasureText(
    void*, AnomalyStringViewV1 value, float font_size, float* width, float* height) {
    ImVec2 size{};
    if (value.data != nullptr && value.size != 0) {
        ImFont* const font = ImGui::GetFont();
        const float pixels = font_size > 0.0F ? font_size : ImGui::GetFontSize();
        size = font->CalcTextSizeA(pixels, FLT_MAX, 0.0F, value.data, value.data + value.size);
    }
    if (width != nullptr) *width = size.x;
    if (height != nullptr) *height = size.y;
}

void ANOMALY_CALL OverlayText(void*, float x, float y, AnomalyStringViewV1 value,
    std::uint32_t color, float font_size) {
    if (value.data == nullptr || value.size == 0) return;
    ImGui::GetForegroundDrawList()->AddText(ImGui::GetFont(),
        font_size > 0.0F ? font_size : ImGui::GetFontSize(), OverlayPoint(x, y), color,
        value.data, value.data + value.size);
}

int ANOMALY_CALL DrawScreenPrimitives(
    void*, const AnomalyUiScreenPrimitiveV1* primitives, const std::size_t count) {
    constexpr std::size_t kMaximumPrimitives = 1U << 20U;
    if (primitives == nullptr || count == 0 || count > kMaximumPrimitives)
        return 0;
    ImDrawList* draw_list = ImGui::GetBackgroundDrawList();
    for (std::size_t index{}; index != count; ++index) {
        const auto& primitive = primitives[index];
        if (primitive.struct_size < sizeof(primitive) ||
            !std::isfinite(primitive.x) || !std::isfinite(primitive.y) ||
            !std::isfinite(primitive.width) || !std::isfinite(primitive.height) ||
            !std::isfinite(primitive.thickness))
            return 0;
        const ImVec2 first(primitive.x, primitive.y);
        if (primitive.kind == ANOMALY_UI_SCREEN_PRIMITIVE_V1_LINE) {
            draw_list->AddLine(
                first, ImVec2(primitive.width, primitive.height),
                primitive.color_rgba,
                primitive.thickness > 0.0F ? primitive.thickness : 1.0F);
        } else if (primitive.kind == ANOMALY_UI_SCREEN_PRIMITIVE_V1_FILLED_RECT) {
            draw_list->AddRectFilled(
                first, ImVec2(first.x + primitive.width, first.y + primitive.height),
                primitive.color_rgba);
        } else if (primitive.kind == ANOMALY_UI_SCREEN_PRIMITIVE_V1_OUTLINE_RECT) {
            draw_list->AddRect(
                first, ImVec2(first.x + primitive.width, first.y + primitive.height),
                primitive.color_rgba, 0.0F, 0,
                primitive.thickness > 0.0F ? primitive.thickness : 1.0F);
        } else if (primitive.kind == ANOMALY_UI_SCREEN_PRIMITIVE_V1_FILLED_CIRCLE) {
            if (!(primitive.width > 0.0F)) return 0;
            draw_list->AddCircleFilled(first, primitive.width, primitive.color_rgba);
        } else if (primitive.kind == ANOMALY_UI_SCREEN_PRIMITIVE_V1_OUTLINE_CIRCLE) {
            if (!(primitive.width > 0.0F)) return 0;
            draw_list->AddCircle(
                first, primitive.width, primitive.color_rgba, 0,
                primitive.thickness > 0.0F ? primitive.thickness : 1.0F);
        } else {
            return 0;
        }
    }
    return 1;
}

int ANOMALY_CALL GetLayoutMetrics(void*, AnomalyUiLayoutMetricsV1* metrics) {
    if (metrics == nullptr || metrics->struct_size < sizeof(*metrics)) return 0;
    const auto available = ImGui::GetContentRegionAvail();
    const auto& style = ImGui::GetStyle();
    *metrics = {sizeof(*metrics), 0, available.x, available.y, ImGui::GetCursorPosX(),
        ImGui::GetFontSize(), ImGui::GetFrameHeight(), style.ItemSpacing.x,
        style.ItemSpacing.y, style.FramePadding.x, style.CellPadding.x, style.CellPadding.y,
        glass::TabBarTrailingHeight()};
    return 1;
}

void ANOMALY_CALL DrawScreenText(void*, float x, float y, AnomalyStringViewV1 text,
    std::uint32_t color, float font_size) {
    if (text.data == nullptr || text.size == 0) return;
    ImGui::GetBackgroundDrawList()->AddText(ImGui::GetFont(),
        font_size > 0.0F ? font_size : ImGui::GetFontSize(), OverlayPoint(x, y), color,
        text.data, text.data + text.size);
}

const AnomalyUiServiceV1 kUiService{
    sizeof(AnomalyUiServiceV1), ANOMALY_UI_SERVICE_V1_VERSION, nullptr,
    SetNextWindowSize, BeginWindow, EndWindow, Text, Button, DrawEntityBbox,
    Checkbox, SliderFloat, ColorEdit4, DrawEntityBox3d, DrawEntityLabel,
    Separator, BeginChild, EndChild, BeginTable, TableNextRow, TableNextColumn,
    EndTable, BeginMenu, EndMenu, OpenPopup, BeginPopupModal, EndPopup,
    CloseCurrentPopup, FilterMatch, FrameState,
    SetNextWindowSizeConstraints, GetWindowSize, InputUInt32, InputDouble,
    DeveloperModeEnabled, InputText, ButtonEnabled, SameLine, SetCursorPosX, TextLink,
    BeginTabBar, BeginTabItem, EndTabItem, EndTabBar,
    TextWrapped, BeginChildAutoFitY, SliderFloatEnabled, SetNextItemWidth,
    OverlayViewportSize, OverlayGlass, OverlayRectFilled, OverlayLine, OverlayCircle,
    OverlayRingSector, OverlayMeasureText, OverlayText, OverlayGlassRingSector,
    DrawScreenPrimitives, CheckboxSquare, ButtonSelected, GetLayoutMetrics, DrawScreenText,
    ButtonOverLastItem};

}  // namespace

const AnomalyUiServiceV1* HostUiServiceTable() noexcept {
    return &kUiService;
}

void SetHostUiMenusCollapsed(bool collapsed) noexcept {
    g_menus_collapsed.store(collapsed);
    g_menu_state_pending.store(true);
}

bool HostUiMenusCollapsed() noexcept { return g_menus_collapsed.load(); }

void SetHostUiAllHidden(bool hidden) noexcept { g_all_hidden.store(hidden); }

bool HostUiAllHidden() noexcept { return g_all_hidden.load(); }

void RequestHostUiManagementExpansion() noexcept {
    g_management_expansion_requested.store(true);
    SetHostUiMenusCollapsed(false);
}

bool ConsumeHostUiManagementExpansionRequest() noexcept {
    return g_management_expansion_requested.exchange(false);
}

bool HostUiMenusCaptureMouse() noexcept {
    // While the platform menu is expanded the cursor must always be owned by
    // the overlay. The Automatic policy's WantCaptureMouse gate deadlocks here:
    // when the game hides the cursor it never lands on an ImGui window, so
    // capture stays false, NoMouse is set, ImGui ignores the mouse, and
    // WantCaptureMouse can never become true again.
    return !g_all_hidden.load() && !g_menus_collapsed.load();
}

void SetHostUiInputCapturePolicy(const PlatformInputCapturePolicy policy) noexcept {
    g_input_capture_policy.store(policy);
}

void SetHostUiDeveloperMode(const bool enabled) noexcept {
    g_developer_mode.store(enabled);
}

bool HostUiDeveloperModeEnabled() noexcept { return g_developer_mode.load(); }

void SetHostUiPluginDrawSuppressed(const bool suppressed) noexcept {
    g_plugin_draw_suppressed.store(suppressed);
}

bool HostUiPluginDrawSuppressed() noexcept {
    return g_all_hidden.load() || g_plugin_draw_suppressed.load();
}

std::optional<std::string> ConsumeHostUiExternalUrlRequest() noexcept {
    std::scoped_lock lock(g_external_url_mutex);
    std::optional<std::string> request;
    request.swap(g_pending_external_url);
    return request;
}

bool HostUiCurrentWindowLocked() noexcept {
    ImGuiWindow* const window = CurrentHostWindow();
    if (window == nullptr) return false;
    const auto found = g_window_locks.find(window->ID);
    return found != g_window_locks.end() && found->second;
}

void SetHostUiCurrentWindowLocked(const bool locked) noexcept {
    ImGuiWindow* const window = CurrentHostWindow();
    if (window == nullptr) return;
    g_window_locks[window->ID] = locked;
}

void PrepareHostUiFrame() noexcept {
    g_apply_menu_state.Set(!g_all_hidden.load() && g_menu_state_pending.exchange(false));
    g_frame_menus_collapsed.Set(g_menus_collapsed.load());
}

bool UpdateHostUiWindowState() noexcept {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window == nullptr) return true;
    if (window->TitleBarHeight <= 0.0F) {
        if (window->Collapsed) ImGui::SetWindowCollapsed(window, false, ImGuiCond_Always);
        return true;
    }
    bool& locked = g_window_locks[window->ID];
    if (window->TitleBarHeight > 0.0F && DrawWindowLockButton(*window, locked)) locked = !locked;
    if (locked) {
        if (window->Collapsed) ImGui::SetWindowCollapsed(window, false, ImGuiCond_Always);
    } else if (g_frame_menus_collapsed.Get()) {
        if (!window->Collapsed) ImGui::SetWindowCollapsed(window, true, ImGuiCond_Always);
    } else if (g_apply_menu_state.Get() && window->Collapsed) {
        ImGui::SetWindowCollapsed(window, false, ImGuiCond_Always);
    }
    return !window->Collapsed;
}

}  // namespace anomaly
