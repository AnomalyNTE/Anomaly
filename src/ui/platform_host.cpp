#include "anomaly/game_update_gate.hpp"
#include "platform_host.hpp"

#include "anomaly/host_ui_service.hpp"
#include "anomaly/embedded_artwork.hpp"
#include "anomaly/liquid_glass.hpp"
#include "anomaly/adapter_service_registry.hpp"
#include "anomaly/platform_ui_layout.hpp"
#include "anomaly/platform_ui_model.hpp"
#include "anomaly/platform_ui_input_policy.hpp"
#include "anomaly/platform_ui_theme.hpp"
#include "anomaly/platform_notice.hpp"
#include "anomaly/plugin_scope.hpp"
#include "anomaly/ui_resource_decoder.hpp"
#include "anomaly/ui_resource_registry.hpp"
#include "anomaly/ue5_nte_adapter.hpp"
#include "plugin_manager.hpp"

#include <Windows.h>
#include <objbase.h>
#include <shobjidl.h>
#include <wrl/client.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <shellapi.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <backends/imgui_impl_dx11.h>
#include <backends/imgui_impl_win32.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <deque>
#include <fstream>
#include <functional>
#include <limits>
#include <memory>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(
    HWND window, UINT message, WPARAM wparam, LPARAM lparam);
extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace ue5mem {
namespace {

// Half extent of the clip rectangle a theme sticker draws under. It is far
// larger than any display so the clip never becomes the thing that cuts a
// sticker off; the renderer clamps every command to the swap chain anyway.
constexpr float kThemeStickerClipExtent = 16384.0f;

struct HostWindow {
    HWND window{};
    PlatformWindowAppearance appearance;
    HWND target{};
    ID3D11Device* device{};
    ID3D11DeviceContext* context{};
    IDXGISwapChain* swap_chain{};
    ID3D11RenderTargetView* render_target{};
    ID3D11ShaderResourceView* header_logo{};
    std::shared_ptr<std::string> imgui_ini_path;
    // Whether the compositor honoured the swap chain's alpha. Placement depends
    // on it: a window that failed to become transparent must stay a small panel
    // rather than an opaque sheet over the whole game.
    bool alpha_composited{};
    bool all_hidden_region{};
    // The panel rectangles the window region was last built from. Rebuilding it
    // every frame would be wasted work; this is what says when it changed.
    std::vector<std::array<LONG, 4>> region_panels;
    // Keeps the composition-root owner mapped if an in-flight game tick
    // exceeds the bounded host shutdown handoff.
    std::shared_ptr<PluginManager> plugin_owner;
    bool visible{};
    unsigned toggle_key{VK_INSERT};
    anomaly::PlatformMenuHotkey menu_hotkey;
    unsigned hide_all_key{VK_DELETE};
    anomaly::PlatformMenuHotkey hide_all_hotkey;
    bool attached{};
};

HostWindow* g_window{};
ID3D11ShaderResourceView* g_standalone_header_logo{};

// A standalone host can outlive its worker when a game tick is still inside
// plugin code. Keep a process-boundary owner token so the composition root can
// report that generation as quarantined even though the native window itself
// is retained through a raw Win32 handle/global pointer.
struct StandaloneHostQuarantine final {
    std::mutex mutex;
    std::vector<std::shared_ptr<PluginManager>> owners;
};

StandaloneHostQuarantine* GetStandaloneHostQuarantine() noexcept {
    static auto* registry = []() noexcept -> StandaloneHostQuarantine* {
        try {
            return new StandaloneHostQuarantine();
        } catch (...) {
            return nullptr;
        }
    }();
    return registry;
}

void RetainStandaloneHostOwner(const std::shared_ptr<PluginManager>& owner) noexcept {
    if (owner == nullptr) return;
    auto* registry = GetStandaloneHostQuarantine();
    if (registry == nullptr) return;
    try {
        std::lock_guard<std::mutex> lock(registry->mutex);
        const auto found = std::ranges::find_if(registry->owners, [&owner](const auto& retained) {
            return retained.get() == owner.get();
        });
        if (found == registry->owners.end()) registry->owners.push_back(owner);
    } catch (...) {
        // HostWindow::plugin_owner remains a second lifetime fence when the
        // diagnostic registry cannot allocate.
    }
}

bool IsStandaloneHostQuarantined(const PluginManager* owner) noexcept {
    auto* registry = GetStandaloneHostQuarantine();
    if (registry == nullptr) return false;
    std::lock_guard<std::mutex> lock(registry->mutex);
    if (owner == nullptr) return !registry->owners.empty();
    return std::ranges::any_of(registry->owners, [owner](const auto& retained) {
        return retained != nullptr && retained.get() == owner;
    });
}

struct WindowCandidate {
    HWND window{};
    long long area{};
};

BOOL CALLBACK FindWindowCallback(HWND window, LPARAM parameter) {
    DWORD process_id{};
    GetWindowThreadProcessId(window, &process_id);
    if (process_id != GetCurrentProcessId() || !IsWindowVisible(window) ||
        GetWindow(window, GW_OWNER) != nullptr) {
        return TRUE;
    }
    RECT rectangle{};
    if (!GetClientRect(window, &rectangle)) return TRUE;
    const auto area = static_cast<long long>(rectangle.right - rectangle.left) *
                      static_cast<long long>(rectangle.bottom - rectangle.top);
    auto& candidate = *reinterpret_cast<WindowCandidate*>(parameter);
    if (area > candidate.area) candidate = {window, area};
    return TRUE;
}

HWND FindProcessWindow() {
    WindowCandidate candidate;
    EnumWindows(FindWindowCallback, reinterpret_cast<LPARAM>(&candidate));
    return candidate.window;
}

// Restricts the window to the rectangles the overlay actually draws into.
//
// A window spanning the whole client area would otherwise swallow every click,
// including the ones meant for the game. WS_EX_TRANSPARENT looks like the answer
// but only passes mouse events through for layered windows, and layering
// redirects the window to a surface a D3D swap chain never presents into. A
// window region clips hit-testing as well as painting on an ordinary window, so
// whatever the overlay leaves empty belongs to the game again.
//
// Drags survive this because the backend takes the mouse capture on button
// down, and a captured window keeps receiving input regardless of its region.
void UpdateHostWindowRegion(HostWindow& host) {
    if (anomaly::HostUiAllHidden()) {
        if (!host.all_hidden_region) {
            HRGN region = CreateRectRgn(0, 0, 0, 0);
            if (region != nullptr) {
                if (SetWindowRgn(host.window, region, TRUE) != 0) host.all_hidden_region = true;
                else DeleteObject(region);
            }
        }
        return;
    }
    if (host.all_hidden_region) {
        SetWindowRgn(host.window, nullptr, TRUE);
        host.all_hidden_region = false;
        host.region_panels.clear();
    }
    if (!host.attached) return;
    const ImGuiContext* context = ImGui::GetCurrentContext();
    if (context == nullptr) return;
    std::vector<std::array<LONG, 4>> panels;
    for (const ImGuiWindow* window : context->Windows) {
        if (window == nullptr || !window->WasActive || window->Hidden) continue;
        if ((window->Flags & ImGuiWindowFlags_ChildWindow) != 0) continue;
        const ImRect bounds = window->Rect();
        const std::array<LONG, 4> panel{
            static_cast<LONG>(std::floor(bounds.Min.x)),
            static_cast<LONG>(std::floor(bounds.Min.y)),
            static_cast<LONG>(std::ceil(bounds.Max.x)),
            static_cast<LONG>(std::ceil(bounds.Max.y))};
        if (panel[2] <= panel[0] || panel[3] <= panel[1]) continue;
        panels.push_back(panel);
    }
    if (panels == host.region_panels) return;
    host.region_panels = panels;
    if (panels.empty()) {
        // Nothing is being drawn. An empty region would make the window vanish
        // in a way that also drops the swap chain's output, so keep a single
        // pixel and leave the rest of the client area to the game.
        SetWindowRgn(host.window, CreateRectRgn(0, 0, 1, 1), TRUE);
        return;
    }
    HRGN region = CreateRectRgn(panels[0][0], panels[0][1], panels[0][2], panels[0][3]);
    if (region == nullptr) return;
    for (std::size_t index = 1; index < panels.size(); ++index) {
        const auto& panel = panels[index];
        HRGN addition = CreateRectRgn(panel[0], panel[1], panel[2], panel[3]);
        if (addition == nullptr) continue;
        CombineRgn(region, region, addition, RGN_OR);
        DeleteObject(addition);
    }
    // The window manager owns the region from here, so it must not be deleted.
    if (SetWindowRgn(host.window, region, TRUE) == 0) DeleteObject(region);
}

bool PlaceAttachedWindow(HostWindow& host) {
    if (!host.attached) return true;
    if (!IsWindow(host.target)) return false;
    RECT client{};
    POINT origin{};
    if (!GetClientRect(host.target, &client) || !ClientToScreen(host.target, &origin)) return false;
    const int client_width = client.right - client.left;
    const int client_height = client.bottom - client.top;
    if (client_width <= 0 || client_height <= 0) return true;
    // Cover the whole client area once the window is transparent, so panels can
    // be moved anywhere over the game. Clamping to a centred box was what
    // confined the panels to one rectangle, which only made sense while the
    // window was an opaque sheet that would otherwise have hidden the game.
    const bool full_client = host.alpha_composited;
    const int width = full_client
        ? client_width : std::max(320, std::min(1080, client_width - 32));
    const int height = full_client
        ? client_height : std::max(240, std::min(720, client_height - 32));
    const int left = full_client ? origin.x : origin.x + (client_width - width) / 2;
    const int top = full_client ? origin.y : origin.y + (client_height - height) / 2;
    return SetWindowPos(
               host.window, HWND_TOP, left, top, width, height,
               SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW) != FALSE;
}

void ReleaseRenderTarget(HostWindow& host) {
    if (host.render_target != nullptr) {
        host.render_target->Release();
        host.render_target = nullptr;
    }
}

bool CreateRenderTarget(HostWindow& host) {
    ID3D11Texture2D* back_buffer{};
    if (FAILED(host.swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer)))) return false;
    const HRESULT result = host.device->CreateRenderTargetView(back_buffer, nullptr, &host.render_target);
    back_buffer->Release();
    return SUCCEEDED(result);
}

LRESULT WINAPI WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (g_window != nullptr && window == g_window->window) {
        if (message == WM_KEYDOWN || message == WM_SYSKEYDOWN) {
            const unsigned virtual_key = wparam == VK_SHIFT
                ? MapVirtualKeyW(static_cast<UINT>((lparam >> 16U) & 0xffU), MAPVK_VSC_TO_VK_EX)
                : static_cast<unsigned>(wparam);
            g_window->menu_hotkey.RecordKeyDown(
                virtual_key, (lparam & 0x40000000L) != 0);
            g_window->hide_all_hotkey.RecordKeyDown(
                virtual_key, (lparam & 0x40000000L) != 0);
        } else if (message == WM_KILLFOCUS ||
                   (message == WM_ACTIVATEAPP && wparam == FALSE)) {
            g_window->menu_hotkey.Reset();
            g_window->hide_all_hotkey.Reset();
        }
    }
    if (!anomaly::HostUiAllHidden() &&
        ImGui_ImplWin32_WndProcHandler(window, message, wparam, lparam)) return TRUE;
    switch (message) {
    case WM_COMMAND:
        if (lparam == 0 && g_window != nullptr && g_window->appearance.menu_command) {
            g_window->appearance.menu_command(window, LOWORD(wparam));
            return 0;
        }
        break;
    case WM_SIZE:
        if (g_window != nullptr && g_window->device != nullptr && wparam != SIZE_MINIMIZED) {
            // ResizeBuffers requires every backbuffer reference to be unbound.
            // Leaving the RTV on the output-merger can expose the default white
            // client background while Windows resizes the standalone preview.
            g_window->context->OMSetRenderTargets(0, nullptr, nullptr);
            g_window->context->ClearState();
            g_window->context->Flush();
            ReleaseRenderTarget(*g_window);
            if (SUCCEEDED(g_window->swap_chain->ResizeBuffers(
                    0, static_cast<UINT>(LOWORD(lparam)), static_cast<UINT>(HIWORD(lparam)),
                    DXGI_FORMAT_UNKNOWN, 0))) {
                static_cast<void>(CreateRenderTarget(*g_window));
            }
        }
        return 0;
    case WM_ERASEBKGND:
        // The D3D swap chain owns client painting. Suppress a GDI white flash
        // between a native resize and the next rendered frame.
        return 1;
    case WM_SYSCOMMAND:
        if ((wparam & 0xfff0) == SC_KEYMENU && GetMenu(window) == nullptr) return 0;
        break;
    case WM_CLOSE:
        if (g_window != nullptr) {
            if (g_window->appearance.close_exits) {
                PostQuitMessage(0);
                return 0;
            }
            g_window->visible = false;
            ShowWindow(window, SW_HIDE);
        }
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

void DestroyDevice(HostWindow& host);

// Asks the desktop compositor to honour the swap chain's alpha channel.
//
// An empty blur region is the long-standing way to get per-pixel alpha on an
// ordinary window. The alternative, WS_EX_LAYERED, cannot be used here: it
// redirects the window onto a surface that a D3D swap chain never presents
// into, which shows up as an opaque rectangle where the overlay should be.
//
// Resolved at run time because the process may be running against the
// framework's own forwarding dwmapi, and because losing transparency is not
// worth failing over.
bool EnableHostWindowTransparency(HWND window) noexcept {
    if (window == nullptr) return false;
    using EnableBlurBehind = HRESULT(WINAPI*)(HWND, const DWM_BLURBEHIND*);
    const HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    if (dwm == nullptr) return false;
    const auto enable_blur_behind =
        reinterpret_cast<EnableBlurBehind>(GetProcAddress(dwm, "DwmEnableBlurBehindWindow"));
    if (enable_blur_behind == nullptr) return false;
    const HRGN region = CreateRectRgn(0, 0, -1, -1);
    DWM_BLURBEHIND blur{};
    blur.dwFlags = DWM_BB_ENABLE | DWM_BB_BLURREGION;
    blur.fEnable = TRUE;
    blur.hRgnBlur = region;
    const HRESULT result = enable_blur_behind(window, &blur);
    if (region != nullptr) DeleteObject(region);
    return SUCCEEDED(result);
}

bool CreateDevice(HostWindow& host) {    DXGI_SWAP_CHAIN_DESC description{};
    description.BufferCount = 2;
    description.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    description.OutputWindow = host.window;
    description.SampleDesc.Count = 1;
    description.Windowed = TRUE;
    description.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    const std::array<D3D_FEATURE_LEVEL, 2> levels{
        D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL selected{};
    const HRESULT result = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels.data(),
        static_cast<UINT>(levels.size()), D3D11_SDK_VERSION, &description, &host.swap_chain,
        &host.device, &selected, &host.context);
    if (FAILED(result) || !CreateRenderTarget(host)) {
        // D3D11CreateDeviceAndSwapChain may have produced a partially usable
        // device before render-target creation fails. Release every interface
        // here so callers can safely destroy only the window/class.
        DestroyDevice(host);
        return false;
    }
    return true;
}

void DestroyDevice(HostWindow& host) {
    ReleaseRenderTarget(host);
    if (host.header_logo != nullptr) {
        if (g_standalone_header_logo == host.header_logo) g_standalone_header_logo = nullptr;
        host.header_logo->Release();
        host.header_logo = nullptr;
    }
    if (host.swap_chain != nullptr) {
        host.swap_chain->Release();
        host.swap_chain = nullptr;
    }
    if (host.context != nullptr) {
        host.context->Release();
        host.context = nullptr;
    }
    if (host.device != nullptr) {
        host.device->Release();
        host.device = nullptr;
    }
}

std::optional<std::uintptr_t> ParseAddress(const char* text) {
    if (text == nullptr || *text == '\0') return std::nullopt;
    std::string_view value(text);
    int base = 10;
    if (value.size() > 2 && value[0] == '0' && (value[1] == 'x' || value[1] == 'X')) {
        value.remove_prefix(2);
        base = 16;
    }
    std::uintptr_t result{};
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result, base);
    return parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size()
        ? std::optional<std::uintptr_t>(result)
        : std::nullopt;
}

std::optional<std::vector<std::uint8_t>> ParseBytes(std::string_view text) {
    std::vector<std::uint8_t> result;
    std::size_t cursor{};
    while (cursor < text.size()) {
        while (cursor < text.size() && std::isspace(static_cast<unsigned char>(text[cursor]))) ++cursor;
        if (cursor == text.size()) break;
        const auto end = text.find_first_of(" \t\r\n,", cursor);
        const auto token = text.substr(cursor, end == std::string_view::npos ? text.size() - cursor : end - cursor);
        unsigned value{};
        const auto parsed = std::from_chars(token.data(), token.data() + token.size(), value, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != token.data() + token.size() || value > 0xff) {
            return std::nullopt;
        }
        result.push_back(static_cast<std::uint8_t>(value));
        cursor = end == std::string_view::npos ? text.size() : end + 1;
    }
    return result.empty() ? std::nullopt : std::optional<std::vector<std::uint8_t>>(std::move(result));
}

[[nodiscard]] ImVec2 Offset(const ImVec2 position, const float x, const float y) noexcept {
    return {position.x + x, position.y + y};
}

[[nodiscard]] float PlatformUiScale() noexcept {
    const float scale = ImGui::GetIO().FontGlobalScale;
    return std::isfinite(scale) && scale > 0.0f ? scale : 1.0f;
}

[[nodiscard]] float Scaled(const float value) noexcept {
    return value * PlatformUiScale();
}

[[nodiscard]] ImVec2 Scaled(const float x, const float y) noexcept {
    return {Scaled(x), Scaled(y)};
}

[[nodiscard]] ImVec2 ScaledOffset(
    const ImVec2 position, const float x, const float y) noexcept {
    return Offset(position, Scaled(x), Scaled(y));
}

[[nodiscard]] float AvailableItemWidth(
    const float reserved = 0.0f,
    const float maximum = (std::numeric_limits<float>::max)()) noexcept {
    const float available =
        (std::max)(1.0f, ImGui::GetContentRegionAvail().x - Scaled(reserved));
    return (std::min)(available,
        maximum == (std::numeric_limits<float>::max)() ? maximum : Scaled(maximum));
}

[[nodiscard]] ImVec2 FillAvailableSize(
    const float height,
    const float reserved = 0.0f,
    const float maximum = (std::numeric_limits<float>::max)()) noexcept {
    return {AvailableItemWidth(reserved, maximum), Scaled(height)};
}

void SetAvailableItemWidth(
    const float reserved = 0.0f,
    const float maximum = (std::numeric_limits<float>::max)()) noexcept {
    ImGui::SetNextItemWidth(AvailableItemWidth(reserved, maximum));
}

[[nodiscard]] std::string EncodeUtf8(const char32_t codepoint) {
    std::string result;
    if (codepoint <= 0x7fU) {
        result.push_back(static_cast<char>(codepoint));
    } else if (codepoint <= 0x7ffU) {
        result.push_back(static_cast<char>(0xc0U | (codepoint >> 6U)));
        result.push_back(static_cast<char>(0x80U | (codepoint & 0x3fU)));
    } else if (codepoint <= 0xffffU) {
        result.push_back(static_cast<char>(0xe0U | (codepoint >> 12U)));
        result.push_back(static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3fU)));
        result.push_back(static_cast<char>(0x80U | (codepoint & 0x3fU)));
    }
    return result;
}

enum class ShellGlyph : std::size_t {
    Package,
    Layers,
    Shield,
    Terminal,
    Settings,
    Refresh,
    More,
    ChevronDown,
    ChevronUp,
    ChevronLeft,
    ChevronRight,
    Pin,
    Search,
    Close,
    Play,
    Stop,
    Eye,
    EyeOff,
    Check,
    Warning,
    Info,
    Copy,
    Activity,
    Star,
    StarFilled,
    Count,
};

// The one codepoint table behind ShellGlyphText, so glyph drawing can also ask
// for the font metrics of a specific icon.
[[nodiscard]] const std::array<char32_t, static_cast<std::size_t>(ShellGlyph::Count)> &
ShellGlyphCodepoints() {
    static const std::array<char32_t, static_cast<std::size_t>(ShellGlyph::Count)> codepoints = [] {
        std::array<char32_t, static_cast<std::size_t>(ShellGlyph::Count)> values{};
        values[static_cast<std::size_t>(ShellGlyph::Package)] = 0xe7b8;
        values[static_cast<std::size_t>(ShellGlyph::Layers)] = 0xe81e;
        values[static_cast<std::size_t>(ShellGlyph::Shield)] = 0xea18;
        values[static_cast<std::size_t>(ShellGlyph::Terminal)] = 0xe756;
        values[static_cast<std::size_t>(ShellGlyph::Settings)] = 0xe713;
        values[static_cast<std::size_t>(ShellGlyph::Refresh)] = 0xe72c;
        values[static_cast<std::size_t>(ShellGlyph::More)] = 0xe712;
        values[static_cast<std::size_t>(ShellGlyph::ChevronDown)] = 0xe70d;
        values[static_cast<std::size_t>(ShellGlyph::ChevronUp)] = 0xe70e;
        values[static_cast<std::size_t>(ShellGlyph::ChevronLeft)] = 0xe76b;
        values[static_cast<std::size_t>(ShellGlyph::ChevronRight)] = 0xe76c;
        values[static_cast<std::size_t>(ShellGlyph::Pin)] = 0xe718;
        values[static_cast<std::size_t>(ShellGlyph::Search)] = 0xe721;
        values[static_cast<std::size_t>(ShellGlyph::Close)] = 0xe711;
        values[static_cast<std::size_t>(ShellGlyph::Play)] = 0xe768;
        values[static_cast<std::size_t>(ShellGlyph::Stop)] = 0xe71a;
        values[static_cast<std::size_t>(ShellGlyph::Eye)] = 0xe890;
        values[static_cast<std::size_t>(ShellGlyph::EyeOff)] = 0xe8a9;
        values[static_cast<std::size_t>(ShellGlyph::Check)] = 0xe73e;
        values[static_cast<std::size_t>(ShellGlyph::Warning)] = 0xe7ba;
        values[static_cast<std::size_t>(ShellGlyph::Info)] = 0xe946;
        values[static_cast<std::size_t>(ShellGlyph::Copy)] = 0xe8c8;
        values[static_cast<std::size_t>(ShellGlyph::Activity)] = 0xe9d9;
        values[static_cast<std::size_t>(ShellGlyph::Star)] = 0xe734;
        values[static_cast<std::size_t>(ShellGlyph::StarFilled)] = 0xe735;
        return values;
    }();
    return codepoints;
}

[[nodiscard]] const char* ShellGlyphText(const ShellGlyph glyph) {
    static const std::array<std::string, static_cast<std::size_t>(ShellGlyph::Count)> glyphs = [] {
        std::array<std::string, static_cast<std::size_t>(ShellGlyph::Count)> values;
        for (std::size_t index = 0; index < values.size(); ++index) {
            values[index] = EncodeUtf8(ShellGlyphCodepoints()[index]);
        }
        return values;
    }();
    return glyphs[static_cast<std::size_t>(glyph)].c_str();
}

constexpr std::string_view kPlatformUiWindowOwner = "anomaly.host.platform-ui";
constexpr std::string_view kPlatformUiWindowId = "management-shell";
constexpr std::uint64_t kPlatformUiWindowGeneration = 1;
constexpr float kPluginFavoriteButtonWidth = 30.0f;
constexpr float kPluginActionGap = 6.0f;
// The favorite marker next to a plugin name is a fraction of the base font so
// it reads as a badge on the label rather than a second title.
constexpr float kFavoriteStarScale = 0.85f;
// The detail toggle keeps the 30x30 hit box but draws a noticeably larger star,
// because the icon font's ink is smaller than its advance.
constexpr float kFavoriteStarButtonScale = 1.45f;
constexpr float kPlatformHeaderHeight = 52.0f;
constexpr float kPlatformHeaderLogoSize = 30.0f;
constexpr float kPlatformHeaderActionColumnWidth = 110.0f;
constexpr float kPlatformToastHeight = 38.0f;
constexpr float kPlatformToastBottomMargin = 14.0f;
// Height above the bottom of the shell that the floating tab bar covers, plus
// a gap; toasts rise above it.
constexpr float kPlatformTabBarReserve = 82.0f;
constexpr float kPlatformGloballyCollapsedWidth = 132.0f;
constexpr float kPlatformInitialShellWidth = 1180.0f;
constexpr float kPlatformInitialShellHeight = 700.0f;
constexpr float kPlatformStandardShellWidth = 900.0f;
constexpr float kPlatformStandardShellHeight = 600.0f;
constexpr float kPlatformMinimumShellWidth = 760.0f;
constexpr float kPlatformMinimumShellHeight = 500.0f;
constexpr float kPlatformMaximumShellWidth = 1560.0f;
constexpr float kPlatformMaximumShellHeight = 900.0f;
constexpr float kPlatformShellViewportMargin = 12.0f;

struct ContactInformation final {
    std::string repository_label;
    std::string repository_url;
    std::string discord_label;
    std::string discord_url;
};

[[nodiscard]] std::optional<ContactInformation> LoadContactInformation(
    const std::filesystem::path& path) noexcept {
    try {
        std::ifstream input(path, std::ios::binary);
        if (!input) return std::nullopt;
        const nlohmann::json document = nlohmann::json::parse(input);
        if (document.at("schemaVersion").get<int>() != 1) return std::nullopt;
        const nlohmann::json& repository = document.at("repository");
        ContactInformation contact{
            repository.at("label").get<std::string>(),
            repository.at("url").get<std::string>(),
        };
        if (contact.repository_label.empty() || contact.repository_url.empty()) {
            return std::nullopt;
        }
        if (const auto discord = document.find("discord"); discord != document.end()) {
            contact.discord_label = discord->at("label").get<std::string>();
            contact.discord_url = discord->at("url").get<std::string>();
        }
        return contact;
    } catch (...) {
        return std::nullopt;
    }
}

[[nodiscard]] std::vector<std::uint8_t> LoadEmbeddedLogoBytes() noexcept {
    try {
        const auto& bytes = anomaly::artwork::kPlatformLogo;
        return {bytes.begin(), bytes.end()};
    } catch (...) {
        return {};
    }
}

// The game path uploads this host-owned image through the D3D12 resource backend. The standalone D3D11 host
// has no generic resource backend, so keep an equivalent local shader-resource view for the same bytes.
[[nodiscard]] bool StartsWith(
    const std::string_view value, const std::string_view prefix) noexcept {
    return value.size() >= prefix.size() && value.substr(0, prefix.size()) == prefix;
}

[[nodiscard]] bool OpenExternalUrl(const std::string& url) noexcept {
    if (!StartsWith(url, "https://") && !StartsWith(url, "http://")) return false;
    const int required = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, url.c_str(), static_cast<int>(url.size()),
        nullptr, 0);
    if (required <= 0) return false;
    std::wstring wide(static_cast<std::size_t>(required), L'\0');
    if (MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, url.c_str(), static_cast<int>(url.size()),
            wide.data(), required) != required) {
        return false;
    }
    return reinterpret_cast<INT_PTR>(ShellExecuteW(
               nullptr, L"open", wide.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
}
[[nodiscard]] bool CreateStandaloneHeaderLogo(HostWindow& host) noexcept {
    try {
        if (host.device == nullptr) return false;
        const std::vector<std::uint8_t> encoded = LoadEmbeddedLogoBytes();
        const anomaly::UiImageDecodeResult decoded = anomaly::DecodeUiImageRgba8(encoded);
        if (!decoded || decoded.image.width == 0 || decoded.image.height == 0 ||
            decoded.image.pixels.empty()) {
            return false;
        }

        D3D11_TEXTURE2D_DESC description{};
        description.Width = decoded.image.width;
        description.Height = decoded.image.height;
        description.MipLevels = 1;
        description.ArraySize = 1;
        description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        description.SampleDesc.Count = 1;
        description.Usage = D3D11_USAGE_DEFAULT;
        description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA data{};
        data.pSysMem = decoded.image.pixels.data();
        data.SysMemPitch = decoded.image.width * 4U;

        ID3D11Texture2D* texture{};
        if (FAILED(host.device->CreateTexture2D(&description, &data, &texture)) || texture == nullptr) {
            return false;
        }
        ID3D11ShaderResourceView* view{};
        const HRESULT result = host.device->CreateShaderResourceView(texture, nullptr, &view);
        texture->Release();
        if (FAILED(result) || view == nullptr) return false;

        if (host.header_logo != nullptr) host.header_logo->Release();
        host.header_logo = view;
        g_standalone_header_logo = view;
        return true;
    } catch (...) {
        return false;
    }
}

[[nodiscard]] bool DrawStandaloneHeaderLogo(const float width, const float height) noexcept {
    if (g_standalone_header_logo == nullptr) return false;
    ImGui::Image(static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(g_standalone_header_logo)),
        ImVec2(width, height));
    return true;
}

anomaly::UiWindowRequest PlatformUiWindowRequest() {
    anomaly::UiWindowRequest request;
    request.id = std::string(kPlatformUiWindowId);
    request.title = "Anomaly Plugin Platform";
    request.persist_settings = true;
    request.initial_width = kPlatformInitialShellWidth;
    request.initial_height = kPlatformInitialShellHeight;
    // Viewport-specific minimum and maximum dimensions are applied while
    // drawing. Persisting them here would reject a valid size on a smaller
    // display or after a DPI change.
    request.constraints = {};
    request.default_open = true;
    return request;
}

// A theme image resolved into whatever the current host can draw with. The
// embedded surface owns a D3D12 or D3D11 swap chain and reaches the texture
// through the shared UI resource registry; the standalone surface owns its own
// D3D11 device and draws a view it created itself. Geometry and tinting are
// shared, so both resolve to the same quad.
struct ThemeImage final {
    anomaly::UiResourceHandle handle;
    ID3D11ShaderResourceView* standalone_view{};
    float width{};
    float height{};

    [[nodiscard]] bool Valid() const noexcept {
        return (handle || standalone_view != nullptr) && width > 0.0F && height > 0.0F;
    }
};

// What the render thread draws from: the parsed layout plus every image already
// resolved to a drawable target.
struct ThemeLayoutState final {
    std::uint64_t version{};
    bool available{};
    std::string message;
    anomaly::PlatformUiLayoutDocument layout;
    ThemeImage background;
    std::vector<ThemeImage> stickers;
};

// One parsed theme layout plus every image it names, already decoded on the
// worker. The layout worker publishes a new immutable cache whenever the file
// changes, so the render thread only swaps a shared pointer and never touches
// disk. Handing the registry decoded pixels rather than encoded bytes is what
// keeps host-owned theme art independent of the plugin resource worker: the
// render backend uploads an `Rgba8` payload directly.
struct ThemeLayoutCache final {
    std::uint64_t version{};
    bool available{};
    std::string message;
    anomaly::PlatformUiLayoutDocument layout;
    anomaly::UiRgba8Image background;
    std::vector<anomaly::UiRgba8Image> stickers;
};

struct ThemeLayoutFileStamp final {
    bool present{};
    std::filesystem::file_time_type write_time{};
    std::uintmax_t size{};
};

// One "open an image" request in the settings page. The modal dialog runs on the
// UI thread, because the shell picker aborts when this process opens it from a
// background thread; the copy, the layout write and the reload stay on the theme
// worker, which owns every file operation.
struct ThemeBackgroundPick final {
    bool cancelled{};
    std::filesystem::path source;
    std::string relative_path;
    std::string message;
};

// Copies the user's own picture into the runtime root, because a layout path has
// to stay relative and pass the resolver's traversal check. A file that already
// lives inside the root is referenced where it is instead of being duplicated.
// The wallpaper is a property of the whole interface, so the picture the user
// picks is stored in the shared layout rather than in one palette's file.
[[nodiscard]] std::filesystem::path SharedPlatformUiLayoutFile(
    const std::filesystem::path& runtime_root) noexcept {
    return runtime_root / std::filesystem::path(anomaly::kPlatformUiLayoutDirectory) /
        std::filesystem::path(anomaly::kPlatformUiLayoutSharedFileName);
}

// FNV-1a over the file bytes: the digest goes into the copied file's name, so
// importing the same picture twice reuses one copy instead of writing a second.
[[nodiscard]] bool HashFileContents(
    const std::filesystem::path& source, std::string& digest, std::string& error) noexcept {
    try {
        std::ifstream stream(source, std::ios::binary);
        if (!stream) {
            error = "cannot read the image";
            return false;
        }
        std::uint64_t hash = 1469598103934665603ULL;
        char buffer[65536];
        for (;;) {
            stream.read(buffer, sizeof(buffer));
            const std::streamsize count = stream.gcount();
            for (std::streamsize index = 0; index < count; ++index) {
                hash ^= static_cast<unsigned char>(buffer[static_cast<std::size_t>(index)]);
                hash *= 1099511628211ULL;
            }
            if (count < static_cast<std::streamsize>(sizeof(buffer))) break;
        }
        char text[17]{};
        std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(hash));
        digest = text;
        return true;
    } catch (...) {
        error = "cannot read the image";
        return false;
    }
}
bool ImportThemeBackground(
    const std::filesystem::path& runtime_root, const std::filesystem::path& source,
    std::string& relative_path, std::string& error) noexcept {
    try {
        std::error_code code;
        const std::filesystem::path relative =
            std::filesystem::relative(source, runtime_root, code);
        const std::wstring& raw = relative.native();
        if (!code && !relative.empty() &&
            raw.find(L"..") == std::wstring::npos && relative.is_relative()) {
            relative_path = relative.generic_string();
            return true;
        }
        std::string stem;
        for (const char character : source.stem().string()) {
            const bool safe = (character >= 'a' && character <= 'z') ||
                (character >= 'A' && character <= 'Z') ||
                (character >= '0' && character <= '9') || character == '-' ||
                character == '_';
            stem.push_back(safe ? character : '-');
        }
        if (stem.empty()) stem = "background";
        std::string extension = source.extension().string();
        std::transform(
            extension.begin(), extension.end(), extension.begin(),
            [](const unsigned char character) {
                return static_cast<char>(std::tolower(character));
            });
        if (extension.empty()) extension = ".png";
        std::string digest;
        if (!HashFileContents(source, digest, error)) return false;
        // User wallpapers live apart from the artwork a theme ships with.
        const std::filesystem::path directory = runtime_root / L"assets" / L"custom";
        std::filesystem::create_directories(directory, code);
        const std::filesystem::path target = directory / (stem + "-" + digest + extension);
        if (!std::filesystem::exists(target, code)) {
            std::filesystem::copy_file(
                source, target, std::filesystem::copy_options::overwrite_existing, code);
            if (code) {
                error = "cannot copy the image";
                return false;
            }
        }
        relative_path = "assets/custom/" + target.filename().string();
        return true;
    } catch (...) {
        error = "cannot import the image";
        return false;
    }
}

// The shell dialog is owned by the host window when the process has one, so it
// opens in front of the shell instead of looking like a second application.
// The shell file dialog only builds its view inside a single-threaded apartment
// and its modal loop pumps messages on whatever thread shows it. It therefore
// runs on the dedicated picker thread started alongside the layout worker, so
// the render loop never blocks while the user browses for a picture.
class StaComApartment final {
public:
    StaComApartment() noexcept
        : result_(
              CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)) {}
    ~StaComApartment() {
        if (SUCCEEDED(result_)) CoUninitialize();
    }
    [[nodiscard]] bool Usable() const noexcept { return SUCCEEDED(result_); }

private:
    HRESULT result_{};
};

// Runs on the picker thread, so everything it touches stays there.
void ShowThemeBackgroundDialog(std::filesystem::path& chosen, std::string& error) {
    const StaComApartment apartment;
    if (!apartment.Usable()) {
        error = "cannot initialize COM for the file dialog";
        return;
    }
    Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(
            CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
        error = "cannot create the file dialog";
        return;
    }
    DWORD options{};
    if (SUCCEEDED(dialog->GetOptions(&options))) {
        dialog->SetOptions(
            options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST);
    }
    constexpr COMDLG_FILTERSPEC filters[] = {
        {L"Images", L"*.png;*.jpg;*.jpeg;*.bmp;*.gif"}, {L"All files", L"*.*"}};
    dialog->SetFileTypes(ARRAYSIZE(filters), filters);
    dialog->SetTitle(L"Choose a background image");
    // An unowned shell dialog opens behind the shell or the game and its modal
    // loop can end before the user ever sees it, which leaves the picker thread
    // stuck in Show() and every later request silently ignored. Whatever window
    // is in front when the request arrives is the one the user is looking at, so
    // that is the window the dialog is made modal to. A window owned by another
    // process is not a valid parent, so only this process's windows qualify.
    HWND owner = GetForegroundWindow();
    if (owner != nullptr) {
        DWORD owner_process = 0;
        static_cast<void>(GetWindowThreadProcessId(owner, &owner_process));
        if (owner_process != GetCurrentProcessId()) owner = nullptr;
    }
    const HRESULT shown = dialog->Show(owner);
    // A cancelled dialog is not a failure, so it must not be reported as one.
    if (shown == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return;
    if (FAILED(shown)) {
        error = "the file dialog failed";
        return;
    }
    Microsoft::WRL::ComPtr<IShellItem> selected;
    if (FAILED(dialog->GetResult(&selected))) {
        error = "no file was selected";
        return;
    }
    PWSTR raw{};
    if (FAILED(selected->GetDisplayName(SIGDN_FILESYSPATH, &raw)) || raw == nullptr) {
        error = "the selected file has no filesystem path";
        return;
    }
    chosen = std::filesystem::path(raw);
    CoTaskMemFree(raw);
}
ThemeLayoutFileStamp ReadThemeLayoutStamp(const std::filesystem::path& path) noexcept {
    ThemeLayoutFileStamp stamp;
    std::error_code error;
    const auto write_time = std::filesystem::last_write_time(path, error);
    if (error) return stamp;
    const auto size = std::filesystem::file_size(path, error);
    if (error) return stamp;
    stamp.present = true;
    stamp.write_time = write_time;
    stamp.size = size;
    return stamp;
}

// Reads and decodes one layout image through the shared decoder, which already
// rejects reparse points, oversized files and non-regular files.
anomaly::UiRgba8Image ReadThemeLayoutImage(
    const std::filesystem::path& runtime_root, const std::string& relative_path) noexcept {
    try {
        std::filesystem::path resolved;
        if (!anomaly::ResolvePlatformUiLayoutPath(runtime_root, relative_path, resolved)) {
            return {};
        }
        const auto read = anomaly::ReadUiResourceBytes(
            resolved, anomaly::kDefaultUiResourceEncodedByteLimit);
        if (!read) return {};
        const auto decoded = anomaly::DecodeUiImageRgba8(read.bytes);
        if (!decoded) return {};
        return decoded.image;
    } catch (...) {
        return {};
    }
}

std::shared_ptr<ThemeLayoutCache> LoadThemeLayoutCache(
    const std::filesystem::path& runtime_root, const std::filesystem::path& layout_path,
    const std::uint64_t version) noexcept {
    auto cache = std::make_shared<ThemeLayoutCache>();
    cache->version = version;
    try {
        // A layout file that was never written is an empty layout, not a fault.
        // The settings page can only create one while the layout counts as
        // usable, so reporting absence as an error would lock the very controls
        // that produce the file. The document is created on first change.
        if (!std::filesystem::is_regular_file(layout_path)) {
            cache->available = true;
            return cache;
        }
        const auto read = anomaly::ReadUiResourceBytes(
            layout_path, anomaly::kPlatformUiLayoutMaximumBytes);
        if (!read) {
            cache->message = "the layout file could not be read";
            return cache;
        }
        const std::string text(
            reinterpret_cast<const char*>(read.bytes.data()), read.bytes.size());
        auto parsed = anomaly::ParsePlatformUiLayout(text);
        if (!parsed.ok) {
            cache->message = std::move(parsed.message);
            return cache;
        }
        cache->layout = std::move(parsed.layout);
        cache->available = true;
        // A theme file supplies the wallpaper that theme ships with, and an
        // enabled picture in the shared file is the one the user chose. The choice
        // wins, because otherwise the picker would look broken inside any theme
        // that ships artwork of its own. Clearing the choice is what brings the
        // shipped wallpaper back, and turning the fill mode off does exactly that.
        const std::filesystem::path shared = SharedPlatformUiLayoutFile(runtime_root);
        if (layout_path != shared) {
            if (const auto shared_read = anomaly::ReadUiResourceBytes(
                    shared, anomaly::kPlatformUiLayoutMaximumBytes)) {
                const std::string shared_text(
                    reinterpret_cast<const char*>(shared_read.bytes.data()),
                    shared_read.bytes.size());
                const auto shared_parsed = anomaly::ParsePlatformUiLayout(shared_text);
                if (shared_parsed.ok) {
                    // The veil is a user preference rather than theme artwork, so
                    // the shared value always applies. Letting a theme keep its own
                    // would make the visibility control dead inside that theme.
                    cache->layout.surface_opacity = shared_parsed.layout.surface_opacity;
                    if (shared_parsed.layout.background.mode !=
                            anomaly::PlatformUiBackgroundMode::Disabled &&
                        !shared_parsed.layout.background.path.empty()) {
                        cache->layout.background = shared_parsed.layout.background;
                    }
                }
            }
        }

        // Identical files are read once; a repeated sticker reuses the pixels.
        std::map<std::string, std::size_t> loaded;
        if (cache->layout.background.mode != anomaly::PlatformUiBackgroundMode::Disabled) {
            cache->background = ReadThemeLayoutImage(
                runtime_root, cache->layout.background.path);
        }
        cache->stickers.resize(cache->layout.stickers.size());
        for (std::size_t index = 0; index < cache->layout.stickers.size(); ++index) {
            const std::string& path = cache->layout.stickers[index].path;
            const auto found = loaded.find(path);
            if (found != loaded.end()) {
                cache->stickers[index] = cache->stickers[found->second];
                continue;
            }
            cache->stickers[index] = ReadThemeLayoutImage(runtime_root, path);
            loaded.emplace(path, index);
        }
        return cache;
    } catch (...) {
        cache->available = false;
        cache->message = "the layout could not be prepared";
        return cache;
    }
}

[[nodiscard]] std::uint32_t ThemeTintRgba(
    const anomaly::PlatformUiColor& color, const float alpha) noexcept {
    const auto channel = [](const float value) {
        return static_cast<std::uint32_t>(
            std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f);
    };
    return channel(color.red) | (channel(color.green) << 8U) |
        (channel(color.blue) << 16U) | (channel(color.alpha * alpha) << 24U);
}

// The shell root window, recorded while it draws so the render loop can keep it
// behind every plugin window.
ImGuiWindow* g_platform_shell_root = nullptr;
bool g_platform_shell_visible = false;

// Rectangles of the plugin windows drawn on top last frame. The shell's
// geometric hits consult this instead of ImGui's hover ownership: a plugin
// window being present must not disable the shell's own controls, but a pointer
// inside one of these rectangles must not reach through it either.
std::vector<ImRect> g_plugin_window_rects;
ULONGLONG g_plugin_window_rects_stamp_ms = 0;

[[nodiscard]] bool PointerOverShell() noexcept;

void RecordPluginWindowRects() {
    g_plugin_window_rects.clear();
    if (!g_platform_shell_visible || g_platform_shell_root == nullptr) return;
    ImGuiContext* const context = ImGui::GetCurrentContext();
    if (context == nullptr) return;
    for (ImGuiWindow* const window : context->Windows) {
        if (window == nullptr || !window->Active || window->Hidden) continue;
        if ((window->Flags & ImGuiWindowFlags_Tooltip) != 0) continue;
        if (window->RootWindow != window) continue;
        if (window == g_platform_shell_root) continue;
        // Only plugin-owned top-level windows occlude the shell. ImGui internals
        // (e.g. Debug##Default) are not windows the user can see on top.
        if (window->Name == nullptr ||
            std::strstr(window->Name, "anomaly-plugin:") == nullptr) {
            continue;
        }
        g_plugin_window_rects.push_back(window->Rect());
    }
    g_plugin_window_rects_stamp_ms = GetTickCount64();
}

[[nodiscard]] bool PointerOverShell() noexcept {
    const ImVec2 pointer = ImGui::GetIO().MousePos;
    for (const ImRect& rect : g_plugin_window_rects) {
        if (rect.Contains(pointer)) return false;
    }
    return true;
}

class PlatformUi final : public std::enable_shared_from_this<PlatformUi> {
public:
    PlatformUi(
        PluginManager& plugins,
        PlatformDiagnostics diagnostics,
        anomaly::PlatformUiState state = {},
        std::shared_ptr<PluginManager> plugin_owner = {})
        : plugins_(plugins), plugin_owner_(std::move(plugin_owner)),
          management_window_scope_(std::make_shared<anomaly::PluginScope>(
              std::make_shared<anomaly::ResourceLedger>(),
              std::string(kPlatformUiWindowOwner), kPlatformUiWindowGeneration)),
          diagnostics_(std::move(diagnostics)),
          contact_(LoadContactInformation(diagnostics_.runtime_root / L"CONTACT")) {
        if (diagnostics_.translator == nullptr) {
            diagnostics_.translator =
                anomaly::ParseHostCatalog(anomaly::Locale::EnUs).translator;
        }
        anomaly::SetHostUiDeveloperMode(false);
        // Read once, off the render thread.
        if (auto document = anomaly::LoadNoticeDocument(diagnostics_.runtime_root,
                anomaly::kFirstRunNoticeDocument,
                anomaly::LocaleName(diagnostics_.translator->locale()),
                anomaly::kPlatformNoticeVersion)) {
            notice_document_ = std::make_shared<const anomaly::NoticeDocument>(
                std::move(*document));
        }
        // Keep route, tab and selection outside the renderer-owned ImGui
        // context so a device rebuild does not reset the management surface.
        model_.State() = std::move(state);
        // The manager owns the persisted favorites, so a shell that is created
        // after a restart starts from what the user marked earlier.
        model_.State().favorite_plugin_ids = plugins_.FavoritePlugins();
        SyncInputBuffers();
        anomaly::UiTextureRequest logo_request;
        logo_request.encoded_bytes = LoadEmbeddedLogoBytes();
        logo_request.format = anomaly::UiTextureFormat::Auto;
        if (!logo_request.encoded_bytes.empty()) {
            logo_texture_ = plugins_.UiResources().RequestTexture(
                management_window_scope_, std::move(logo_request));
            if (logo_texture_) {
                static_cast<void>(plugins_.QueueUiTextureLoad(
                    management_window_scope_, logo_texture_));
            }
        }
        const std::filesystem::path directory = plugins_.Directory();
        const anomaly::Locale locale = diagnostics_.translator->locale();
        catalog_worker_ = std::jthread([this, directory, locale](std::stop_token stop_token) {
            while (!stop_token.stop_requested()) {
                try {
                    auto next = std::make_shared<CatalogCache>();
                    next->catalog = anomaly::DiscoverPluginCatalog(directory);
                    next->dependencies = anomaly::ResolvePluginDependencies(*next->catalog);
                    for (const auto& entry : next->catalog->Entries()) {
                        if (!entry.manifest) continue;
                        const auto localization = anomaly::LoadPluginCatalog(
                            locale, entry.package_root);
                        if (localization.catalog == nullptr) continue;
                        auto name = localization.catalog->Translate(
                            "window.title", entry.manifest->name, {});
                        if (!name.text.empty()) {
                            next->display_names.emplace(entry.manifest->id, std::move(name.text));
                        }
                        auto description = localization.catalog->Translate(
                            "plugin.description", entry.manifest->description, {});
                        if (!description.text.empty()) {
                            next->descriptions.emplace(
                                entry.manifest->id, std::move(description.text));
                        }
                    }
                    {
                        std::scoped_lock lock(catalog_mutex_);
                        catalog_cache_ = std::move(next);
                    }
                } catch (...) {
                    // Keep the last good catalog visible when a package is being
                    // replaced or a manifest is temporarily unreadable.
                }
                // Waits for a directory notification or a stop request. The old fixed ten-tick wait rescanned
                // every package on a clock; a quiet plugin directory now costs nothing.
                std::unique_lock wait_lock(catalog_wait_mutex_);
                catalog_wait_condition_.wait(wait_lock, stop_token, [this] { return catalog_reload_; });
                catalog_reload_ = false;
            }
        });
        // The theme layout lives outside the plugin packages and is re-read on
        // its own worker: the render thread must never open a file, and the
        // editor writes this file while the shell keeps running.
        // The picker owns its own thread: the dialog is modal to itself, so the
        // render loop keeps drawing while the user browses.
        theme_picker_worker_ = std::jthread([this](const std::stop_token stop_token) {
            while (!stop_token.stop_requested()) {
                std::shared_ptr<ThemeBackgroundPick> dialog_request;
                {
                    std::unique_lock lock(theme_layout_write_mutex_);
                    theme_wait_condition_.wait(lock, stop_token, [this] {
                        return theme_picker_dialog_request_ != nullptr;
                    });
                    if (stop_token.stop_requested()) return;
                    dialog_request =
                        std::exchange(theme_picker_dialog_request_, nullptr);
                }
                if (!dialog_request) continue;
                std::filesystem::path chosen;
                std::string failure;
                ShowThemeBackgroundDialog(chosen, failure);
                {
                    std::scoped_lock lock(theme_layout_write_mutex_);
                    if (!chosen.empty()) {
                        dialog_request->source = std::move(chosen);
                        theme_background_pick_request_ = std::move(dialog_request);
                    } else {
                        dialog_request->cancelled = failure.empty();
                        dialog_request->message = std::move(failure);
                        theme_background_pick_result_ = std::move(dialog_request);
                    }
                }
                theme_wait_condition_.notify_all();
            }
        });
        StartThemeWatcher(diagnostics_.runtime_root / std::filesystem::path(anomaly::kPlatformUiLayoutDirectory));
        StartCatalogWatcher(directory);
        theme_worker_ = std::jthread(
            [this, root = diagnostics_.runtime_root](std::stop_token stop_token) {
                std::uint64_t version = 0;
                ThemeLayoutFileStamp previous;
                std::filesystem::path previous_path;
                bool primed = false;
                while (!stop_token.stop_requested()) {
                    // Blocks until there is work. The predicate names every slot
                    // this loop consumes, because a wait that returned on any
                    // notification and then slept again would swallow the request
                    // and leave the previous palette's artwork on screen for the
                    // rest of the session.
                    bool requested = false;
                    {
                        std::unique_lock wait_lock(theme_layout_write_mutex_);
                        theme_wait_condition_.wait(wait_lock, stop_token,
                            [this] { return ThemeWorkerPending(); });
                        if (stop_token.stop_requested()) break;
                        // Cleared while the posters' mutex is still held, so a
                        // request arriving from here on leaves the flag set and
                        // the next pass picks it up instead of losing it.
                        requested = theme_layout_reload_.exchange(
                            false, std::memory_order_relaxed);
                    }
                    try {
                        // The palette picks the file: a per-palette layout under
                        // config/themes wins over the shared one, so switching
                        // palettes switches artwork instead of layering it.
                        const std::filesystem::path layout_file =
                            anomaly::ResolvePlatformUiLayoutFile(
                                root, anomaly::ToString(anomaly::GetPlatformUiPalette()));
                        const ThemeLayoutFileStamp stamp =
                            ReadThemeLayoutStamp(layout_file);
                        const bool changed = requested || !primed ||
                            layout_file != previous_path ||
                            stamp.present != previous.present ||
                            (stamp.present && (stamp.write_time != previous.write_time ||
                                stamp.size != previous.size));
                        if (changed) {
                            previous = stamp;
                            previous_path = layout_file;
                            primed = true;
                            auto cache = LoadThemeLayoutCache(root, layout_file, ++version);
                            std::scoped_lock lock(theme_layout_mutex_);
                            theme_layout_published_ = std::move(cache);
                        }
                        // The checkbox and the mode combo only publish an intent;
                        // the read-modify-write of the shared file happens here,
                        // because the render thread must never touch the disk.
                        int mode_request = -1;
                        {
                            std::scoped_lock lock(theme_layout_write_mutex_);
                            mode_request =
                                std::exchange(theme_background_mode_request_, -1);
                        }
                        if (mode_request >= 0) {
                            const std::filesystem::path shared =
                                SharedPlatformUiLayoutFile(root);
                            anomaly::PlatformUiLayoutDocument document;
                            if (const auto read = anomaly::ReadUiResourceBytes(
                                    shared, anomaly::kPlatformUiLayoutMaximumBytes)) {
                                const std::string text(
                                    reinterpret_cast<const char*>(read.bytes.data()),
                                    read.bytes.size());
                                const auto parsed = anomaly::ParsePlatformUiLayout(text);
                                if (parsed.ok) document = parsed.layout;
                            }
                            document.background.mode =
                                static_cast<anomaly::PlatformUiBackgroundMode>(mode_request);
                            if (mode_request != static_cast<int>(
                                    anomaly::PlatformUiBackgroundMode::Disabled) &&
                                document.background.opacity <= 0.0f) {
                                document.background.opacity = 1.0f;
                            }
                            // Turning a fill mode on is a request to see the picture,
                            // so an opaque surface is relaxed exactly like a pick does.
                            if (mode_request != static_cast<int>(
                                    anomaly::PlatformUiBackgroundMode::Disabled) &&
                                document.surface_opacity >= 1.0f) {
                                document.surface_opacity =
                                    anomaly::kPlatformUiLayoutSurfaceOpacityDefault;
                            }
                            std::string error;
                            auto result = std::make_shared<std::string>();
                            if (anomaly::WritePlatformUiLayout(shared, document, error)) {
                                theme_layout_reload_.store(true, std::memory_order_relaxed);
                            } else {
                                *result = error;
                            }
                            std::scoped_lock lock(theme_layout_write_mutex_);
                            theme_layout_write_result_ = std::move(result);
                        }
                        // The background visibility slider writes the veil into the
                        // shared document, so it survives a palette switch exactly
                        // like the background picture does.
                        float opacity_request = -1.0f;
                        {
                            std::scoped_lock lock(theme_layout_write_mutex_);
                            opacity_request =
                                std::exchange(theme_surface_opacity_request_, -1.0f);
                        }
                        if (opacity_request >= 0.0f) {
                            const std::filesystem::path shared =
                                SharedPlatformUiLayoutFile(root);
                            anomaly::PlatformUiLayoutDocument document;
                            if (const auto read = anomaly::ReadUiResourceBytes(
                                    shared, anomaly::kPlatformUiLayoutMaximumBytes)) {
                                const std::string text(
                                    reinterpret_cast<const char*>(read.bytes.data()),
                                    read.bytes.size());
                                const auto parsed = anomaly::ParsePlatformUiLayout(text);
                                if (parsed.ok) document = parsed.layout;
                            }
                            document.surface_opacity = opacity_request;
                            std::string error;
                            auto result = std::make_shared<std::string>();
                            if (anomaly::WritePlatformUiLayout(shared, document, error)) {
                                theme_layout_reload_.store(true, std::memory_order_relaxed);
                            } else {
                                *result = error;
                            }
                            std::scoped_lock lock(theme_layout_write_mutex_);
                            theme_layout_write_result_ = std::move(result);
                        }
                        // "打开图片" hands the file the UI thread picked over to
                        // here. The copy, the layout write and the reload all stay
                        // on this thread, where every other file operation lives.
                        std::shared_ptr<ThemeBackgroundPick> pick;
                        {
                            std::scoped_lock lock(theme_layout_write_mutex_);
                            pick = std::exchange(theme_background_pick_request_, nullptr);
                        }
                        if (pick) {
                            if (ImportThemeBackground(
                                    root, pick->source, pick->relative_path, pick->message)) {
                                // Reading the shared file and rewriting only the
                                // background keeps every sticker that shares it,
                                // which a document rebuilt from memory would drop.
                                const std::filesystem::path shared =
                                    SharedPlatformUiLayoutFile(root);
                                anomaly::PlatformUiLayoutDocument document;
                                if (const auto read = anomaly::ReadUiResourceBytes(
                                        shared, anomaly::kPlatformUiLayoutMaximumBytes)) {
                                    const std::string text(
                                        reinterpret_cast<const char*>(read.bytes.data()),
                                        read.bytes.size());
                                    const auto parsed = anomaly::ParsePlatformUiLayout(text);
                                    if (parsed.ok) document = parsed.layout;
                                }
                                document.background.path = pick->relative_path;
                                // A picture the user just picked is meant to be seen,
                                // so a disabled or invisible background is corrected
                                // rather than silently ignored.
                                if (document.background.mode ==
                                    anomaly::PlatformUiBackgroundMode::Disabled) {
                                    document.background.mode =
                                        anomaly::PlatformUiBackgroundMode::Crop;
                                }
                                document.background.opacity = 1.0f;
                                // The document created here starts fully opaque,
                                // which would hide the picture behind the shell.
                                // Relaxing the veil is what makes a fresh pick
                                // visible instead of looking like nothing happened.
                                if (document.surface_opacity >= 1.0f) {
                                    document.surface_opacity =
                                        anomaly::kPlatformUiLayoutSurfaceOpacityDefault;
                                }
                                std::string error;
                                if (!anomaly::WritePlatformUiLayout(shared, document, error)) {
                                    pick->message = error;
                                } else {
                                    theme_layout_reload_.store(true, std::memory_order_relaxed);
                                }
                            }
                            std::scoped_lock lock(theme_layout_write_mutex_);
                            theme_background_pick_result_ = std::move(pick);
                        }
                    } catch (const std::exception& failure) {
                        // The worker owns every file operation; a failure must stay
                        // here, because an exception leaving a std::jthread body
                        // calls std::terminate and aborts the whole process. Report
                        // it through the pick result so the page explains itself.
                        std::scoped_lock lock(theme_layout_write_mutex_);
                        theme_background_pick_result_ = std::make_shared<ThemeBackgroundPick>();
                        theme_background_pick_result_->message = failure.what();
                    } catch (...) {
                        std::scoped_lock lock(theme_layout_write_mutex_);
                        theme_background_pick_result_ = std::make_shared<ThemeBackgroundPick>();
                        theme_background_pick_result_->message = "cannot apply the background image";
                    }
                }
            });
        management_window_ = plugins_.UiResources().RegisterWindow(
            management_window_scope_, PlatformUiWindowRequest());
        if (management_window_) {
            if (const auto window = plugins_.UiResources().WindowState(
                    management_window_scope_, management_window_)) {
                if (!window->open) anomaly::SetHostUiMenusCollapsed(true);
                if (window->width > 0.0F && window->height > 0.0F) {
                    management_shell_expanded_size_ = {window->width, window->height};
                    if (window->width < kPlatformInitialShellWidth ||
                        window->height < kPlatformStandardShellHeight) {
                        management_shell_expanded_size_ = {
                            kPlatformInitialShellWidth, kPlatformInitialShellHeight};
                    }
                }
            }
        }
    }

    ~PlatformUi() {
        catalog_worker_.request_stop();
        StopThemeWorker();
        theme_worker_.join();
        theme_watcher_.request_stop();
        catalog_watcher_.request_stop();
        if (catalog_watch_stop_ != nullptr) {
            SetEvent(catalog_watch_stop_);
            catalog_watcher_.join();
            CloseHandle(catalog_watch_stop_);
            catalog_watch_stop_ = nullptr;
        }
        if (theme_watch_stop_ != nullptr) {
            SetEvent(theme_watch_stop_);
            theme_watcher_.join();
            CloseHandle(theme_watch_stop_);
            theme_watch_stop_ = nullptr;
        }
        ReleaseThemeTextures();
        RevokeManagementWindow();
    }

    void StopThemeWorker() noexcept {
        if (theme_watch_stop_ != nullptr) SetEvent(theme_watch_stop_);
        if (catalog_watch_stop_ != nullptr) SetEvent(catalog_watch_stop_);
        theme_picker_worker_.request_stop();
        theme_worker_.request_stop();
        theme_wait_condition_.notify_all();
    }


    // Blocks on the directory change notification: a theme edited outside the UI reloads at once, and an
    // idle one costs nothing because there is no interval to wake up on.
    // Watches a directory until the UI stops. `on_change` runs on this thread and must not block.
    void WatchDirectory(const std::filesystem::path& directory, const HANDLE stop_event,
        const std::function<void()>& on_change) noexcept {
        const HANDLE change = FindFirstChangeNotificationW(
            directory.c_str(), FALSE,
            FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_FILE_NAME |
                FILE_NOTIFY_CHANGE_DIR_NAME);
        if (change == INVALID_HANDLE_VALUE) return;
        for (;;) {
            const HANDLE handles[] = {change, stop_event};
            if (WaitForMultipleObjects(2, handles, FALSE, INFINITE) != WAIT_OBJECT_0) break;
            on_change();
            if (FindNextChangeNotification(change) == FALSE) break;
        }
        FindCloseChangeNotification(change);
    }

    // Everything the theme worker has to look at. Read under the mutex the
    // settings page and the picker post their intents with, so the wait cannot
    // miss a request: a slot that is already filled keeps the predicate true and
    // the worker runs instead of going back to sleep.
    [[nodiscard]] bool ThemeWorkerPending() const noexcept {
        return theme_layout_reload_.load(std::memory_order_relaxed) ||
            theme_background_mode_request_ >= 0 || theme_surface_opacity_request_ >= 0.0f ||
            theme_background_pick_request_ != nullptr;
    }

    // Posts a reload request. The flag is set while the mutex the worker waits on
    // is held, because a request that lands between the worker's predicate and its
    // block would otherwise be lost and the worker would sleep through it.
    void RequestThemeReload() noexcept {
        {
            std::scoped_lock lock(theme_layout_write_mutex_);
            theme_layout_reload_.store(true, std::memory_order_relaxed);
        }
        theme_wait_condition_.notify_all();
    }

    void WatchThemeDirectory() noexcept {
        WatchDirectory(theme_watch_directory_, theme_watch_stop_, [this] {
            RequestThemeReload();
        });
    }

    void StartThemeWatcher(const std::filesystem::path& themes_directory) noexcept {
        std::error_code error;
        if (!std::filesystem::is_directory(themes_directory, error) || error) return;
        theme_watch_directory_ = themes_directory;
        theme_watch_stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (theme_watch_stop_ == nullptr) return;
        theme_watcher_ = std::jthread([this](std::stop_token) { WatchThemeDirectory(); });
    }

    // The plugin directory is watched instead of rescanned: a package appearing, vanishing or being
    // rewritten wakes the catalog worker, and nothing wakes it in between.
    void StartCatalogWatcher(const std::filesystem::path& plugins_directory) noexcept {
        std::error_code error;
        if (!std::filesystem::is_directory(plugins_directory, error) || error) return;
        catalog_watch_stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (catalog_watch_stop_ == nullptr) return;
        catalog_watcher_ = std::jthread([this, plugins_directory](std::stop_token) {
            WatchDirectory(plugins_directory, catalog_watch_stop_, [this] {
                std::scoped_lock lock(catalog_wait_mutex_);
                catalog_reload_ = true;
                catalog_wait_condition_.notify_all();
            });
        });
    }

    [[nodiscard]] bool Ready() const noexcept { return static_cast<bool>(management_window_); }

    [[nodiscard]] bool Reveal() noexcept {
        std::scoped_lock lifetime_lock(lifetime_mutex_);
        if (closing_) return false;
        try {
            const auto window = plugins_.UiResources().WindowState(
                management_window_scope_, management_window_);
            return window && !window->open && plugins_.UiResources().OpenWindow(
                management_window_scope_, management_window_);
        } catch (...) {
            return false;
        }
    }

    void ExpandManagementShell() noexcept {
        std::scoped_lock operation_lock(operation_mutex_);
        management_shell_collapsed_ = false;
    }

    [[nodiscard]] bool BelongsTo(const PluginManager& plugins) const noexcept {
        return &plugins_ == &plugins;
    }

    [[nodiscard]] bool CapturingSettingsHotkey() {
        std::scoped_lock operation_lock(operation_mutex_);
        return settings_hotkey_capture_;
    }

    [[nodiscard]] bool CanReap() const noexcept {
        std::scoped_lock lock(lifetime_mutex_);
        return active_callbacks_ == 0 && outstanding_invocations_ == 0;
    }

    [[nodiscard]] bool Closing() const noexcept {
        std::scoped_lock lock(lifetime_mutex_);
        return closing_;
    }

    void Quarantine() noexcept {
        anomaly::SetHostUiDeveloperMode(false);
        {
            std::scoped_lock lock(lifetime_mutex_);
            closing_ = true;
        }
        catalog_worker_.request_stop();
        StopThemeWorker();
        RevokeManagementWindow();
    }

    [[nodiscard]] anomaly::PlatformUiState State() const {
        std::scoped_lock lock(operation_mutex_);
        return model_.State();
    }

    void Flush() {
        std::scoped_lock submission_lock(submission_mutex_);
        {
            std::scoped_lock lock(lifetime_mutex_);
            if (closing_) return;
        }
        FlushActions();
    }

    // Stop accepting new callbacks before teardown. A shared owner captured by
    // an already-running callback keeps this object alive until it returns.
    struct ShutdownResult final {
        std::optional<anomaly::PlatformUiState> state;
        bool callbacks_drained{};
    };

    [[nodiscard]] ShutdownResult BeginShutdown(
        std::chrono::milliseconds drain_timeout = std::chrono::seconds(5)) {
        anomaly::SetHostUiDeveloperMode(false);
        // A retired owner must not leave plugin drawing suppressed behind it.
        anomaly::SetHostUiPluginDrawSuppressed(false);
        const auto bounded_timeout = (std::max)(drain_timeout, std::chrono::milliseconds::zero());
        const auto deadline = bounded_timeout == std::chrono::milliseconds::max()
            ? std::chrono::steady_clock::time_point::max()
            : std::chrono::steady_clock::now() + bounded_timeout;
        const auto remaining = [&] {
            if (deadline == std::chrono::steady_clock::time_point::max()) {
                return std::chrono::milliseconds::max();
            }
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) return std::chrono::milliseconds::zero();
            return std::chrono::ceil<std::chrono::milliseconds>(deadline - now);
        };
        {
            // Serialize with a frame that is already drawing or flushing,
            // then release the submission gate before waiting on lifecycle
            // callbacks. A callback may re-enter the public Flush entrypoint;
            // keeping this mutex held while draining would deadlock it.
            std::scoped_lock submission_lock(submission_mutex_);
            std::scoped_lock lock(lifetime_mutex_);
            closing_ = true;
        }
        // A retired owner must not keep scanning the package directory while
        // its last lifecycle callback is being drained. The owner itself is
        // retained by the global handoff below until this method succeeds.
        catalog_worker_.request_stop();
        StopThemeWorker();
        if (diagnostics_.lifecycle_drain) {
            const bool drained = diagnostics_.lifecycle_drain(remaining());
            if (!drained) {
                // A callback may be executing plugin code beyond the host
                // deadline. Keep this owner as a quarantine fence and let the
                // renderer release its current ImGui/D3D generation; the
                // owner and plugin manager remain mapped until callback drain
                // is observed by a later process boundary.
                return QuarantineResult();
            }
        }
        // Submission is closed before this point, so no new Draw/Flush call
        // can acquire the operation lock. Wait for callback scopes first;
        // callbacks release operation_mutex_ before taking lifetime_mutex_, so
        // taking the locks in the opposite order here would deadlock teardown.
        {
            std::unique_lock lifetime_lock(lifetime_mutex_);
            if (!lifetime_condition_.wait_for(
                    lifetime_lock, remaining(), [this] {
                        return active_callbacks_ == 0 && outstanding_invocations_ == 0;
                    })) {
                return QuarantineResult();
            }
        }
        std::scoped_lock operation_lock(operation_mutex_);
        CancelOutstandingOperations();
        CancelMemoryWork();
        RevokeManagementWindow();
        return {model_.State(), true};
    }

    void Draw() {
        const bool measure = PerformanceDiagnosticsEnabled();
        auto phase_started = measure ? std::chrono::steady_clock::now()
                                     : std::chrono::steady_clock::time_point{};
        std::scoped_lock submission_lock(submission_mutex_);
        RecordPerformance(
            PlatformUiPerformanceStage::SubmissionLockWait, phase_started);
        {
            std::scoped_lock lock(lifetime_mutex_);
            if (closing_) return;
        }
        phase_started = measure ? std::chrono::steady_clock::now()
                                : std::chrono::steady_clock::time_point{};
        std::scoped_lock operation_lock(operation_mutex_);
        RecordPerformance(
            PlatformUiPerformanceStage::OperationLockWait, phase_started);
        // Set before the early returns: it must answer while the shell is closed.
        const bool notice_pending = NoticeGateClosed();
        anomaly::SetHostUiPluginDrawSuppressed(notice_pending);
        // First sight of an unanswered notice: open the shell and take the mouse
        // the way an expanded menu does, so the card is clickable without pressing
        // the toggle key first. The key still hides and restores it.
        if (notice_pending && !notice_revealed_) {
            notice_revealed_ = true;
            static_cast<void>(plugins_.UiResources().OpenWindow(
                management_window_scope_, management_window_));
            anomaly::SetHostUiMenusCollapsed(false);
        }
        const bool notice_visible = notice_pending && !anomaly::HostUiMenusCollapsed();
        phase_started = measure ? std::chrono::steady_clock::now()
                                : std::chrono::steady_clock::time_point{};
        const auto window = plugins_.UiResources().WindowState(
            management_window_scope_, management_window_);
        RecordPerformance(PlatformUiPerformanceStage::WindowState, phase_started);
        if (!window || !window->open) return;
        const bool collapsed_now = ManagementShellCollapsed();
        const bool need_full_diagnostics =
            !collapsed_now && model_.State().route == Route::Diagnostics;
        const std::uint64_t current_plugins_gen = plugins_.PluginsGeneration();
        const std::uint64_t current_window_vis_gen =
            plugins_.UiResources().WindowVisibilityGeneration();
        const bool has_pending_work =
            !model_.PendingOperations().empty() || !awaiting_batches_.empty();
        const ULONGLONG now_ms = GetTickCount64();
        const ULONGLONG refresh_interval_ms = collapsed_now
            ? 1000ULL
            : (need_full_diagnostics || has_pending_work ? 100ULL : 250ULL);
        const bool need_snapshot_refresh = revision_ == 0 ||
            (!collapsed_now && last_snapshot_collapsed_) ||
            (need_full_diagnostics && !last_snapshot_full_diagnostics_) ||
            current_plugins_gen != last_snapshot_plugins_gen_ ||
            current_window_vis_gen != last_snapshot_window_vis_gen_ ||
            (now_ms - last_snapshot_refresh_ms_ >= refresh_interval_ms);
        if (need_snapshot_refresh) {
            RefreshSnapshot(measure, need_full_diagnostics || revision_ == 0);
            last_snapshot_refresh_ms_ = now_ms;
            last_snapshot_collapsed_ = collapsed_now;
            last_snapshot_full_diagnostics_ = need_full_diagnostics || revision_ == 1;
            last_snapshot_plugins_gen_ = current_plugins_gen;
            last_snapshot_window_vis_gen_ = current_window_vis_gen;
        } else if (!collapsed_now) {
            RefreshSettingsState();
        }
        phase_started = measure ? std::chrono::steady_clock::now()
                                : std::chrono::steady_clock::time_point{};
        UpdateStatusToast();
        const AnomalyUiServiceV1* ui = anomaly::HostUiServiceTable();
        if (ui == nullptr || ui->set_next_window_size == nullptr || ui->begin_window == nullptr ||
            ui->end_window == nullptr || ui->set_next_window_size_constraints == nullptr ||
            ui->get_window_size == nullptr) {
            return;
        }
        const ImGuiIO& io = ImGui::GetIO();
        if (io.DisplaySize.x <= 0.0f || io.DisplaySize.y <= 0.0f) return;
        if (theme_style_dirty_) {
            theme_style_dirty_ = false;
            ApplyPlatformUiStyle();
        }
        const float ui_scale = PlatformUiScale();
        const bool ui_scale_changed = std::abs(ui_scale - management_shell_ui_scale_) > 0.0001f;
        // Keep a consistent margin around the responsive product surface and
        // scale both the viewport bounds and the persisted logical size.
        const float shell_margin = Scaled(kPlatformShellViewportMargin);
        // The bounds have to answer to the viewport, not only to the DPI scale.
        // A 1180x700 surface at 125% asks for 1475x875, which overflows a
        // 1280x720 client area, and the overflow is silently clipped -- the
        // shell then looks confined to a box no matter how large the window is.
        const float available_width =
            std::max(io.DisplaySize.x - shell_margin * 2.0f, 1.0f);
        const float available_height =
            std::max(io.DisplaySize.y - shell_margin * 2.0f, 1.0f);
        const float maximum_shell_width =
            std::min(Scaled(kPlatformMaximumShellWidth), available_width);
        const float maximum_shell_height =
            std::min(Scaled(kPlatformMaximumShellHeight), available_height);
        // Kept below the maxima above: a viewport smaller than the minimum
        // would otherwise hand std::clamp an inverted range.
        const float minimum_shell_width =
            std::min(Scaled(kPlatformMinimumShellWidth), maximum_shell_width);
        const float minimum_shell_height =
            std::min(Scaled(kPlatformMinimumShellHeight), maximum_shell_height);
        ImVec2 logical_expanded_size = management_shell_expanded_size_;
        if (logical_expanded_size.x <= 0.0f || logical_expanded_size.y <= 0.0f) {
            logical_expanded_size = {
                kPlatformInitialShellWidth, kPlatformInitialShellHeight};
        }
        ImVec2 expanded_size{
            logical_expanded_size.x * ui_scale, logical_expanded_size.y * ui_scale};
        expanded_size.x = std::clamp(expanded_size.x, minimum_shell_width, maximum_shell_width);
        expanded_size.y = std::clamp(expanded_size.y, minimum_shell_height, maximum_shell_height);
        if (notice_pending) {
            // Nothing of the shell is drawn, so the window shrinks to a point:
            // it only has to be a parent for the card, and a shell-sized window
            // would paint a compositor-blurred rectangle over the desktop.
            ui->set_next_window_size_constraints(ui->user, 1.0f, 1.0f, 1.0f, 1.0f);
            ui->set_next_window_size(
                ui->user, 1.0f, 1.0f, static_cast<std::uint32_t>(ImGuiCond_Always));
        }
        const bool globally_collapsed = ManagementShellGloballyCollapsed();
        const bool shell_collapsed = ManagementShellCollapsed();
        const bool restoring_from_collapse = management_shell_was_collapsed_ && !shell_collapsed;
        const float shell_width = globally_collapsed
            ? std::min(Scaled(kPlatformGloballyCollapsedWidth), maximum_shell_width)
            : expanded_size.x;
        const float shell_height = shell_collapsed
            ? std::min(Scaled(kPlatformHeaderHeight), maximum_shell_height) : expanded_size.y;
        ImGui::SetNextWindowPos(
            ImVec2(shell_margin, shell_margin),
            ImGuiCond_FirstUseEver);
        if (notice_pending) {
            // Sized above; the card is centred on the viewport, not on this.
        } else if (globally_collapsed) {
            ui->set_next_window_size_constraints(
                ui->user, shell_width, shell_height, shell_width, shell_height);
            ui->set_next_window_size(
                ui->user, shell_width, shell_height, static_cast<std::uint32_t>(ImGuiCond_Always));
        } else if (management_shell_collapsed_) {
            ui->set_next_window_size_constraints(
                ui->user, minimum_shell_width, shell_height, maximum_shell_width, shell_height);
            ui->set_next_window_size(
                ui->user, expanded_size.x, shell_height,
                static_cast<std::uint32_t>(ImGuiCond_Always));
        } else {
            ui->set_next_window_size_constraints(
                ui->user, minimum_shell_width, minimum_shell_height,
                maximum_shell_width, maximum_shell_height);
            if (management_shell_apply_initial_size_ || restoring_from_collapse ||
                ui_scale_changed) {
                ui->set_next_window_size(
                    ui->user, expanded_size.x, expanded_size.y,
                    static_cast<std::uint32_t>(ImGuiCond_Always));
            }
        }
        const std::string title = window->title + "###" + window->stable_id;
        // Keep the native host title bar only. The shell owns its outer border,
        // its 4px layout grid, and every internal fixed-height band.
        const float interface_alpha = settings_draft_
            ? static_cast<float>(settings_draft_->interface_opacity_percent) / 100.0f
            : 1.0f;
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, interface_alpha);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        // The shell drags from its header and its top strip only: a held drag over
        // the content has to stay available to gestures such as the page swipe.
        ImGui::GetIO().ConfigWindowsMoveFromTitleBarOnly = true;
        const bool visible = ui->begin_window(
            ui->user, {title.data(), title.size()}, nullptr,
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
                ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoMove |
                ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
                ImGuiWindowFlags_NoScrollWithMouse) != 0;
        ImGui::PopStyleVar();
        if (visible) {
            const ImVec2 management_window_origin = ImGui::GetWindowPos();
            const ImVec2 management_window_size = ImGui::GetWindowSize();
            g_platform_shell_root = ImGui::GetCurrentWindow()->RootWindow;
            g_platform_shell_visible = !notice_pending && !ManagementShellCollapsed();
            management_shell_locked_ = anomaly::HostUiCurrentWindowLocked();
            UpdateLayout();
            // Unanswered: draw no shell, only the card.
            if (!notice_pending) {
                HandleShellShortcuts();
                const bool shell_was_collapsed = ManagementShellCollapsed();
                // Collapsing keeps the wallpaper: the strip is the entire window, so
                // dropping the artwork as well left a hole in the game rather than a
                // small copy of the custom background. The stickers still go, because a
                // placement normalised against the expanded shell reads as noise in a
                // strip this thin.
                DrawThemeImages(
                    management_window_origin, management_window_size, false,
                    !shell_was_collapsed);
                if (!shell_was_collapsed) {
                    // The second sticker pass also runs before the shell, so a sticker
                    // can paint over the wallpaper without ever landing on the text.
                    DrawThemeImages(management_window_origin, management_window_size, true);
                }
                // Everything the shell's glass refracts is on screen now: the
                // wallpaper, its veil and the stickers behind the panels.
                anomaly::glass::CaptureBackdrop(ImGui::GetWindowDrawList());
                RecordPerformance(PlatformUiPerformanceStage::FrameSetup, phase_started);
                phase_started = measure ? std::chrono::steady_clock::now()
                                        : std::chrono::steady_clock::time_point{};
                DrawManagementShell();
                RecordPerformance(PlatformUiPerformanceStage::ManagementShell, phase_started);
                phase_started = measure ? std::chrono::steady_clock::now()
                                        : std::chrono::steady_clock::time_point{};
                if (!shell_was_collapsed && !ManagementShellCollapsed()) {
                    DrawConfirmationPopup();
                    DrawRepositoryUninstallPopup();
                    DrawOperationDetailsPopup();
                    DrawMemoryConfirmationPopup();
                    DrawSettingsLeavePopup();
                }
            }
            // Outside the shell guard: the notice is the only surface meanwhile.
            DrawFirstRunNoticePopup(notice_visible);
            DrawStatusToast(management_window_origin, management_window_size);
            RecordPerformance(PlatformUiPerformanceStage::Popups, phase_started);
            phase_started = measure ? std::chrono::steady_clock::now()
                                    : std::chrono::steady_clock::time_point{};
        }
        if (!shell_collapsed && !ManagementShellCollapsed()) {
            float width{};
            float height{};
            ui->get_window_size(ui->user, &width, &height);
            if (width > 0.0f && height > 0.0f) {
                const float maximum_logical_width = maximum_shell_width / ui_scale;
                const float maximum_logical_height = maximum_shell_height / ui_scale;
                const bool width_was_clamped =
                    management_shell_expanded_size_.x > maximum_logical_width + 0.5f &&
                    width >= maximum_shell_width - 0.5f;
                const bool height_was_clamped =
                    management_shell_expanded_size_.y > maximum_logical_height + 0.5f &&
                    height >= maximum_shell_height - 0.5f;
                if (!width_was_clamped) management_shell_expanded_size_.x = width / ui_scale;
                if (!height_was_clamped) management_shell_expanded_size_.y = height / ui_scale;
            }
            if (std::abs(management_shell_expanded_size_.x - last_reported_window_size_.x) > 0.01f ||
                std::abs(management_shell_expanded_size_.y - last_reported_window_size_.y) > 0.01f) {
                last_reported_window_size_ = management_shell_expanded_size_;
                static_cast<void>(plugins_.UiResources().SetWindowSize(
                    management_window_scope_, management_window_,
                    management_shell_expanded_size_.x, management_shell_expanded_size_.y));
            }
        }
        if (!globally_collapsed) management_shell_apply_initial_size_ = false;
        management_shell_was_collapsed_ = shell_collapsed;
        management_shell_ui_scale_ = ui_scale;
        ui->end_window(ui->user);
        ImGui::PopStyleVar();
        RecordPerformance(PlatformUiPerformanceStage::WindowPersist, phase_started);

        // Mutations are flushed by FlushPlatformUiActions after the render
        // lock is released. Draw itself only consumes a snapshot and queues
        // typed intents.
    }

    void PrepareResources() noexcept {
        std::scoped_lock submission_lock(submission_mutex_);
        std::shared_ptr<anomaly::PluginScope> scope;
        anomaly::UiResourceHandle texture;
        {
            std::scoped_lock lifetime_lock(lifetime_mutex_);
            if (closing_) return;
            scope = management_window_scope_;
            texture = logo_texture_;
        }
        plugins_.PrepareUiTexture(scope, texture);
        SyncThemeLayout();
        if (const auto applied = theme_layout_applied_) {
            for (const ThemeImage& sticker : applied->stickers) {
                plugins_.PrepareUiTexture(scope, sticker.handle);
            }
            plugins_.PrepareUiTexture(scope, applied->background.handle);
        }
    }

private:
    // Publishes a newly loaded theme layout to the render thread. Textures are
    // requested here, before the frame begins, so the request never runs inside
    // an ImGui frame and a reload cannot accumulate device resources.
    void SyncThemeLayout() noexcept {
        try {
            // The gate below is palette-scoped, so a palette change has to re-run
            // this whole sync even when the layout file itself did not move. The
            // previous pass already handed its decoded pixels to the GPU, so
            // coming back to a themed palette needs a fresh decode rather than a
            // second look at the same cache: the reload request produces one.
            const auto active_palette = anomaly::GetPlatformUiPalette();
            if (!theme_layout_palette_) {
                theme_layout_palette_ = active_palette;
            } else if (*theme_layout_palette_ != active_palette) {
                theme_layout_palette_ = active_palette;
                RequestThemeReload();
                return;
            }
            std::shared_ptr<ThemeLayoutCache> published;
            {
                std::scoped_lock lock(theme_layout_mutex_);
                published = theme_layout_published_;
            }
            if (!published || published->version == theme_layout_applied_version_) return;
            theme_layout_applied_version_ = published->version;
            ReleaseThemeTextures();
            // The worker already resolved the palette to a concrete file, so a
            // layout that does not exist for this palette simply arrives empty
            // and the palette below is restored exactly.
            // The decoded pixels are handed over here and then dropped. The
            // registry keeps its own copy of the payload for device recovery,
            // and the standalone host keeps its D3D11 views, so the render side
            // must not hold a second copy of the pixels.
            anomaly::UiRgba8Image background = std::move(published->background);
            std::vector<anomaly::UiRgba8Image> stickers = std::move(published->stickers);
            auto state = std::make_shared<ThemeLayoutState>();
            state->version = published->version;
            state->available = published->available;
            const auto resolve = [this](const anomaly::UiRgba8Image& image) {
                ThemeImage target;
                if (image.width == 0 || image.height == 0 || image.pixels.empty()) return target;
                target.width = static_cast<float>(image.width);
                target.height = static_cast<float>(image.height);
                if (HostOwnsD3D11Device()) {
                    target.standalone_view = CreateStandaloneTexture(image);
                    return target;
                }
                anomaly::UiTextureRequest texture_request;
                texture_request.format = anomaly::UiTextureFormat::Rgba8;
                texture_request.width = image.width;
                texture_request.height = image.height;
                texture_request.encoded_bytes = image.pixels;
                target.handle = plugins_.UiResources().RequestTexture(
                    management_window_scope_, std::move(texture_request));
                if (target.handle) {
                    static_cast<void>(plugins_.QueueUiTextureLoad(
                        management_window_scope_, target.handle));
                }
                return target;
            };
            state->background = resolve(background);
            // Textures are requested through the render side, which may not have a device or descriptor heap yet
            // on the frame the layout arrives. Recording the version as applied in that state left the artwork
            // missing for the rest of the session, so an incomplete resolve leaves it un-applied and asks again a
            // frame later instead.
            const auto missing = [](const ThemeImage& image) {
                return image.width > 0.0f && image.height > 0.0f && !image.Valid();
            };
            bool textures_incomplete = missing(state->background);
            for (const ThemeImage& sticker : state->stickers) {
                textures_incomplete = textures_incomplete || missing(sticker);
            }
            state->stickers.reserve(stickers.size());
            for (const anomaly::UiRgba8Image& image : stickers) {
                state->stickers.push_back(resolve(image));
            }
            // Attenuating the surface tokens is what lets themed artwork show
            // through the shell, and it has to happen for stickers as well as
            // for a wallpaper: stickers are drawn before the panels, so an
            // opaque panel would hide them completely. Only a layout with no
            // drawable content at all restores the palette exactly.
            const bool wallpaper = state->background.Valid() &&
                published->layout.background.mode !=
                    anomaly::PlatformUiBackgroundMode::Disabled &&
                published->layout.background.opacity > 0.0f;
            const bool themed = wallpaper || !state->stickers.empty();
            anomaly::SetPlatformUiSurfaceAlpha(
                themed ? published->layout.surface_opacity : 1.0f);
            state->layout = std::move(published->layout);
            state->message = published->message;
            theme_layout_applied_ = std::move(state);
            if (textures_incomplete) {
                // The pixels this pass resolved were consumed by the move above, so retrying means asking the
                // worker to decode and publish again, not reading the same cache. The version stays un-applied
                // until that happens, and the ask is throttled so a render side that is never ready does not
                // spin the worker.
                theme_layout_applied_version_ = 0;
                if (++theme_texture_retry_ >= 300) {
                    theme_texture_retry_ = 0;
                    RequestThemeReload();
                }
                return;
            }
            theme_texture_retry_ = 0;
            theme_style_dirty_ = true;
            // Keep the page's fill-mode control on what was just applied, unless
            // the user is mid-change on it. A pending change stops being pending
            // once the applied layout reports the mode it asked for, so the
            // control never snaps back to the value it is replacing.
            if (theme_background_mode_dirty_) {
                if (static_cast<int>(theme_layout_applied_->layout.background.mode) ==
                    theme_background_mode_) {
                    theme_background_mode_dirty_ = false;
                }
            } else {
                theme_background_mode_ = static_cast<int>(
                    theme_layout_applied_->layout.background.mode);
            }
            // The same handshake for the background visibility slider: the value
            // that was just applied takes the control over, unless the user is
            // still moving it.
            if (theme_surface_opacity_dirty_) {
                if (std::abs(
                        theme_layout_applied_->layout.surface_opacity -
                        theme_surface_opacity_) < 0.005f) {
                    theme_surface_opacity_dirty_ = false;
                }
            } else {
                theme_surface_opacity_ = theme_layout_applied_->layout.surface_opacity;
            }
        } catch (...) {
            theme_style_dirty_ = true;
        }
    }

    void ReleaseThemeTextures() noexcept {
        // Cleared before the new layout is resolved so a reload cannot
        // accumulate device resources.
        if (theme_layout_applied_) {
            const auto release = [this](const ThemeImage& image) {
                if (!image.handle) return;
                static_cast<void>(plugins_.UiResources().Release(
                    management_window_scope_, image.handle));
            };
            release(theme_layout_applied_->background);
            for (const ThemeImage& sticker : theme_layout_applied_->stickers) release(sticker);
            theme_layout_applied_.reset();
        }
        for (ID3D11ShaderResourceView* const view : standalone_theme_views_) {
            if (view != nullptr) view->Release();
        }
        standalone_theme_views_.clear();
    }

    [[nodiscard]] bool HostOwnsD3D11Device() const noexcept {
        return g_window != nullptr && g_window->device != nullptr;
    }

    // The standalone surface owns its D3D11 device, so it uploads the theme
    // image itself: the shared registry can only be prepared by the embedded
    // renderer, which is the one that installs a resource backend.
    [[nodiscard]] ID3D11ShaderResourceView* CreateStandaloneTexture(
        const anomaly::UiRgba8Image& image) noexcept {
        try {
            ID3D11Device* const device = g_window != nullptr ? g_window->device : nullptr;
            if (device == nullptr) return nullptr;
            D3D11_TEXTURE2D_DESC description{};
            description.Width = image.width;
            description.Height = image.height;
            description.MipLevels = 1;
            description.ArraySize = 1;
            description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            description.SampleDesc.Count = 1;
            description.Usage = D3D11_USAGE_DEFAULT;
            description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA data{};
            data.pSysMem = image.pixels.data();
            data.SysMemPitch = image.width * 4U;
            ID3D11Texture2D* texture{};
            if (FAILED(device->CreateTexture2D(&description, &data, &texture)) ||
                texture == nullptr) {
                return nullptr;
            }
            ID3D11ShaderResourceView* view{};
            const HRESULT result = device->CreateShaderResourceView(texture, nullptr, &view);
            texture->Release();
            if (FAILED(result) || view == nullptr) return nullptr;
            standalone_theme_views_.push_back(view);
            return view;
        } catch (...) {
            return nullptr;
        }
    }

    // Emits one theme image. Both hosts end up in the same quad: the embedded
    // surface forwards to the resource backend, while the standalone surface has
    // no backend and records the geometry straight onto its own draw list.
    void EmitThemeImage(const ThemeImage& image, const anomaly::UiTextureDrawRequest& request,
        ImDrawList* const list, const float rounding = 0.0F) noexcept {
        if (image.handle) {
            // The embedded surface draws the quad itself, so it is the request
            // that has to carry the body's corners rather than a local rounding.
            anomaly::UiTextureDrawRequest shaped = request;
            shaped.rounding = rounding;
            static_cast<void>(
                plugins_.DrawUiTextureEx(management_window_scope_, image.handle, shaped));
            return;
        }
        if (image.standalone_view == nullptr || list == nullptr) return;
        const auto texture = static_cast<ImTextureID>(
            reinterpret_cast<std::uintptr_t>(image.standalone_view));
        const ImVec2 minimum(request.x, request.y);
        const ImVec2 maximum(request.x + request.width, request.y + request.height);
        const ImVec2 uv_min(request.uv0_x, request.uv0_y);
        const ImVec2 uv_max(request.uv1_x, request.uv1_y);
        if (request.rotation_degrees == 0.0F) {
            if (rounding > 0.0F) {
                list->AddImageRounded(
                    texture, minimum, maximum, uv_min, uv_max, request.tint_rgba, rounding);
                return;
            }
            list->AddImage(texture, minimum, maximum, uv_min, uv_max, request.tint_rgba);
            return;
        }
        const anomaly::PlatformUiStickerPlacement placement{
            request.x, request.y, request.width, request.height, request.rotation_degrees,
            request.uv0_x, request.uv0_y, request.uv1_x, request.uv1_y, 1.0F};
        const auto quad = anomaly::ComputePlatformUiImageQuad(placement);
        list->AddImageQuad(texture,
            ImVec2(quad.x[0], quad.y[0]), ImVec2(quad.x[1], quad.y[1]),
            ImVec2(quad.x[2], quad.y[2]), ImVec2(quad.x[3], quad.y[3]),
            ImVec2(quad.u[0], quad.v[0]), ImVec2(quad.u[1], quad.v[1]),
            ImVec2(quad.u[2], quad.v[2]), ImVec2(quad.u[3], quad.v[3]),
            request.tint_rgba);
    }

    // Draws the themed background and stickers against the shell viewport.
    //
    // The stack is:
    //
    //   window surface -> wallpaper -> behind stickers -> panels/labels/buttons
    //                                       -> front stickers on top of them all
    //
    // `behind` therefore sits exactly where the user expects a wallpaper to sit:
    // it is dimmed by the panel surfaces according to `surfaceOpacity`, and it
    // can never touch a label. `front` is the deliberate opt-in for a pop-out
    // sticker that has to stay at full strength over a panel; it is drawn on the
    // overlay list, so it can cover text as well and belongs in the margins.
    //
    // Neither layer is clipped to the shell window: `behind` replaces the window
    // clip rectangle, and the overlay list is only bounded by the host viewport.
    // That is what lets a sticker overhang the shell for the pop-out effect.
    void DrawThemeImages(const ImVec2 origin, const ImVec2 size, const bool front,
        const bool stickers = true) noexcept {
        const auto applied = theme_layout_applied_;
        if (!applied || !applied->available) return;
        try {
            ImDrawList* const list =
                front ? ImGui::GetForegroundDrawList() : ImGui::GetWindowDrawList();
            if (list == nullptr) return;
            const auto& layout = applied->layout;
            // The shell body follows the window's continuous corners, so the
            // wallpaper and the veil are clipped to the same rounded shape.
            const float body_rounding = ImGui::GetStyle().WindowRounding;
            if (!front && applied->background.Valid() &&
                layout.background.mode != anomaly::PlatformUiBackgroundMode::Disabled) {
                const auto placement = anomaly::ComputePlatformUiBackgroundPlacement(
                    layout.background.mode, applied->background.width,
                    applied->background.height, origin.x, origin.y, size.x, size.y);
                if (placement.Visible()) {
                    anomaly::UiTextureDrawRequest request;
                    request.x = placement.x;
                    request.y = placement.y;
                    request.width = placement.width;
                    request.height = placement.height;
                    request.uv0_x = placement.uv0_x;
                    request.uv0_y = placement.uv0_y;
                    request.uv1_x = placement.uv1_x;
                    request.uv1_y = placement.uv1_y;
                    request.tint_rgba = ThemeTintRgba(
                        layout.background.tint, layout.background.opacity);
                    list->PushClipRect(
                        origin, ImVec2(origin.x + size.x, origin.y + size.y), true);
                    const bool covers_body = placement.x <= origin.x + 0.5f &&
                        placement.y <= origin.y + 0.5f &&
                        placement.x + placement.width >= origin.x + size.x - 0.5f &&
                        placement.y + placement.height >= origin.y + size.y - 0.5f;
                    EmitThemeImage(applied->background, request, list,
                        covers_body ? body_rounding : 0.0F);
                    list->PopClipRect();
                }
            }
            // The single opaque-ish surface of the shell. Every panel fill token
            // is transparent while a theme is active, so this veil is the only
            // thing standing in for them, and it is painted *below* the stickers
            // and below the shell content. That ordering is what gives a sticker
            // a solid panel to sit on without letting it reach a label.
            if (!front) {
                const anomaly::PlatformUiColor veil = anomaly::PlatformUiSurfaceColor();
                // surfaceOpacity only ever described the wallpaper showing
                // through the shell. With no wallpaper there is nothing behind
                // the veil to reveal, so it stays fully opaque and the shell
                // keeps one solid palette colour for the stickers to sit on.
                const anomaly::PlatformUiBackground& background =
                    applied->layout.background;
                const bool wallpaper = applied->background.Valid() &&
                    background.mode != anomaly::PlatformUiBackgroundMode::Disabled &&
                    background.opacity > 0.0f;
                const float veil_alpha =
                    wallpaper ? anomaly::GetPlatformUiSurfaceAlpha() : 1.0f;
                if (veil_alpha > 0.0f) {
                    const auto channel = [](const float value) {
                        return static_cast<int>(value * 255.0f + 0.5f);
                    };
                    list->PushClipRect(
                        origin, ImVec2(origin.x + size.x, origin.y + size.y), true);
                    list->AddRectFilled(
                        origin, ImVec2(origin.x + size.x, origin.y + size.y),
                        IM_COL32(
                            channel(veil.red), channel(veil.green), channel(veil.blue),
                            channel(veil_alpha)),
                        body_rounding);
                    list->PopClipRect();
                }
            }
            // Replacing the window clip rectangle with a wider one is what lets
            // a `behind` sticker paint outside the shell window; the renderer
            // still clamps every command to the host swap chain.
            if (!front) {
                list->PushClipRect(
                    ImVec2(-kThemeStickerClipExtent, -kThemeStickerClipExtent),
                    ImVec2(kThemeStickerClipExtent, kThemeStickerClipExtent), false);
            }
            for (std::size_t index = 0;
                    stickers && index < layout.stickers.size() &&
                    index < applied->stickers.size(); ++index) {
                const auto& sticker = layout.stickers[index];
                if ((sticker.layer == anomaly::PlatformUiStickerLayer::Front) != front) {
                    continue;
                }
                const ThemeImage& image = applied->stickers[index];
                if (!image.Valid()) continue;
                const auto placement = anomaly::ComputePlatformUiStickerPlacement(
                    sticker, image.width, image.height, size.x, size.y);
                if (!placement.Visible()) continue;
                anomaly::UiTextureDrawRequest request;
                request.x = origin.x + placement.x;
                request.y = origin.y + placement.y;
                request.width = placement.width;
                request.height = placement.height;
                request.rotation_degrees = placement.rotation;
                request.uv0_x = placement.uv0_x;
                request.uv0_y = placement.uv0_y;
                request.uv1_x = placement.uv1_x;
                request.uv1_y = placement.uv1_y;
                request.tint_rgba = ThemeTintRgba(sticker.tint, sticker.opacity);
                request.on_top = front;
                EmitThemeImage(image, request, list);
            }
            if (!front) list->PopClipRect();
        } catch (...) {
            // A theme is decoration: a failed draw must never disturb the shell.
        }
    }

    using Route = anomaly::PlatformUiRoute;
    using Tab = anomaly::PlatformUiPluginTab;
    using Filter = anomaly::PlatformUiPluginFilter;
    using Sort = anomaly::PlatformUiPluginSort;
    using DiagnosticTab = anomaly::PlatformUiDiagnosticsTab;
    using Intent = anomaly::PlatformUiIntent;
    using Mutation = anomaly::PlatformUiPluginMutation;

    enum class IntentExecutionState : std::uint8_t {
        Pending,
        Running,
        Settled,
    };

    enum class LayoutMode : std::uint8_t {
        Wide,
        Standard,
        Compact,
    };

    enum class DeveloperPanel : std::uint8_t {
        Plugins,
        Services,
        Hooks,
        Memory,
        NteProfile,
    };

    enum class DeveloperPluginTab : std::uint8_t {
        Overview,
        Capabilities,
        Performance,
        Logs,
    };

    enum class SettingsSection : std::uint8_t {
        Interface,
        Input,
        Updates,
        Diagnostics,
        Advanced,
        About,
    };

    // One editable row in the third-party plugin source editor. The URL lives
    // in a fixed buffer because the host does not vendor imgui_stdlib.
    struct RepositoryChannelRow {
        std::array<char, 1024> url{};
        bool enabled{true};
    };

    struct SettingsApplyMailbox final {
        std::mutex mutex;
        std::optional<anomaly::PlatformSettingsApplyResult> result;
    };

    // Notice acceptance write result, filled by the lifecycle domain.
    struct NoticeAcceptMailbox final {
        std::mutex mutex;
        std::optional<bool> result;
    };

    struct RepositoryConfigureResult final {
        anomaly::PluginRepositoryConfig config;
        anomaly::RepositoryOperationSubmission submission;
    };

    struct RepositoryConfigureMailbox final {
        std::mutex mutex;
        std::optional<RepositoryConfigureResult> result;
    };

    struct QueuedIntent final {
        Intent intent;
        std::uint64_t operation_id{};
        std::vector<anomaly::AffectedPlugin> affected;
        std::map<std::string, std::uint64_t, std::less<>> generations;
        std::shared_ptr<std::atomic<IntentExecutionState>> execution_state;
    };

    // Keeps the PlatformUi owner alive for the complete dispatcher invocation,
    // including the interval after Invoke reports a timeout but before the
    // queued callback is finally cancelled or completes.
    struct InvocationGuard final {
        std::shared_ptr<PlatformUi> owner;
        std::function<void()> on_abandon;
        std::atomic_bool callback_started{};
        ~InvocationGuard() {
            if (!callback_started.load(std::memory_order_acquire) && on_abandon) {
                try {
                    on_abandon();
                } catch (...) {
                }
            }
            if (owner != nullptr) owner->LeaveInvocation();
        }

        void MarkCallbackStarted() noexcept {
            callback_started.store(true, std::memory_order_release);
        }
    };

    struct CatalogCache final {
        std::optional<anomaly::PluginCatalogSnapshot> catalog;
        std::optional<anomaly::PluginDependencyPlan> dependencies;
        anomaly::PluginDisplayNameMap display_names;
        anomaly::PluginDescriptionMap descriptions;
    };

    struct AwaitingBatch final {
        QueuedIntent queued;
        std::map<std::string, std::uint64_t, std::less<>> generations;
        struct Observation final {
            bool present{};
            std::uint64_t generation{};
            anomaly::PlatformUiPluginState state{anomaly::PlatformUiPluginState::Unknown};
            bool enabled{};

            friend bool operator==(const Observation&, const Observation&) = default;
        };
        std::map<std::string, Observation, std::less<>> last_observations;
        bool observed_once{};
        std::chrono::steady_clock::time_point deadline{};
    };

    struct PendingMemoryWrite final {
        std::uintptr_t address{};
        std::vector<std::uint8_t> bytes;
        bool patch{};
    };

    struct PerformanceRow final {
        const anomaly::InstalledPluginView* plugin{};
        const CallbackMetricsView* metrics{};
        bool update{};
    };

    [[nodiscard]] const char* Text(const anomaly::MessageId id) const noexcept {
        return diagnostics_.translator->Text(id).data();
    }

    [[nodiscard]] std::string Format(
        const anomaly::MessageId id,
        const std::span<const std::string_view> arguments) const {
        return diagnostics_.translator->Format(id, arguments);
    }

    [[nodiscard]] std::string StableLabel(
        const anomaly::MessageId id, const std::string_view stable_id) const {
        return anomaly::StableDisplayLabel(diagnostics_.translator->Text(id), stable_id);
    }

    const char* RouteLabel(Route route) const noexcept {
        switch (route) {
        case Route::Plugins: return Text(anomaly::MessageId::ShellRoutePlugins);
        case Route::NteCompatibility:
            return Text(anomaly::MessageId::ShellRouteNteCompatibility);
        case Route::Diagnostics: return Text(anomaly::MessageId::ShellRouteDiagnostics);
        case Route::Settings: return Text(anomaly::MessageId::ShellRouteSettings);
        }
        return Text(anomaly::MessageId::CommonUnknown);
    }

    const char* PluginTabLabel(Tab tab) const noexcept {
        switch (tab) {
        case Tab::Installed: return Text(anomaly::MessageId::PluginsTabInstalled);
        case Tab::Available: return Text(anomaly::MessageId::PluginsTabAvailable);
        case Tab::Updates: return Text(anomaly::MessageId::PluginsTabUpdates);
        case Tab::ThirdParty: return Text(anomaly::MessageId::PluginsTabThirdParty);
        }
        return Text(anomaly::MessageId::CommonUnknown);
    }

    const char* FilterLabel(Filter filter) const noexcept {
        switch (filter) {
        case Filter::All: return Text(anomaly::MessageId::PluginsFilterAll);
        case Filter::Running: return Text(anomaly::MessageId::PluginsFilterRunning);
        case Filter::Disabled: return Text(anomaly::MessageId::PluginsFilterDisabled);
        case Filter::Issues: return Text(anomaly::MessageId::PluginsFilterIssues);
        case Filter::Favorites: return Text(anomaly::MessageId::PluginsFilterFavorites);
        }
        return Text(anomaly::MessageId::CommonUnknown);
    }

    const char* SortLabel(Sort sort) const noexcept {
        switch (sort) {
        case Sort::Name: return Text(anomaly::MessageId::PluginsSortName);
        case Sort::State: return Text(anomaly::MessageId::PluginsSortState);
        case Sort::Author: return Text(anomaly::MessageId::PluginsSortAuthor);
        }
        return Text(anomaly::MessageId::PluginsSortName);
    }

    const char* DiagnosticTabLabel(DiagnosticTab tab) const noexcept {
        switch (tab) {
        case DiagnosticTab::Overview: return Text(anomaly::MessageId::DiagnosticsTabOverview);
        case DiagnosticTab::PluginPerformance:
            return Text(anomaly::MessageId::DiagnosticsTabPluginPerformance);
        case DiagnosticTab::Logs: return Text(anomaly::MessageId::DiagnosticsTabLogs);
        case DiagnosticTab::Developer: return Text(anomaly::MessageId::DiagnosticsTabDeveloper);
        }
        return Text(anomaly::MessageId::DiagnosticsTabOverview);
    }

    const char* ServiceStateName(anomaly::ServiceState state) const noexcept {
        switch (state) {
        case anomaly::ServiceState::Registered:
            return Text(anomaly::MessageId::ServiceStateRegistered);
        case anomaly::ServiceState::Starting:
            return Text(anomaly::MessageId::ServiceStateStarting);
        case anomaly::ServiceState::Ready: return Text(anomaly::MessageId::ServiceStateReady);
        case anomaly::ServiceState::Degraded:
            return Text(anomaly::MessageId::ServiceStateDegraded);
        case anomaly::ServiceState::Failed: return Text(anomaly::MessageId::ServiceStateFailed);
        case anomaly::ServiceState::Stopping:
            return Text(anomaly::MessageId::ServiceStateStopping);
        case anomaly::ServiceState::Stopped: return Text(anomaly::MessageId::ServiceStateStopped);
        }
        return Text(anomaly::MessageId::CommonUnknown);
    }

    const char* NteLevelName(anomaly::NteCompatibilityLevel level) const noexcept {
        switch (level) {
        case anomaly::NteCompatibilityLevel::Unknown:
            return Text(anomaly::MessageId::CommonUnknown);
        case anomaly::NteCompatibilityLevel::CoreOnly:
            return Text(anomaly::MessageId::NteLevelCoreOnly);
        case anomaly::NteCompatibilityLevel::Partial:
            return Text(anomaly::MessageId::NteLevelPartial);
        case anomaly::NteCompatibilityLevel::Supported:
            return Text(anomaly::MessageId::NteLevelSupported);
        }
        return Text(anomaly::MessageId::CommonUnknown);
    }

    static ImVec4 StateColor(anomaly::PlatformUiPluginState state) noexcept {
        const auto& theme = anomaly::PlatformUiTheme();
        switch (state) {
        case anomaly::PlatformUiPluginState::Active:
            return ThemeColor(theme.success);
        case anomaly::PlatformUiPluginState::Disabled:
            return ThemeColor(theme.text_muted);
        case anomaly::PlatformUiPluginState::Loaded:
            return ThemeColor(theme.info);
        default:
            return ThemeColor(theme.warning);
        }
    }

    static anomaly::PluginOperationReason OperationReasonForState(
        anomaly::PlatformUiPluginState state) noexcept {
        switch (state) {
        case anomaly::PlatformUiPluginState::Disabled:
            return anomaly::PluginOperationReason::Disabled;
        case anomaly::PlatformUiPluginState::Rejected:
            return anomaly::PluginOperationReason::Rejected;
        case anomaly::PlatformUiPluginState::Incompatible:
            return anomaly::PluginOperationReason::Incompatible;
        case anomaly::PlatformUiPluginState::DependencyBlocked:
            return anomaly::PluginOperationReason::DependencyBlocked;
        case anomaly::PlatformUiPluginState::WaitingForService:
            return anomaly::PluginOperationReason::ProviderUnavailable;
        case anomaly::PlatformUiPluginState::Faulted:
        case anomaly::PlatformUiPluginState::Quarantined:
        case anomaly::PlatformUiPluginState::Stopping:
        case anomaly::PlatformUiPluginState::Unknown:
            return anomaly::PluginOperationReason::BackendFailure;
        case anomaly::PlatformUiPluginState::Active:
        case anomaly::PlatformUiPluginState::Loaded:
            return anomaly::PluginOperationReason::None;
        }
        return anomaly::PluginOperationReason::BackendFailure;
    }

    static bool IsHealthyPluginState(anomaly::PlatformUiPluginState state) noexcept {
        return state == anomaly::PlatformUiPluginState::Active ||
            state == anomaly::PlatformUiPluginState::Loaded;
    }

    static bool TryClaimIntent(const QueuedIntent& queued) noexcept {
        if (queued.execution_state == nullptr) return true;
        auto expected = IntentExecutionState::Pending;
        return queued.execution_state->compare_exchange_strong(
            expected, IntentExecutionState::Running,
            std::memory_order_acq_rel, std::memory_order_acquire);
    }

    static bool TrySettleIntent(
        const QueuedIntent& queued, IntentExecutionState expected_state) noexcept {
        if (queued.execution_state == nullptr) return true;
        auto expected = expected_state;
        return queued.execution_state->compare_exchange_strong(
            expected, IntentExecutionState::Settled,
            std::memory_order_acq_rel, std::memory_order_acquire);
    }

    [[nodiscard]] std::shared_ptr<InvocationGuard> BeginInvocation() {
        const auto self = shared_from_this();
        auto guard = std::make_shared<InvocationGuard>();
        {
            std::scoped_lock lock(lifetime_mutex_);
            if (closing_) return {};
            ++outstanding_invocations_;
        }
        guard->owner = self;
        return guard;
    }

    void LeaveInvocation() noexcept {
        {
            std::scoped_lock lock(lifetime_mutex_);
            if (outstanding_invocations_ != 0) --outstanding_invocations_;
        }
        lifetime_condition_.notify_all();
    }

    [[nodiscard]] bool EnterCallback(
        std::shared_ptr<QueuedIntent> rejected = {}) noexcept {
        std::scoped_lock lock(lifetime_mutex_);
        if (closing_) {
            if (rejected != nullptr) {
                try {
                    rejected_callbacks_.push_back(std::move(rejected));
                } catch (...) {
                    // The owner is already closing. A rejected intent has no
                    // executable callback left; leave its shared execution
                    // state for the dispatcher completion path.
                }
            }
            return false;
        }
        ++active_callbacks_;
        return true;
    }

    void LeaveCallback() noexcept {
        {
            std::scoped_lock lock(lifetime_mutex_);
            if (active_callbacks_ != 0) --active_callbacks_;
        }
        lifetime_condition_.notify_all();
    }

    void ExecuteIntentCallback(const std::shared_ptr<QueuedIntent>& pending) {
        if (!EnterCallback(pending)) return;
        struct CallbackScope final {
            PlatformUi* owner;
            ~CallbackScope() { owner->LeaveCallback(); }
        } scope{this};
        ExecuteIntent(*pending);
    }

    void FlushMemoryCallback() {
        if (!EnterCallback()) {
            CancelMemoryWork();
            return;
        }
        struct CallbackScope final {
            PlatformUi* owner;
            ~CallbackScope() { owner->LeaveCallback(); }
        } scope{this};
        struct MemoryInvocationScope final {
            PlatformUi* owner;
            ~MemoryInvocationScope() { owner->CompleteMemoryInvocation(); }
        } memory_scope{this};
        std::scoped_lock operation_lock(operation_mutex_);
        FlushDeferredMemory();
    }

    void CompleteMemoryInvocation() noexcept {
        std::scoped_lock operation_lock(operation_mutex_);
        memory_invocation_pending_ = false;
    }

    void CancelOutstandingOperations() {
        // The caller owns operation_mutex_. The recursive mutex also keeps
        // ApplyIntentFailure safe when it publishes cancellation results.
        std::vector<QueuedIntent> queued;
        std::vector<AwaitingBatch> batches;
        std::vector<std::shared_ptr<QueuedIntent>> rejected;
        queued.swap(queued_intents_);
        batches.swap(awaiting_batches_);
        {
            std::scoped_lock lock(lifetime_mutex_);
            rejected.swap(rejected_callbacks_);
        }
        const auto cancel = [this](const QueuedIntent& item, IntentExecutionState state) {
            static_cast<void>(ApplyIntentFailure(
                item, state, anomaly::PlatformUiResultCode::ProviderUnavailable,
                anomaly::PluginOperationReason::ProviderUnavailable,
                "UI owner closed before the lifecycle operation settled", true));
        };
        for (const auto& item : queued) cancel(item, IntentExecutionState::Pending);
        for (const auto& batch : batches) cancel(batch.queued, IntentExecutionState::Running);
        for (const auto& item : rejected) {
            if (item != nullptr) cancel(*item, IntentExecutionState::Pending);
        }
    }

    [[nodiscard]] ShutdownResult QuarantineResult() {
        RevokeManagementWindow();
        std::optional<anomaly::PlatformUiState> state;
        if (operation_mutex_.try_lock()) {
            state = model_.State();
            operation_mutex_.unlock();
        }
        return {std::move(state), false};
    }

    void RevokeManagementWindow() noexcept {
        if (management_window_scope_ == nullptr) return;
        static_cast<void>(management_window_scope_->FreezeCallbackSources());
        static_cast<void>(management_window_scope_->RevokeAll());
    }

    void SyncInputBuffers() {
        std::snprintf(search_.data(), search_.size(), "%s", model_.State().search.c_str());
        std::snprintf(log_filter_.data(), log_filter_.size(), "%s",
            model_.State().diagnostics_log_filter.c_str());
    }

    void RecordPerformance(
        const PlatformUiPerformanceStage stage,
        const std::chrono::steady_clock::time_point started) const noexcept {
        if (started == std::chrono::steady_clock::time_point{} ||
            !diagnostics_.performance_probe) {
            return;
        }
        try {
            diagnostics_.performance_probe(stage, std::chrono::steady_clock::now() - started);
        } catch (...) {
        }
    }

    [[nodiscard]] bool PerformanceDiagnosticsEnabled() const noexcept {
        if (!diagnostics_.performance_probe_enabled) return false;
        try {
            return diagnostics_.performance_probe_enabled();
        } catch (...) {
            return false;
        }
    }

    std::shared_ptr<const CatalogCache> CatalogSnapshot() const {
        std::scoped_lock lock(catalog_mutex_);
        return catalog_cache_;
    }

    void RefreshSnapshot(const bool measure, const bool full_diagnostics = true) {
        const auto refresh_started = measure ? std::chrono::steady_clock::now()
                                             : std::chrono::steady_clock::time_point{};
        auto phase_started = refresh_started;
        // The worker publishes immutable catalogs. Retain this generation for
        // the frame instead of copying every manifest, dependency and label.
        const auto catalog = CatalogSnapshot();
        RecordPerformance(PlatformUiPerformanceStage::RefreshCatalog, phase_started);
        phase_started = measure ? std::chrono::steady_clock::now()
                                : std::chrono::steady_clock::time_point{};
        auto runtime_plugins =
            full_diagnostics ? plugins_.Plugins() : plugins_.PluginsSummary();
        RecordPerformance(PlatformUiPerformanceStage::RuntimePlugins, phase_started);
        std::map<std::string, anomaly::PluginEnablementDecision, std::less<>> enablement;
        for (const auto& plugin : runtime_plugins) {
            enablement.emplace(plugin.id, anomaly::PluginEnablementDecision{
                plugin.enabled, true, plugin.enabled ? "enabled by runtime" : "disabled by configuration"});
        }

        phase_started = measure ? std::chrono::steady_clock::now()
                                : std::chrono::steady_clock::time_point{};
        anomaly::PlatformUiSnapshot snapshot;
        if (catalog && catalog->catalog && catalog->dependencies) {
            snapshot = anomaly::BuildPlatformUiSnapshot(
                ++revision_, std::move(runtime_plugins), *catalog->catalog, *catalog->dependencies,
                enablement, catalog->display_names, catalog->descriptions);
        } else {
            snapshot = anomaly::BuildPlatformUiSnapshot(++revision_, std::move(runtime_plugins));
        }
        RecordPerformance(PlatformUiPerformanceStage::BuildSnapshot, phase_started);
        snapshot.diagnostics.runtime_version = diagnostics_.runtime_version;
        snapshot.diagnostics.process_id = GetCurrentProcessId();
        snapshot.diagnostics.healthy = true;
        if (diagnostics_.repository_snapshot) {
            phase_started = measure ? std::chrono::steady_clock::now()
                                    : std::chrono::steady_clock::time_point{};
            snapshot.repository = diagnostics_.repository_snapshot();
            RecordPerformance(PlatformUiPerformanceStage::RepositorySnapshot, phase_started);
        }
        if (diagnostics_.service_graph) {
            phase_started = measure ? std::chrono::steady_clock::now()
                                    : std::chrono::steady_clock::time_point{};
            const auto graph = diagnostics_.service_graph();
            snapshot.diagnostics.healthy = graph.error == ERROR_SUCCESS && graph.failures.empty();
            for (const auto& failure : graph.failures) {
                snapshot.diagnostics.recent_faults.push_back(
                    failure.service_id + ": error " + std::to_string(failure.error));
            }
            RecordPerformance(PlatformUiPerformanceStage::ServiceGraphSnapshot, phase_started);
        }
        if (full_diagnostics) {
            phase_started = measure ? std::chrono::steady_clock::now()
                                    : std::chrono::steady_clock::time_point{};
            std::vector<anomaly::AvailableServiceVersion> services;
            for (const auto& service : anomaly::ProcessAdapterServices().Snapshot()) {
                services.push_back({service.id, service.version});
            }
            RecordPerformance(PlatformUiPerformanceStage::AdapterServicesSnapshot, phase_started);
            phase_started = measure ? std::chrono::steady_clock::now()
                                    : std::chrono::steady_clock::time_point{};
            if (diagnostics_.nte_compatibility) {
                snapshot.nte_compatibility = diagnostics_.nte_compatibility();
                snapshot.nte_compatibility.services = std::move(services);
            } else {
                snapshot.nte_compatibility = anomaly::BuildNteCompatibilitySnapshot(
                    {}, {}, {}, std::move(services));
                snapshot.nte_compatibility.reason =
                    "NTE compatibility provider is not published by this host";
            }
            RecordPerformance(PlatformUiPerformanceStage::NteCompatibilitySnapshot, phase_started);
        } else {
            snapshot.nte_compatibility = model_.Snapshot().nte_compatibility;
        }
        phase_started = measure ? std::chrono::steady_clock::now()
                                : std::chrono::steady_clock::time_point{};
        snapshot.operation_results = model_.Snapshot().operation_results;
        snapshot.operation_plans = model_.Snapshot().operation_plans;
        ResolveAwaitingBatch(snapshot);
        model_.Publish(std::move(snapshot));
        RecordPerformance(PlatformUiPerformanceStage::ModelPublish, phase_started);
        phase_started = measure ? std::chrono::steady_clock::now()
                                : std::chrono::steady_clock::time_point{};
        RefreshSettingsState();
        RecordPerformance(PlatformUiPerformanceStage::SettingsRefresh, phase_started);
        RecordPerformance(PlatformUiPerformanceStage::RefreshTotal, refresh_started);
    }

    [[nodiscard]] bool SettingsDirty() const noexcept {
        return settings_draft_.has_value() && settings_snapshot_.ready &&
            *settings_draft_ != settings_snapshot_.values;
    }

    static Route RouteFromKey(const std::string_view route) noexcept {
        if (route == "diagnostics") return Route::Diagnostics;
        if (route == "settings") return Route::Settings;
        return Route::Plugins;
    }

    void RefreshSettingsState() {
        if (settings_apply_mailbox_ != nullptr) {
            std::optional<anomaly::PlatformSettingsApplyResult> result;
            {
                std::scoped_lock lock(settings_apply_mailbox_->mutex);
                result.swap(settings_apply_mailbox_->result);
            }
            if (result) {
                settings_save_pending_ = false;
                if (result->Applied()) {
                    settings_snapshot_ = result->snapshot;
                    settings_draft_ = result->snapshot.values;
                    settings_scale_edit_percent_.reset();
                    settings_base_revision_ = result->snapshot.revision;
                    settings_apply_error_.clear();
                    status_ = Text(anomaly::MessageId::SettingsSaved);
                    status_failure_ = false;
                    if (settings_route_after_save_) {
                        const Route route = *settings_route_after_save_;
                        settings_route_after_save_.reset();
                        Navigate(route);
                    }
                } else {
                    settings_apply_error_ = result->message;
                    settings_validation_errors_ = std::move(result->validation_errors);
                    status_ = Text(anomaly::MessageId::SettingsSaveFailed);
                    status_failure_ = true;
                }
            }
        }

        if (notice_accept_mailbox_ != nullptr) {
            std::scoped_lock lock(notice_accept_mailbox_->mutex);
            notice_accept_mailbox_->result.reset();
        }

        if (repository_configure_mailbox_ != nullptr) {
            std::optional<RepositoryConfigureResult> result;
            {
                std::scoped_lock lock(repository_configure_mailbox_->mutex);
                result.swap(repository_configure_mailbox_->result);
            }
            if (result) {
                repo_editor_save_pending_ = false;
                if (result->submission.accepted) {
                    LoadRepositoryEditor(result->config);
                    repo_editor_status_ = Text(anomaly::MessageId::SettingsRepositoriesApplied);
                    repo_editor_status_failure_ = false;
                    status_ = repo_editor_status_;
                    status_failure_ = false;
                } else {
                    const std::array<std::string_view, 1> arguments{
                        result->submission.message};
                    repo_editor_status_ = Format(
                        anomaly::MessageId::SettingsRepositoriesApplyFailed, arguments);
                    repo_editor_status_failure_ = true;
                }
            }
        }

        if (!diagnostics_.settings_snapshot) return;
        const anomaly::PlatformSettingsSnapshot published = diagnostics_.settings_snapshot();
        const bool was_ready = settings_snapshot_.ready;
        const bool dirty = SettingsDirty();
        settings_snapshot_ = published;
        if (published.ready && (!settings_draft_ ||
                (!dirty && !settings_save_pending_ && !settings_scale_edit_percent_))) {
            settings_draft_ = published.values;
            settings_scale_edit_percent_.reset();
            settings_base_revision_ = published.revision;
            settings_apply_error_.clear();
        }
        if (!settings_route_restored_ && published.ready) {
            settings_route_restored_ = true;
            if (!was_ready && published.values.interface_remember_last_route &&
                model_.State().route == Route::Plugins) {
                model_.State().route = RouteFromKey(published.last_route);
            }
        }
        ApplySettingsPreview();
    }

    void ApplySettingsPreview() {
        if (!settings_draft_) return;
        const auto& values = *settings_draft_;
        const bool custom_colors_changed =
            anomaly::GetPlatformUiCustomColors() != values.interface_custom_colors;
        if (custom_colors_changed) {
            anomaly::SetPlatformUiCustomColors(values.interface_custom_colors);
        }
        const bool palette_changed =
            anomaly::GetPlatformUiPalette() != values.interface_palette;
        if (palette_changed) {
            anomaly::SetPlatformUiPalette(values.interface_palette);
        }
        if (palette_changed ||
            (values.interface_palette == anomaly::PlatformUiPalette::Custom &&
                custom_colors_changed)) {
            ApplyPlatformUiStyle();
        }
        anomaly::glass::SetReduceMotion(values.interface_reduced_motion);
        if (anomaly::glass::ReduceTransparency() != values.interface_reduced_transparency) {
            anomaly::glass::SetReduceTransparency(values.interface_reduced_transparency);
            theme_style_dirty_ = true;
        }
        SetDeveloperMode(values.advanced_developer_mode);
        anomaly::SetHostUiInputCapturePolicy(values.input_capture_policy);
        ImGuiIO& io = ImGui::GetIO();
        static_cast<void>(ApplyPlatformUiFontScale(
            static_cast<float>(values.interface_scale_percent) / 100.0f));
        if (values.input_gamepad_navigation) io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
        else io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableGamepad;
    }

    static ImVec4 ThemeColor(const anomaly::PlatformUiColor& color) noexcept {
        return {color.red, color.green, color.blue, color.alpha};
    }

    static ImVec4 ThemeColorWithAlpha(
        const anomaly::PlatformUiColor& color, const float alpha) noexcept {
        return {color.red, color.green, color.blue, alpha};
    }

    static ImVec4 AccentColor() noexcept { return ThemeColor(anomaly::PlatformUiTheme().accent); }
    static ImVec4 SuccessColor() noexcept { return ThemeColor(anomaly::PlatformUiTheme().success); }
    static ImVec4 WarningColor() noexcept { return ThemeColor(anomaly::PlatformUiTheme().warning); }
    static ImVec4 ErrorColor() noexcept { return ThemeColor(anomaly::PlatformUiTheme().danger); }
    static ImVec4 InfoColor() noexcept { return ThemeColor(anomaly::PlatformUiTheme().info); }
    static ImVec4 SurfaceColor() noexcept {
        return ThemeColor(anomaly::PlatformUiTheme().child_background);
    }
    static ImVec4 RaisedColor() noexcept {
        return ThemeColor(anomaly::PlatformUiTheme().popup_background);
    }
    static ImVec4 NavColor() noexcept {
        return ThemeColor(anomaly::PlatformUiTheme().navigation_background);
    }

    [[nodiscard]] const char* DisplayPluginState(
        const anomaly::PlatformUiPluginState state) const noexcept {
        switch (state) {
        case anomaly::PlatformUiPluginState::Active:
            return Text(anomaly::MessageId::PluginStateRunning);
        case anomaly::PlatformUiPluginState::Loaded:
            return Text(anomaly::MessageId::PluginStateLoaded);
        case anomaly::PlatformUiPluginState::Disabled:
            return Text(anomaly::MessageId::PluginStateDisabled);
        case anomaly::PlatformUiPluginState::Faulted:
            return Text(anomaly::MessageId::PluginStateFaulted);
        case anomaly::PlatformUiPluginState::Quarantined:
            return Text(anomaly::MessageId::PluginStateQuarantined);
        case anomaly::PlatformUiPluginState::WaitingForService:
            return Text(anomaly::MessageId::PluginStateWaitingForService);
        case anomaly::PlatformUiPluginState::Rejected:
            return Text(anomaly::MessageId::PluginStatePackageRejected);
        case anomaly::PlatformUiPluginState::DependencyBlocked:
            return Text(anomaly::MessageId::PluginStateDependencyBlocked);
        case anomaly::PlatformUiPluginState::Incompatible:
            return Text(anomaly::MessageId::PluginStateIncompatible);
        case anomaly::PlatformUiPluginState::Stopping:
            return Text(anomaly::MessageId::PluginStateStopping);
        case anomaly::PlatformUiPluginState::Unknown:
            return Text(anomaly::MessageId::CommonUnknown);
        }
        return Text(anomaly::MessageId::CommonUnknown);
    }

    [[nodiscard]] const char* DisplayRepositoryState(
        const anomaly::RepositoryCoordinatorState state) const noexcept {
        switch (state) {
        case anomaly::RepositoryCoordinatorState::Disabled:
            return Text(anomaly::MessageId::RepositoryStateDisabled);
        case anomaly::RepositoryCoordinatorState::Refreshing:
            return Text(anomaly::MessageId::RepositoryStateRefreshing);
        case anomaly::RepositoryCoordinatorState::Ready:
            return Text(anomaly::MessageId::RepositoryStateReady);
        case anomaly::RepositoryCoordinatorState::Degraded:
            return Text(anomaly::MessageId::RepositoryStateDegraded);
        case anomaly::RepositoryCoordinatorState::Unavailable:
            return Text(anomaly::MessageId::RepositoryStateUnavailable);
        case anomaly::RepositoryCoordinatorState::Stopped:
            return Text(anomaly::MessageId::RepositoryStateStopped);
        }
        return Text(anomaly::MessageId::RepositoryStateUnavailable);
    }

    [[nodiscard]] const char* DisplayRepositoryOperationState(
        const anomaly::RepositoryOperationState state) const noexcept {
        switch (state) {
        case anomaly::RepositoryOperationState::Queued:
            return Text(anomaly::MessageId::RepositoryOperationQueued);
        case anomaly::RepositoryOperationState::Downloading:
            return Text(anomaly::MessageId::RepositoryOperationDownloading);
        case anomaly::RepositoryOperationState::Installing:
            return Text(anomaly::MessageId::RepositoryOperationInstalling);
        case anomaly::RepositoryOperationState::Uninstalling:
            return Text(anomaly::MessageId::RepositoryOperationUninstalling);
        case anomaly::RepositoryOperationState::Succeeded:
            return Text(anomaly::MessageId::RepositoryOperationSucceeded);
        case anomaly::RepositoryOperationState::Failed:
            return Text(anomaly::MessageId::RepositoryOperationFailed);
        case anomaly::RepositoryOperationState::Cancelled:
            return Text(anomaly::MessageId::RepositoryOperationCancelled);
        }
        return Text(anomaly::MessageId::RepositoryOperationFailed);
    }

    [[nodiscard]] static ImVec4 PluginStateColor(
        const anomaly::PlatformUiPluginState state) noexcept {
        switch (state) {
        case anomaly::PlatformUiPluginState::Active: return SuccessColor();
        case anomaly::PlatformUiPluginState::Loaded: return InfoColor();
        case anomaly::PlatformUiPluginState::Faulted:
        case anomaly::PlatformUiPluginState::Quarantined:
        case anomaly::PlatformUiPluginState::Rejected:
            return ErrorColor();
        case anomaly::PlatformUiPluginState::Disabled:
            return ThemeColor(anomaly::PlatformUiTheme().text_muted);
        default: return WarningColor();
        }
    }

    [[nodiscard]] static ShellGlyph RouteGlyph(const Route route) noexcept {
        switch (route) {
        case Route::Plugins: return ShellGlyph::Package;
        case Route::NteCompatibility: return ShellGlyph::Shield;
        case Route::Diagnostics: return ShellGlyph::Terminal;
        case Route::Settings: return ShellGlyph::Settings;
        }
        return ShellGlyph::Info;
    }

    [[nodiscard]] static ShellGlyph StateGlyph(
        const anomaly::PlatformUiPluginState state) noexcept {
        switch (state) {
        case anomaly::PlatformUiPluginState::Active: return ShellGlyph::Check;
        case anomaly::PlatformUiPluginState::Loaded: return ShellGlyph::Info;
        case anomaly::PlatformUiPluginState::Disabled: return ShellGlyph::Stop;
        default: return ShellGlyph::Warning;
        }
    }

    [[nodiscard]] const char* MutationLabel(const Mutation mutation) const noexcept {
        switch (mutation) {
        case Mutation::Start: return Text(anomaly::MessageId::OperationStartingPlugin);
        case Mutation::Stop: return Text(anomaly::MessageId::OperationStoppingPlugin);
        case Mutation::Reload: return Text(anomaly::MessageId::OperationReloadingPlugin);
        case Mutation::Enable: return Text(anomaly::MessageId::OperationEnablingPlugin);
        case Mutation::Disable: return Text(anomaly::MessageId::OperationDisablingPlugin);
        case Mutation::SetVisible:
            return Text(anomaly::MessageId::OperationUpdatingPluginWindow);
        case Mutation::ReloadAll:
            return Text(anomaly::MessageId::OperationReloadingInstalledPlugins);
        case Mutation::None: return Text(anomaly::MessageId::OperationPlugin);
        }
        return Text(anomaly::MessageId::OperationPlugin);
    }

    [[nodiscard]] const char* MutationActionLabel(const Mutation mutation) const noexcept {
        switch (mutation) {
        case Mutation::Start: return Text(anomaly::MessageId::CommonStart);
        case Mutation::Stop: return Text(anomaly::MessageId::CommonStop);
        case Mutation::Reload:
        case Mutation::ReloadAll: return Text(anomaly::MessageId::CommonReload);
        case Mutation::Enable: return Text(anomaly::MessageId::CommonEnable);
        case Mutation::Disable: return Text(anomaly::MessageId::CommonDisable);
        case Mutation::SetVisible: return Text(anomaly::MessageId::CommonUpdate);
        case Mutation::None: return Text(anomaly::MessageId::OperationPlugin);
        }
        return Text(anomaly::MessageId::OperationPlugin);
    }

    [[nodiscard]] const char* OperationStateLabel(
        const anomaly::PlatformUiOperationState state) const noexcept {
        switch (state) {
        case anomaly::PlatformUiOperationState::Succeeded:
            return Text(anomaly::MessageId::CommonSucceeded);
        case anomaly::PlatformUiOperationState::PartiallyFailed:
        case anomaly::PlatformUiOperationState::Failed:
            return Text(anomaly::MessageId::CommonFailed);
        case anomaly::PlatformUiOperationState::Cancelled:
            return Text(anomaly::MessageId::OperationCancelled);
        case anomaly::PlatformUiOperationState::Idle:
        case anomaly::PlatformUiOperationState::Submitted:
        case anomaly::PlatformUiOperationState::Running:
            return Text(anomaly::MessageId::OperationInProgress);
        }
        return Text(anomaly::MessageId::OperationInProgress);
    }

    [[nodiscard]] std::string OperationDisplayLabel(
        const anomaly::PlatformUiOperationResult& operation) const {
        if (operation.state == anomaly::PlatformUiOperationState::Idle ||
            operation.state == anomaly::PlatformUiOperationState::Submitted ||
            operation.state == anomaly::PlatformUiOperationState::Running) {
            return MutationLabel(operation.mutation);
        }
        return std::string(MutationActionLabel(operation.mutation)) + " - " +
            OperationStateLabel(operation.state);
    }

    [[nodiscard]] static ImVec4 OperationStateColor(
        const anomaly::PlatformUiOperationState state) noexcept {
        switch (state) {
        case anomaly::PlatformUiOperationState::Succeeded: return SuccessColor();
        case anomaly::PlatformUiOperationState::Failed: return ErrorColor();
        case anomaly::PlatformUiOperationState::PartiallyFailed: return WarningColor();
        case anomaly::PlatformUiOperationState::Cancelled:
            return ThemeColor(anomaly::PlatformUiTheme().text_muted);
        case anomaly::PlatformUiOperationState::Idle:
        case anomaly::PlatformUiOperationState::Submitted:
        case anomaly::PlatformUiOperationState::Running:
            return InfoColor();
        }
        return InfoColor();
    }

    [[nodiscard]] LayoutMode ComputeLayoutMode() const noexcept {
        const ImVec2 size = ImGui::GetWindowSize();
        if (size.x >= Scaled(980.0f) && size.y >= Scaled(600.0f)) {
            return LayoutMode::Wide;
        }
        if (size.x >= Scaled(720.0f) && size.y >= Scaled(480.0f)) {
            return LayoutMode::Standard;
        }
        return LayoutMode::Compact;
    }

    void UpdateLayout() noexcept {
        const LayoutMode next = ComputeLayoutMode();
        if (next != LayoutMode::Compact) {
            compact_plugin_detail_ = false;
            compact_plugin_detail_pending_id_.clear();
        }
        layout_mode_ = next;
    }

    [[nodiscard]] bool IsCompact() const noexcept { return layout_mode_ == LayoutMode::Compact; }

    [[nodiscard]] bool ManagementShellGloballyCollapsed() const noexcept {
        return anomaly::HostUiMenusCollapsed() && !management_shell_locked_;
    }

    [[nodiscard]] bool ManagementShellCollapsed() const noexcept {
        return management_shell_collapsed_ || ManagementShellGloballyCollapsed();
    }

    // Reads the store, not the cached draft: it answers while the shell is closed.
    [[nodiscard]] bool NoticeGateClosed() const {
        if (notice_accepted_) return false;
        const anomaly::PlatformSettingsSnapshot published = diagnostics_.settings_snapshot
            ? diagnostics_.settings_snapshot() : settings_snapshot_;
        return published.ready &&
            published.values.interface_notice_accepted_version <
                anomaly::kPlatformNoticeVersion;
    }

    void CloseManagementShell() {
        if (plugins_.UiResources().CloseWindow(management_window_scope_, management_window_)) {
            anomaly::SetHostUiMenusCollapsed(true);
        }
    }

    void AcceptNotice() {
        notice_accepted_ = true;
        notice_accept_pending_ = anomaly::kPlatformNoticeVersion;
        status_ = Text(anomaly::MessageId::NoticeWelcome);
        status_failure_ = false;
    }

    // The floating tab bar at the bottom of the shell. Items are equal width
    // and laid out inside the bar with a fixed inset; the selection lens and
    // the bar share one centre of curvature, so their corners stay concentric.
    static constexpr float kTabBarItemHeight = 54.0f;
    static constexpr float kTabBarInset = 5.0f;
    static constexpr float kTabBarBottomMargin = 22.0f;
    static constexpr float kTabBarItemPadding = 20.0f;
    static constexpr float kTabBarRounding = 0.36f;

    [[nodiscard]] float PluginListWidth(const float available) const noexcept {
        const float default_width = Scaled(layout_mode_ == LayoutMode::Wide ? 360.0f : 320.0f);
        const float requested = plugin_list_width_ > 0.0f
            ? Scaled(plugin_list_width_) : default_width;
        const float minimum = Scaled(layout_mode_ == LayoutMode::Wide ? 300.0f : 280.0f);
        const float maximum = Scaled(layout_mode_ == LayoutMode::Wide ? 440.0f : 380.0f);
        return std::clamp(requested, minimum,
            std::min(maximum, std::max(minimum, available - Scaled(360.0f))));
    }

    void DrawTooltip(const char* text) const {
        if (text == nullptr || *text == '\0' ||
            !ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            return;
        }
        ImGui::SetTooltip("%s", text);
    }

    static void DrawGlass(ImDrawList* const list, const ImVec2 min, const ImVec2 max,
        const anomaly::glass::Variant variant, const float rounding,
        const bool shadow = true, const bool clip = true) noexcept {
        anomaly::glass::SurfaceOptions options;
        options.variant = variant;
        options.rounding = Scaled(rounding);
        options.scale = PlatformUiScale();
        options.shadow = shadow;
        options.clip = clip;
        anomaly::glass::DrawSurface(list, min, max, options);
    }

    static ImVec4 InkColor(const float alpha) noexcept {
        return ThemeColorWithAlpha(anomaly::PlatformUiTheme().text, alpha);
    }

    // The accent darkened toward the text colour until it reads as ink on the
    // light glass; the raw accent of light palettes is too pale for a label.
    static ImVec4 AccentInk() noexcept {
        const auto& theme = anomaly::PlatformUiTheme();
        const float mix = anomaly::glass::DarkAppearance() ? 0.0f : 0.45f;
        return ImVec4(theme.accent.red + (theme.text.red - theme.accent.red) * mix,
            theme.accent.green + (theme.text.green - theme.accent.green) * mix,
            theme.accent.blue + (theme.text.blue - theme.accent.blue) * mix, 1.0f);
    }

    static constexpr ImVec4 kClear{0.0f, 0.0f, 0.0f, 0.0f};

    // The first-run card floats on the game frame instead of the themed shell and
    // carries its own light pane (see DrawFirstRunNoticePopup), so it names its
    // inks here: near-black body type, a golden yellow for a caution callout with
    // the bright yellow rule that marks it, and blue links. A caution is set in
    // the deeper gold rather than in the pure yellow of its rule, which would
    // have almost no contrast on a pale face. The pane tint is the cream the
    // plugin windows over the game already wear, so the card and those windows
    // read as the same material.
    static constexpr ImVec4 kNoticePaneTint{1.000f, 0.989f, 0.954f, 1.0f};
    static constexpr ImVec4 kNoticeInk{0.106f, 0.110f, 0.122f, 1.0f};
    static constexpr ImVec4 kNoticeMutedInk{0.361f, 0.373f, 0.400f, 1.0f};
    static constexpr ImVec4 kNoticeCautionInk{0.620f, 0.412f, 0.020f, 1.0f};
    static constexpr ImVec4 kNoticeCautionMark{0.949f, 0.718f, 0.020f, 1.0f};
    static constexpr ImVec4 kNoticeLinkInk{0.078f, 0.404f, 0.784f, 1.0f};
    static constexpr ImVec4 kNoticeDangerInk{0.702f, 0.149f, 0.118f, 1.0f};

    // Buttons are continuous rounded rectangles whose radius follows their
    // height, the proportion Apple's controls use.
    static float CapsuleRounding(const ImVec2 size) noexcept {
        return (size.y > 0.0f ? size.y : ImGui::GetFrameHeight()) * kTabBarRounding;
    }

    // Vertical padding that makes a text field or combo 36 px tall, the height
    // of the segmented controls it sits beside.
    static float FieldPaddingY() noexcept {
        return std::max(0.0f, std::round((Scaled(36.0f) - ImGui::GetFontSize()) * 0.5f));
    }

    // Where the leading glyph of the text field just submitted is drawn.
    static ImVec2 FieldGlyphPosition() noexcept {
        return Offset(ImGui::GetItemRectMin(), Scaled(11.0f),
            (ImGui::GetItemRectSize().y - ImGui::GetTextLineHeight()) * 0.5f + Scaled(1.0f));
    }

    // How much of the route's bottom edge the floating tab bar covers, with a
    // small gap: content that must stay reachable ends above this.
    [[nodiscard]] static float FloatingBarClearance() noexcept {
        return Scaled(kTabBarItemHeight + kTabBarInset * 2.0f + 8.0f);
    }

    // A selectable whose highlight is a rounded, animated capsule drawn under
    // its label instead of ImGui's square header fill.
    // A selectable with no fill at all: hover and selection only change the
    // ink of its label. Callers lay a glass lens over the selected one.
    bool CapsuleSelectable(const char* label, const bool selected, const ImVec2 size) const {
        const auto& theme = anomaly::PlatformUiTheme();
        const ImVec2 cursor = ImGui::GetCursorScreenPos();
        const ImVec2 resolved = ImGui::CalcItemSize(size,
            ImGui::GetContentRegionAvail().x, ImGui::GetTextLineHeight());
        const bool pointer_over = ImGui::IsWindowHovered() &&
            ImGui::IsMouseHoveringRect(cursor, Offset(cursor, resolved.x, resolved.y));
        ImGui::PushStyleColor(ImGuiCol_Header, kClear);
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, kClear);
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, kClear);
        ImGui::PushStyleColor(ImGuiCol_Text, selected ? AccentInk()
            : pointer_over ? ThemeColor(theme.text) : InkColor(0.62f));
        const bool clicked = ImGui::Selectable(label, selected, 0, size);
        ImGui::PopStyleColor(4);
        return clicked;
    }

    // A vertical list of choices on a content card. Labels change ink on hover
    // and selection, and a glass lens slides under the selected row.
    template <typename Label>
    bool DrawLensRail(const char* id, const std::size_t count, std::size_t& selected,
        Label&& label, const float row_height) const {
        ImDrawList* const list = ImGui::GetWindowDrawList();
        list->ChannelsSplit(2);
        list->ChannelsSetCurrent(1);
        ImRect selected_rect;
        bool changed = false;
        ImGui::PushID(id);
        ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0.08f, 0.5f));
        for (std::size_t index = 0; index < count; ++index) {
            ImGui::PushID(static_cast<int>(index));
            if (CapsuleSelectable(label(index).c_str(), index == selected,
                    FillAvailableSize(row_height))) {
                changed = changed || selected != index;
                selected = index;
            }
            if (index == selected) {
                selected_rect = ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
            }
            ImGui::PopID();
        }
        ImGui::PopStyleVar();
        list->ChannelsSetCurrent(0);
        if (selected_rect.GetWidth() > 0.0f) {
            const ImRect thumb = anomaly::glass::AnimateThumb(
                ImGui::GetID("##rail-thumb"), selected_rect, ImGui::GetWindowPos());
            anomaly::glass::DrawThumb(list, thumb.Min, thumb.Max,
                thumb.GetHeight() * kTabBarRounding, PlatformUiScale(), true);
        }
        list->ChannelsMerge();
        ImGui::PopID();
        return changed;
    }

    [[nodiscard]] bool PrimaryButton(const char* label, ImVec2 size = {}) const {
        const auto& theme = anomaly::PlatformUiTheme();
        ImGui::PushStyleColor(ImGuiCol_Button, AccentColor());
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, AccentColor());
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ThemeColor(theme.accent_active));
        ImGui::PushStyleColor(ImGuiCol_Text, ThemeColor(theme.inverse_text));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, CapsuleRounding(size));
        const bool pressed = ImGui::Button(label, size);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(4);
        return pressed;
    }

    [[nodiscard]] bool DestructiveButton(const char* label, ImVec2 size = {}) const {
        const auto& theme = anomaly::PlatformUiTheme();
        ImGui::PushStyleColor(ImGuiCol_Button, ThemeColorWithAlpha(theme.danger, 0.86f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ThemeColorWithAlpha(theme.danger, 0.86f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ThemeColorWithAlpha(theme.danger, 0.70f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, CapsuleRounding(size));
        const bool pressed = ImGui::Button(label, size);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(4);
        return pressed;
    }

    [[nodiscard]] bool IconButton(const char* label, const char* tooltip) const {
        const bool pressed = ImGui::Button(label, Scaled(30.0f, 30.0f));
        DrawTooltip(tooltip);
        return pressed;
    }

    // Icon glyphs are baked with a forced advance so they line up inside text,
    // which leaves a plain button label off-centre. Centre the glyph ink box
    // itself inside `min`..`max` instead.
    static void DrawGlyphCentred(const ShellGlyph glyph, const ImVec2 min, const ImVec2 max,
        const ImU32 color, const float size = 0.0f) {
        ImFont* const font = ImGui::GetFont();
        if (font == nullptr) return;
        const ImFontGlyph* const metrics = font->FindGlyph(static_cast<ImWchar>(
            ShellGlyphCodepoints()[static_cast<std::size_t>(glyph)]));
        const float glyph_size = size > 0.0f ? size : ImGui::GetFontSize();
        if (metrics == nullptr || font->FontSize <= 0.0f || glyph_size <= 0.0f) return;
        const float scale = glyph_size / font->FontSize;
        const float ink_width = (metrics->X1 - metrics->X0) * scale;
        const float ink_height = (metrics->Y1 - metrics->Y0) * scale;
        ImGui::GetWindowDrawList()->AddText(font, glyph_size,
            ImVec2(min.x + (max.x - min.x - ink_width) * 0.5f - metrics->X0 * scale,
                min.y + (max.y - min.y - ink_height) * 0.5f - metrics->Y0 * scale),
            color, ShellGlyphText(glyph));
    }

    [[nodiscard]] bool DrawShellIconButton(const char* id, const ShellGlyph glyph,
        const char* tooltip, const bool enabled = true, const bool selected = false) const {
        const auto& theme = anomaly::PlatformUiTheme();
        ImGui::PushID(id);
        const ImVec2 cursor = ImGui::GetCursorScreenPos();
        const bool pointer_over = enabled && ImGui::IsWindowHovered() &&
            ImGui::IsMouseHoveringRect(cursor, Offset(cursor, Scaled(30.0f), Scaled(30.0f)));
        const ImVec4 fill = selected ? ThemeColorWithAlpha(theme.accent, 0.24f) : kClear;
        ImVec4 text_color = selected || pointer_over
            ? ThemeColor(theme.text) : ThemeColor(theme.text_muted);
        if (!enabled) text_color.w *= ImGui::GetStyle().DisabledAlpha;
        ImGui::PushStyleColor(ImGuiCol_Button, fill);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, fill);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, fill);
        ImGui::PushStyleColor(ImGuiCol_Text, kClear);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, Scaled(10.0f));
        ImGui::BeginDisabled(!enabled);
        const bool pressed = ImGui::Button("##icon", Scaled(30.0f, 30.0f));
        ImGui::EndDisabled();
        const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
        const ImVec2 item_min = ImGui::GetItemRectMin();
        const ImVec2 item_max = ImGui::GetItemRectMax();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(4);
        DrawGlyphCentred(glyph, item_min, item_max,
            ImGui::ColorConvertFloat4ToU32(text_color));
        ImGui::PopID();
        if (hovered && tooltip != nullptr) ImGui::SetTooltip("%s", tooltip);
        return pressed && enabled;
    }

    [[nodiscard]] bool DrawShellCommandButton(const char* id, const char* label,
        const ShellGlyph glyph, const bool primary = false, const bool enabled = true,
        const ImVec2 size = {}) const {
        const auto& theme = anomaly::PlatformUiTheme();
        const std::string text = std::string(ShellGlyphText(glyph)) + "  " + label;
        ImGui::PushID(id);
        ImGui::PushStyleColor(ImGuiCol_Button, primary ? AccentColor() : InkColor(0.085f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, primary ? AccentColor() : InkColor(0.085f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,
            primary ? ThemeColor(theme.accent_active) : InkColor(0.14f));
        ImGui::PushStyleColor(ImGuiCol_Text,
            primary ? ThemeColor(theme.inverse_text) : ThemeColor(theme.text));
        const ImVec2 button_size = size.x > 0.0f ? size : ImVec2(0.0f, Scaled(30.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, CapsuleRounding(button_size));
        ImGui::BeginDisabled(!enabled);
        const bool pressed = ImGui::Button(text.c_str(), button_size);
        ImGui::EndDisabled();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(4);
        ImGui::PopID();
        return pressed && enabled;
    }

    void BeginShellBodyChild(const char* id, const ImVec2 size = {},
        const bool bordered = false, const ImGuiWindowFlags window_flags = 0) const {
        const float padding = Scaled(IsCompact() ? 12.0f : 16.0f);
        if (bordered) {
            const ImVec2 origin = ImGui::GetCursorScreenPos();
            const ImVec2 available = ImGui::GetContentRegionAvail();
            const ImVec2 resolved = ImGui::CalcItemSize(size, available.x, available.y);
            DrawGlass(ImGui::GetWindowDrawList(), origin,
                Offset(origin, resolved.x, resolved.y), anomaly::glass::Variant::Material, 14.0f);
        }
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padding, padding));
        ImGui::BeginChild(id, size, ImGuiChildFlags_AlwaysUseWindowPadding,
            window_flags | (bordered ? ImGuiWindowFlags_NoBackground : 0));
    }

    void EndShellBodyChild() const {
        ImGui::EndChild();
        ImGui::PopStyleVar();
    }

    // A content-layer card: the frosted material is drawn on the parent under
    // the child's rectangle, and the child itself paints no background.
    void BeginCardChild(const char* id, const ImVec2 size, const float padding,
        const ImGuiWindowFlags window_flags = 0) const {
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 available = ImGui::GetContentRegionAvail();
        const ImVec2 resolved = ImGui::CalcItemSize(size, available.x, available.y);
        DrawGlass(ImGui::GetWindowDrawList(), origin,
            Offset(origin, resolved.x, resolved.y), anomaly::glass::Variant::Material, 14.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, Scaled(padding, padding));
        ImGui::BeginChild(id, resolved, ImGuiChildFlags_AlwaysUseWindowPadding,
            window_flags | ImGuiWindowFlags_NoBackground);
        ImGui::PopStyleVar();
    }

    void EndCardChild() const { ImGui::EndChild(); }

    enum class ShellHeaderControl { Collapse, Lock, Close };

    [[nodiscard]] bool DrawShellHeaderControl(const char* id, const ShellHeaderControl control,
        const bool active, const bool disabled, const char* tooltip) const {
        const ShellGlyph glyph = control == ShellHeaderControl::Collapse
            ? (active ? ShellGlyph::ChevronUp : ShellGlyph::ChevronDown)
            : control == ShellHeaderControl::Lock ? ShellGlyph::Pin : ShellGlyph::Close;
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
        const bool pressed = DrawShellIconButton(id, glyph, tooltip, !disabled, active);
        ImGui::PopStyleVar();
        return pressed;
    }

    [[nodiscard]] static std::string Ellipsize(std::string_view text, const float width) {
        if (text.empty() || ImGui::CalcTextSize(text.data(), text.data() + text.size()).x <= width) {
            return std::string(text);
        }
        constexpr std::string_view suffix{"..."};
        const float suffix_width =
            ImGui::CalcTextSize(suffix.data(), suffix.data() + suffix.size()).x;
        if (suffix_width > width) return {};
        const float target_width = width - suffix_width;
        std::size_t lo = 0;
        std::size_t hi = text.size();
        while (lo < hi) {
            std::size_t mid = lo + (hi - lo + 1) / 2;
            while (mid > lo && (static_cast<unsigned char>(text[mid]) & 0xc0U) == 0x80U) {
                --mid;
            }
            if (mid == lo) {
                mid = lo + 1;
                while (mid < hi && (static_cast<unsigned char>(text[mid]) & 0xc0U) == 0x80U) {
                    ++mid;
                }
            }
            if (ImGui::CalcTextSize(text.data(), text.data() + mid).x <= target_width) {
                lo = mid;
            } else {
                std::size_t prev = mid - 1;
                while (prev > lo && (static_cast<unsigned char>(text[prev]) & 0xc0U) == 0x80U) {
                    --prev;
                }
                hi = prev;
            }
        }
        std::string result;
        result.reserve(lo + suffix.size());
        result.append(text.data(), lo);
        result.append(suffix);
        while (lo > 0 &&
               ImGui::CalcTextSize(result.data(), result.data() + result.size()).x > width) {
            --lo;
            while (lo > 0 && (static_cast<unsigned char>(text[lo]) & 0xc0U) == 0x80U) {
                --lo;
            }
            result.assign(text.data(), lo);
            result.append(suffix);
        }
        return result;
    }

    // Draws the glossy top sheen of a plugin tile. AddRectFilledMultiColor cannot be used
    // here: that fill is an axis-aligned rectangle, so it squares off the rounded top
    // corners. The silhouette is emitted once as a convex fan with a per-vertex alpha
    // ramp instead: the corners follow the tile's own path, and the ramp is interpolated
    // by the rasterizer, so the fade is exactly the linear gradient the rectangle faked.
    static void DrawIconTopSheen(ImDrawList* const draw_list, const ImVec2 minimum,
        const ImVec2 maximum, const float rounding) {
        const float height = maximum.y - minimum.y;
        if (height <= 0.0f) return;
        draw_list->PathRect(minimum, maximum, rounding, ImDrawFlags_RoundCornersTop);
        const int point_count = draw_list->_Path.Size;
        if (point_count < 3) {
            draw_list->PathClear();
            return;
        }
        const ImVec2 white_uv = draw_list->_Data->TexUvWhitePixel;
        draw_list->PrimReserve((point_count - 2) * 3, point_count);
        const auto index_base = static_cast<ImDrawIdx>(draw_list->_VtxCurrentIdx);
        for (int i = 0; i < point_count; ++i) {
            const ImVec2 point = draw_list->_Path[i];
            const float fade = ImClamp(1.0f - (point.y - minimum.y) / height, 0.0f, 1.0f);
            draw_list->PrimWriteVtx(point, white_uv,
                IM_COL32(255, 255, 255, static_cast<int>(40.0f * fade + 0.5f)));
        }
        for (int i = 2; i < point_count; ++i) {
            draw_list->PrimWriteIdx(index_base);
            draw_list->PrimWriteIdx(static_cast<ImDrawIdx>(index_base + i - 1));
            draw_list->PrimWriteIdx(static_cast<ImDrawIdx>(index_base + i));
        }
        draw_list->PathClear();
    }

    // A soft vertical gradient inside a rounded silhouette. AddRectFilledMultiColor
    // would square the corners, so the shape is emitted as a convex fan with one
    // interpolated colour per vertex.
    static void DrawSoftSurface(ImDrawList* const list, const ImVec2 min, const ImVec2 max,
        const float rounding, const ImU32 top_color, const ImU32 bottom_color) {
        const float height = max.y - min.y;
        if (height <= 0.0f) return;
        list->PathRect(min, max, rounding, ImDrawFlags_RoundCornersAll);
        const int point_count = list->_Path.Size;
        if (point_count < 3) {
            list->PathClear();
            return;
        }
        const ImVec2 white_uv = list->_Data->TexUvWhitePixel;
        list->PrimReserve((point_count - 2) * 3, point_count);
        const auto index_base = static_cast<ImDrawIdx>(list->_VtxCurrentIdx);
        const ImVec4 top = ImGui::ColorConvertU32ToFloat4(top_color);
        const ImVec4 bottom = ImGui::ColorConvertU32ToFloat4(bottom_color);
        const float width = (std::max)(1.0f, max.x - min.x);
        for (int i = 0; i < point_count; ++i) {
            const ImVec2 point = list->_Path[i];
            const float t = ImClamp(((point.x - min.x) / width) * 0.42f +
                ((point.y - min.y) / height) * 0.58f, 0.0f, 1.0f);
            const ImVec4 color(top.x + (bottom.x - top.x) * t,
                top.y + (bottom.y - top.y) * t,
                top.z + (bottom.z - top.z) * t,
                top.w + (bottom.w - top.w) * t);
            list->PrimWriteVtx(point, white_uv, ImGui::ColorConvertFloat4ToU32(color));
        }
        for (int i = 2; i < point_count; ++i) {
            list->PrimWriteIdx(index_base);
            list->PrimWriteIdx(static_cast<ImDrawIdx>(index_base + i - 1));
            list->PrimWriteIdx(static_cast<ImDrawIdx>(index_base + i));
        }
        list->PathClear();
    }

    static void DrawGenericPluginIcon(const ImVec2 position, const float size) {
        const auto& theme = anomaly::PlatformUiTheme();
        ImDrawList* const draw_list = ImGui::GetWindowDrawList();
        const ImU32 border = ImGui::ColorConvertFloat4ToU32(
            ThemeColorWithAlpha(theme.icon_border, 0.55f));
        const ImU32 fill = ImGui::ColorConvertFloat4ToU32(ThemeColor(theme.icon_fill));
        // A continuous-corner tile in the proportion Apple uses for app icons.
        const float rounding = size * 0.26f;
        draw_list->AddRectFilled(position, Offset(position, size, size), fill, rounding);
        DrawIconTopSheen(draw_list, position, Offset(position, size, size * 0.5f), rounding);
        draw_list->AddRect(position, Offset(position, size, size), border, rounding);
        const ImVec2 glyph_size = ImGui::CalcTextSize(ShellGlyphText(ShellGlyph::Package));
        const ImU32 glyph_color = ImGui::ColorConvertFloat4ToU32(
            ThemeColorWithAlpha(theme.accent, anomaly::glass::DarkAppearance() ? 0.62f : 0.70f));
        draw_list->AddText(Offset(position, (size - glyph_size.x) * 0.5f,
            (size - glyph_size.y) * 0.5f - Scaled(1.0f)), glyph_color,
            ShellGlyphText(ShellGlyph::Package));
    }

    [[nodiscard]] float PluginStateBadgeWidth(
        const anomaly::PlatformUiPluginState state) const {
        const char* const glyph = ShellGlyphText(StateGlyph(state));
        const char* const label = DisplayPluginState(state);
        return ImGui::CalcTextSize(glyph).x + Scaled(5.0f) +
            ImGui::CalcTextSize(label).x + Scaled(14.0f);
    }

    [[nodiscard]] static float PluginStateBadgeHeight() noexcept {
        return Scaled(20.0f);
    }

    void DrawPluginStateBadge(const ImVec2 position,
        const anomaly::PlatformUiPluginState state) const {
        const char* const glyph = ShellGlyphText(StateGlyph(state));
        const char* const label = DisplayPluginState(state);
        const float glyph_width = ImGui::CalcTextSize(glyph).x;
        const float width = PluginStateBadgeWidth(state);
        const float height = PluginStateBadgeHeight();
        const ImVec4 color = PluginStateColor(state);
        ImDrawList* const draw_list = ImGui::GetWindowDrawList();
        draw_list->AddRectFilled(position, Offset(position, width, height),
            ImGui::ColorConvertFloat4ToU32(ImVec4(color.x, color.y, color.z, 0.17f)),
            height * 0.5f);
        draw_list->AddText(ScaledOffset(position, 7.0f, 4.0f),
            ImGui::ColorConvertFloat4ToU32(color), glyph);
        draw_list->AddText(Offset(
                position, Scaled(7.0f) + glyph_width + Scaled(5.0f), Scaled(3.0f)),
            ImGui::ColorConvertFloat4ToU32(color), label);
    }

    [[nodiscard]] const anomaly::PlatformUiOperationResult* PresentedOperation() const noexcept {
        for (auto it = model_.PendingOperations().rbegin(); it != model_.PendingOperations().rend(); ++it) {
            return &*it;
        }
        const auto& results = model_.Snapshot().operation_results;
        for (auto it = results.rbegin(); it != results.rend(); ++it) {
            if (it->state == anomaly::PlatformUiOperationState::PartiallyFailed ||
                it->state == anomaly::PlatformUiOperationState::Failed) {
                return &*it;
            }
        }
        return nullptr;
    }

    void HandleShellShortcuts() {
        const ImGuiIO& io = ImGui::GetIO();
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F) &&
            model_.State().route == Route::Plugins &&
            model_.State().plugin_tab == Tab::Installed) {
            focus_plugin_search_ = true;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Escape) && IsCompact() &&
            !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
            if (compact_plugin_detail_) compact_plugin_detail_ = false;
            else compact_plugin_detail_pending_id_.clear();
        }
    }

    void DrawManagementShell() {
        RedirectHiddenNteCompatibilityRoute();
        page_header_actions_ = nullptr;
        // The route is drawn first so the header can carry the route's actions
        // in the same row as the window controls.
        const ImVec2 top = ImGui::GetCursorPos();
        if (!ManagementShellCollapsed()) {
            ImGui::SetCursorPos(ImVec2(top.x, top.y + Scaled(kPlatformHeaderHeight)));
            DrawShellWorkspace();
        }
        ImGui::SetCursorPos(top);
        DrawShellHeader();
    }

    void DrawShellWorkspace() {
        const float workspace_height = ImGui::GetContentRegionAvail().y;
        ImGui::BeginChild("PlatformShellWorkspace", ImVec2(0.0f, workspace_height), false,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                ImGuiWindowFlags_NoBackground);
        ImGui::SetCursorPos(ImVec2(Scaled(14.0f), 0.0f));
        ImGui::BeginChild("PlatformShellRoute",
            ImVec2(-Scaled(14.0f), -Scaled(12.0f)), false,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                ImGuiWindowFlags_NoBackground);
        DrawShellRoute();
        ImGui::EndChild();
        DrawShellTabBar();
        DrawSettingsDraftBar();
        ImGui::EndChild();
    }

    // The route switcher: a floating Liquid Glass tab bar centred at the
    // bottom of the shell, with each route's icon above its label and a glass
    // lens sliding under the selected one.
    void DrawShellTabBar() {
        const auto& theme = anomaly::PlatformUiTheme();
        const auto& snapshot = model_.Snapshot();
        constexpr std::array<Route, 3> routes{
            Route::Plugins, Route::Diagnostics, Route::Settings};
        const float scale = PlatformUiScale();
        const float icon_scale = IsCompact() ? 1.40f : 1.55f;
        ImFont* const icon_font = ue5mem::PlatformUiFontForScale(scale * icon_scale);
        const float icon_size = Scaled(ue5mem::PlatformUiBaseFontSize() * icon_scale);
        ImFont* const label_font = ImGui::GetFont();
        const float label_size = ImGui::GetFontSize();
        float content_width = 0.0f;
        for (const Route route : routes) {
            content_width = std::max(content_width,
                label_font->CalcTextSizeA(label_size, FLT_MAX, 0.0f, RouteLabel(route)).x);
            content_width = std::max(content_width, icon_size);
        }
        const float item_width = content_width + Scaled(kTabBarItemPadding) * 2.0f;
        const float item_height = Scaled(kTabBarItemHeight);
        const float inset = Scaled(kTabBarInset);
        const float item_rounding = item_height * kTabBarRounding;
        const float bar_width = item_width * static_cast<float>(routes.size()) + inset * 2.0f;
        const float bar_height = item_height + inset * 2.0f;
        const ImVec2 window_position = ImGui::GetWindowPos();
        const ImVec2 window_size = ImGui::GetWindowSize();
        const ImVec2 bar_min(
            std::round(window_position.x + (window_size.x - bar_width) * 0.5f),
            std::round(window_position.y + window_size.y - Scaled(kTabBarBottomMargin) -
                bar_height));
        const ImVec2 bar_max = Offset(bar_min, bar_width, bar_height);
        tab_bar_rect_ = ImRect(bar_min, bar_max);
        // The bar is a child window of its own, submitted after the route, so it
        // floats over the page and takes the pointer before the page does.
        ImGui::SetCursorScreenPos(bar_min);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::BeginChild("PlatformShellTabBar", ImVec2(bar_width, bar_height), false,
            ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar();
        ImDrawList* const list = ImGui::GetWindowDrawList();

        // The bar floats over the wallpaper and the stickers, so it is captured
        // fresh: everything the route drew is part of what it refracts.
        anomaly::glass::CaptureBackdrop(list);
        anomaly::glass::SurfaceOptions bar;
        bar.variant = anomaly::glass::Variant::Regular;
        bar.rounding = item_rounding + inset;
        bar.scale = scale;
        bar.shadow = false;
        bar.tint_strength = anomaly::glass::DarkAppearance() ? 0.30f : 0.16f;
        anomaly::glass::DrawSurface(list, bar_min, bar_max, bar);

        std::size_t selected_index = 0;
        for (std::size_t index = 0; index < routes.size(); ++index) {
            if (model_.State().route == routes[index]) selected_index = index;
        }
        {
            const ImVec2 item_min = Offset(bar_min,
                inset + item_width * static_cast<float>(selected_index), inset);
            const ImRect target(item_min, Offset(item_min, item_width, item_height));
            ImRect thumb = anomaly::glass::AnimateThumb(
                ImGui::GetID("##tab-bar-thumb"), target, bar_min);
            const float press = anomaly::glass::Animate(
                ImGui::GetID("##tab-bar-press"), tab_bar_held_ ? 1.0f : 0.0f, 20.0f);
            const float grow = press * Scaled(2.5f);
            thumb.Expand(ImVec2(grow * 1.4f, grow));
            anomaly::glass::DrawThumb(list, thumb.Min, thumb.Max, item_rounding + grow,
                scale, false);
        }

        constexpr std::array<const char*, 3> kTabIds{
            "##tab-plugins", "##tab-diagnostics", "##tab-settings"};
        bool held = false;
        for (std::size_t index = 0; index < routes.size(); ++index) {
            const Route route = routes[index];
            const bool selected = index == selected_index;
            const ImVec2 item_min = Offset(bar_min,
                inset + item_width * static_cast<float>(index), inset);
            ImGui::SetCursorScreenPos(item_min);
            const bool clicked = ImGui::InvisibleButton(
                kTabIds[index], ImVec2(item_width, item_height));
            const bool hovered = ImGui::IsItemHovered();
            held = held || ImGui::IsItemActive();
            // Hover only changes the ink of the icon and the label.
            const ImU32 ink = ImGui::GetColorU32(
                selected ? AccentInk() : hovered ? ThemeColor(theme.text) : InkColor(0.62f));
            const char* const glyph = ShellGlyphText(RouteGlyph(route));
            const ImVec2 glyph_center =
                anomaly::glass::GlyphInkCenter(icon_font, icon_size, glyph);
            const float center_x = item_min.x + item_width * 0.5f;
            const ImVec2 icon_center(center_x, item_min.y + item_height * 0.36f);
            list->AddText(icon_font, icon_size,
                ImVec2(std::round(icon_center.x - glyph_center.x),
                    std::round(icon_center.y - glyph_center.y)),
                ink, glyph);
            const char* const label = RouteLabel(route);
            const ImVec2 label_extent =
                label_font->CalcTextSizeA(label_size, FLT_MAX, 0.0f, label);
            list->AddText(label_font, label_size,
                ImVec2(std::round(center_x - label_extent.x * 0.5f),
                    std::round(item_min.y + item_height * 0.77f - label_extent.y * 0.5f)),
                ink, label);

            std::string badge;
            bool dot = false;
            if (route == Route::Plugins && snapshot.runtime_summary.issues != 0) {
                badge = std::to_string(snapshot.runtime_summary.issues);
            } else if (route == Route::Settings && SettingsDirty()) {
                dot = true;
            }
            if (!badge.empty() || dot) {
                const ImVec2 badge_center(icon_center.x + icon_size * 0.52f,
                    icon_center.y - icon_size * 0.40f);
                const float badge_radius = Scaled(dot ? 4.0f : 8.0f);
                list->AddCircleFilled(badge_center, badge_radius,
                    ImGui::GetColorU32(dot ? WarningColor() : ErrorColor()));
                if (!badge.empty()) {
                    const float badge_text = ImGui::GetFontSize() * 0.80f;
                    const ImVec2 extent = label_font->CalcTextSizeA(
                        badge_text, FLT_MAX, 0.0f, badge.c_str());
                    list->AddText(label_font, badge_text,
                        ImVec2(badge_center.x - extent.x * 0.5f, badge_center.y - extent.y * 0.5f),
                        IM_COL32(255, 255, 255, 255), badge.c_str());
                }
            }
            if (clicked) Navigate(route);
        }
        tab_bar_held_ = held;
        ImGui::EndChild();
    }

    void DrawShellWindowControls() {
        const bool locked = management_shell_locked_;
        const bool collapsed = ManagementShellCollapsed();
        const char* const collapse_tooltip = locked
            ? Text(anomaly::MessageId::ShellCollapseLocked)
            : Text(collapsed ? anomaly::MessageId::ShellExpand
                             : anomaly::MessageId::ShellCollapse);
        if (DrawShellHeaderControl("##shell-collapse", ShellHeaderControl::Collapse,
                collapsed, locked, collapse_tooltip)) {
            management_shell_collapsed_ = !management_shell_collapsed_;
        }
        ImGui::SameLine(0.0f, Scaled(4.0f));
        const char* const lock_tooltip = locked
            ? Text(anomaly::MessageId::ShellUnlock)
            : Text(anomaly::MessageId::ShellLock);
        if (DrawShellHeaderControl("##shell-lock", ShellHeaderControl::Lock, locked,
                false, lock_tooltip)) {
            management_shell_locked_ = !locked;
            anomaly::SetHostUiCurrentWindowLocked(management_shell_locked_);
            if (!locked) management_shell_collapsed_ = false;
        }
        ImGui::SameLine(0.0f, Scaled(4.0f));
        if (DrawShellHeaderControl("##shell-close", ShellHeaderControl::Close,
                false, false, Text(anomaly::MessageId::ShellClose))) {
            CloseManagementShell();
        }
    }

    // The shell is a NoMove window, so ImGui never drags it on its own; the two
    // drag strips below apply the pointer delta themselves.
    static void DragShellWindow(ImGuiWindow* const root) {
        if (root == nullptr || !ImGui::GetIO().MouseDown[0]) return;
        const ImGuiIO& io = ImGui::GetIO();
        root->Pos.x += io.MouseDelta.x;
        root->Pos.y += io.MouseDelta.y;
        const ImGuiViewport* const viewport = ImGui::GetMainViewport();
        const ImVec2 viewport_min = viewport->Pos;
        const ImVec2 viewport_max = ImVec2(
            viewport->Pos.x + viewport->Size.x, viewport->Pos.y + viewport->Size.y);
        root->Pos.x = (std::clamp)(root->Pos.x,
            viewport_min.x - root->Size.x + Scaled(140.0f),
            viewport_max.x - Scaled(140.0f));
        root->Pos.y = (std::clamp)(root->Pos.y,
            viewport_min.y, viewport_max.y - Scaled(60.0f));
    }

    void DrawShellDragRegion(const ImVec2 origin, const ImVec2 size) const {
        ImGuiWindow* const header = ImGui::GetCurrentWindow();
        if (header == nullptr) return;
        ImGuiWindow* const root = header->RootWindow == nullptr ? header : header->RootWindow;
        const float drag_width = ManagementShellGloballyCollapsed()
            ? size.x : (std::max)(0.0f,
                size.x - Scaled(kPlatformHeaderActionColumnWidth));
        if (drag_width <= 0.0f) return;
        const ImRect bounds(origin,
            Offset(origin, drag_width, Scaled(kPlatformHeaderHeight)));
        bool hovered{};
        bool held{};
        const ImGuiID id = header->GetID("##platform-shell-drag");
        ImGui::KeepAliveID(id);
        ImGui::ButtonBehavior(bounds, id, &hovered, &held,
            ImGuiButtonFlags_NoNavFocus | ImGuiButtonFlags_PressedOnClick);
        if (held) DragShellWindow(root);
    }

    void DrawShellHeader() {
        const auto& theme = anomaly::PlatformUiTheme();
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ThemeColor(theme.header_background));
        ImGui::BeginChild("PlatformGlobalHeader",
            ImVec2(0.0f, Scaled(kPlatformHeaderHeight)), false,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        const ImVec2 origin = ImGui::GetWindowPos();
        const ImVec2 size = ImGui::GetWindowSize();
        ImDrawList* const list = ImGui::GetWindowDrawList();
        ImGui::SetCursorScreenPos(ScaledOffset(origin, 16.0f, 11.0f));
        const float logo_size = Scaled(kPlatformHeaderLogoSize);
        const bool logo_drawn = (logo_texture_ && plugins_.DrawUiTexture(
            management_window_scope_, logo_texture_, logo_size,
            logo_size, 0xffffffffU)) ||
            DrawStandaloneHeaderLogo(logo_size, logo_size);
        if (!logo_drawn) ImGui::Dummy(ImVec2(logo_size, logo_size));
        const bool strip = ManagementShellCollapsed();
        {
            // A fixed product title, drawn from a bake of its own size.
            const float title_scale = 1.45f;
            ImFont* const title_font =
                ue5mem::PlatformUiFontForScale(PlatformUiScale() * title_scale);
            const float title_size = Scaled(ue5mem::PlatformUiBaseFontSize() * title_scale);
            list->AddText(title_font, title_size,
                ImVec2(std::round(origin.x + Scaled(56.0f)),
                    std::round(origin.y + (size.y - title_size) * 0.5f)),
                ImGui::ColorConvertFloat4ToU32(ThemeColor(theme.text)),
                Text(anomaly::MessageId::ApplicationTitle));
        }
        // Page actions go in before the drag region so they own the pointer.
        if (!strip && page_header_actions_) {
            const ImVec2 area_origin = Offset(origin, Scaled(40.0f), Scaled(1.0f));
            const ImVec2 area_size(std::max(0.0f, size.x - Scaled(40.0f) -
                    Scaled(kPlatformHeaderActionColumnWidth) - Scaled(6.0f)),
                Scaled(kPlatformHeaderHeight));
            page_header_actions_(area_origin, area_size);
        }
        DrawShellDragRegion(origin, size);
        if (!ManagementShellGloballyCollapsed()) {
            const ImVec2 controls = Offset(
                origin, size.x - Scaled(kPlatformHeaderActionColumnWidth), Scaled(11.0f));
            DrawGlass(list, Offset(controls, -Scaled(4.0f), -Scaled(4.0f)),
                Offset(controls, Scaled(102.0f), Scaled(34.0f)),
                anomaly::glass::Variant::Regular, 12.0f);
            ImGui::SetCursorScreenPos(controls);
            DrawShellWindowControls();
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
    }

    // Publishes the route's header actions; the global header draws them
    // after the route. `actions` receives the origin and size of the header
    // area left of the window controls. The title is fixed to the product
    // name, so the route's own title is not shown.
    template <typename DrawActions>
    void DrawShellPageHeader(
        const char*, const std::string_view, DrawActions&& actions, const float = 0.0f) {
        page_header_actions_ = std::forward<DrawActions>(actions);
    }

    void DrawShellProviderUnavailable(const char* subject, const char* reason) {
        BeginShellBodyChild("PlatformProviderUnavailable");
        ImGui::SetCursorPosY(std::max(24.0f, ImGui::GetContentRegionAvail().y * 0.18f));
        const std::array<std::string_view, 1> arguments{subject};
        const std::string unavailable =
            Format(anomaly::MessageId::PluginsProviderUnavailable, arguments);
        ImGui::TextColored(WarningColor(), "!  %s", unavailable.c_str());
        ImGui::PushTextWrapPos(std::min(620.0f, ImGui::GetContentRegionAvail().x));
        ImGui::TextDisabled("%s", reason);
        ImGui::PopTextWrapPos();
        const std::string open_diagnostics = StableLabel(
            anomaly::MessageId::PluginsOpenDiagnostics, "provider-open-diagnostics");
        if (ImGui::Button(open_diagnostics.c_str())) {
            Navigate(Route::Diagnostics);
            model_.State().diagnostics_tab = DiagnosticTab::Overview;
        }
        EndShellBodyChild();
    }

    [[nodiscard]] const anomaly::RepositoryPluginView* RepositoryPlugin(
        std::string_view plugin_id) const noexcept {
        const auto& plugins = model_.Snapshot().repository.plugins;
        const auto found = std::ranges::find_if(plugins, [&](const auto& plugin) {
            return plugin.entry.internal_name == plugin_id;
        });
        return found == plugins.end() ? nullptr : &*found;
    }

    [[nodiscard]] const anomaly::RepositoryOperationView* RepositoryOperation(
        std::string_view plugin_id) const noexcept {
        const auto& operations = model_.Snapshot().repository.operations;
        const auto found = std::find_if(operations.rbegin(), operations.rend(),
            [&](const auto& operation) { return operation.plugin_id == plugin_id; });
        return found == operations.rend() ? nullptr : &*found;
    }

    void SubmitRepositoryInstall(const anomaly::RepositoryPluginView& plugin) {
        if (!diagnostics_.repository_install) {
            status_ = Text(anomaly::MessageId::RepositoryInstallProviderUnavailable);
            status_failure_ = true;
            return;
        }
        const auto submission = diagnostics_.repository_install(
            plugin.entry.internal_name, plugin.entry.version);
        if (submission.accepted) {
            status_ = Text(anomaly::MessageId::RepositoryDownloadQueued);
            status_failure_ = false;
        } else {
            const std::array<std::string_view, 1> arguments{submission.message};
            status_ = Format(anomaly::MessageId::RepositoryInstallFailed, arguments);
            status_failure_ = true;
        }
    }

    void RequestRepositoryUninstall(std::string_view plugin_id, std::string_view display_name) {
        const auto* operation = RepositoryOperation(plugin_id);
        if (operation != nullptr &&
            operation->state != anomaly::RepositoryOperationState::Succeeded &&
            operation->state != anomaly::RepositoryOperationState::Failed &&
            operation->state != anomaly::RepositoryOperationState::Cancelled) {
            status_ = Text(anomaly::MessageId::OperationInProgress);
            status_failure_ = false;
            return;
        }
        repository_uninstall_plugin_id_ = plugin_id;
        repository_uninstall_plugin_name_ = display_name.empty() ? plugin_id : display_name;
        repository_uninstall_popup_requested_ = true;
    }

    void SubmitRepositoryUninstall() {
        const std::string plugin_id = std::exchange(repository_uninstall_plugin_id_, {});
        repository_uninstall_plugin_name_.clear();
        if (!diagnostics_.repository_uninstall) {
            status_ = Text(anomaly::MessageId::RepositoryUninstallProviderUnavailable);
            status_failure_ = true;
            return;
        }
        const auto submission = diagnostics_.repository_uninstall(plugin_id);
        if (submission.accepted) {
            status_ = Text(anomaly::MessageId::RepositoryUninstallQueued);
            status_failure_ = false;
        } else {
            const std::array<std::string_view, 1> arguments{submission.message};
            status_ = Format(anomaly::MessageId::RepositoryUninstallFailed, arguments);
            status_failure_ = true;
        }
    }

    void DrawRepositoryWorkspace(bool updates_only) {
        auto& state = model_.State();
        SetAvailableItemWidth(0.0f, 360.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Scaled(30.0f), FieldPaddingY()));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, Scaled(10.0f));
        if (ImGui::InputTextWithHint("##RepositorySearch",
                Text(anomaly::MessageId::PluginsSearchRepositoryHint), search_.data(),
                search_.size())) {
            state.search = search_.data();
        }
        ImGui::PopStyleVar(2);
        ImGui::GetWindowDrawList()->AddText(
            FieldGlyphPosition(),
            ImGui::GetColorU32(ThemeColor(anomaly::PlatformUiTheme().text_muted)),
            ShellGlyphText(ShellGlyph::Search));
        {
            const float field_height = ImGui::GetItemRectSize().y;
            ImGui::SameLine(0.0f, Scaled(12.0f));
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() +
                (field_height - ImGui::GetTextLineHeight()) * 0.5f);
            const auto& repository = model_.Snapshot().repository;
            ImGui::TextDisabled("%s", repository.BrowseAvailable()
                ? DisplayRepositoryState(repository.state) : repository.reason.c_str());
        }
        ImGui::Dummy(Scaled(0.0f, 4.0f));

        std::size_t visible{};
        for (const auto& plugin : model_.Snapshot().repository.plugins) {
            if (!state.search.empty() &&
                plugin.entry.internal_name.find(state.search) == std::string::npos &&
                plugin.entry.name.find(state.search) == std::string::npos) {
                continue;
            }
            const auto* installed = model_.Snapshot().FindPlugin(plugin.entry.internal_name);
            const auto* operation = RepositoryOperation(plugin.entry.internal_name);
            const auto install_state = anomaly::ResolveRepositoryPluginInstallState(
                installed, plugin);
            if (updates_only && !install_state.update_available) continue;
            if (updates_only && installed != nullptr && settings_snapshot_.ready &&
                !settings_snapshot_.values.updates_include_disabled && installed->IsDisabled()) {
                continue;
            }
            ++visible;

            ImGui::PushID(plugin.entry.internal_name.c_str());
            const bool pending = operation != nullptr &&
                operation->state != anomaly::RepositoryOperationState::Succeeded &&
                operation->state != anomaly::RepositoryOperationState::Failed &&
                operation->state != anomaly::RepositoryOperationState::Cancelled;
            const bool current = install_state.installed && !install_state.update_available;
            const bool enabled = !pending && (current || plugin.compatible);
            const char* label = pending ? DisplayRepositoryOperationState(operation->state)
                : current ? Text(anomaly::MessageId::CommonUninstall)
                : install_state.update_available ? Text(anomaly::MessageId::CommonUpdate)
                         : Text(anomaly::MessageId::CommonInstall);
            const float button_width = Scaled(96.0f);
            const float icon_size = Scaled(40.0f);
            if (visible > 1) {
                const ImVec2 line = ImGui::GetCursorScreenPos();
                ImGui::GetWindowDrawList()->AddLine(
                    Offset(line, icon_size + Scaled(12.0f), -Scaled(4.0f)),
                    Offset(line, ImGui::GetContentRegionAvail().x, -Scaled(4.0f)),
                    ImGui::GetColorU32(InkColor(0.07f)));
            }
            if (ImGui::BeginTable("RepositoryRow", 3,
                    ImGuiTableFlags_SizingStretchProp, ImVec2(0.0f, 0.0f))) {
                ImGui::TableSetupColumn("##icon", ImGuiTableColumnFlags_WidthFixed,
                    icon_size + Scaled(4.0f));
                ImGui::TableSetupColumn(
                    Text(anomaly::MessageId::CommonPlugin), ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn(
                    Text(anomaly::MessageId::CommonAction),
                    ImGuiTableColumnFlags_WidthFixed, button_width);
                ImGui::TableNextRow(ImGuiTableRowFlags_None, Scaled(56.0f));
                ImGui::TableSetColumnIndex(0);
                const ImVec2 icon_position = Offset(ImGui::GetCursorScreenPos(), 0.0f, Scaled(4.0f));
                DrawGenericPluginIcon(icon_position, icon_size);
                ImGui::Dummy(ImVec2(icon_size, icon_size + Scaled(4.0f)));
                ImGui::TableSetColumnIndex(1);
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + Scaled(4.0f));
                ImGui::TextUnformatted(plugin.entry.name.empty()
                    ? plugin.entry.internal_name.c_str()
                    : plugin.entry.name.c_str());
                const std::array<std::string_view, 3> metadata_arguments{
                    plugin.entry.version, plugin.entry.author, plugin.entry.punchline};
                ImGui::TextDisabled("%s", Format(
                    anomaly::MessageId::RepositoryVersionMetadata,
                    metadata_arguments).c_str());
                if (!plugin.compatible) {
                    ImGui::TextColored(WarningColor(), "%s", plugin.compatibility_reason.c_str());
                }
                if (operation != nullptr &&
                    (operation->state == anomaly::RepositoryOperationState::Failed ||
                     operation->state == anomaly::RepositoryOperationState::Succeeded)) {
                    ImGui::TextDisabled("%s", operation->message.c_str());
                }
                ImGui::TableSetColumnIndex(2);
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + Scaled(12.0f));
                const ShellGlyph glyph = current ? ShellGlyph::Close
                    : install_state.update_available ? ShellGlyph::Refresh : ShellGlyph::Play;
                if (DrawShellCommandButton("repository-action", label, glyph, !current,
                        enabled, ImVec2(button_width, Scaled(30.0f)))) {
                    if (current) {
                        RequestRepositoryUninstall(plugin.entry.internal_name,
                            plugin.entry.name);
                    } else {
                        SubmitRepositoryInstall(plugin);
                    }
                }
                ImGui::EndTable();
            }
            ImGui::Dummy(Scaled(0.0f, 6.0f));
            ImGui::PopID();
        }
        if (visible == 0) {
            ImGui::Spacing();
            ImGui::TextDisabled("%s", Text(updates_only
                ? anomaly::MessageId::PluginsInstalledUpToDate
                : anomaly::MessageId::PluginsNoRepositoryMatch));
        }
    }

    void DrawShellRoute() {
        switch (model_.State().route) {
        case Route::Plugins: DrawPluginsShell(); break;
        case Route::NteCompatibility:
            RedirectHiddenNteCompatibilityRoute();
            DrawDiagnosticsShell();
            break;
        case Route::Diagnostics: DrawDiagnosticsShell(); break;
        case Route::Settings: DrawSettingsShell(); break;
        }
    }

    void ResolveCompactPluginDetail() {
        if (!IsCompact() || compact_plugin_detail_pending_id_.empty()) return;
        if (ImGui::GetTime() - compact_plugin_detail_requested_at_ <
            ImGui::GetIO().MouseDoubleClickTime) {
            return;
        }
        if (model_.State().route == Route::Plugins &&
            model_.State().plugin_tab == Tab::Installed &&
            model_.State().selected_plugin_id == compact_plugin_detail_pending_id_) {
            compact_plugin_detail_ = true;
        }
        compact_plugin_detail_pending_id_.clear();
    }

    void ResetPluginReelTransientState() noexcept {
        plugin_zoom_id_.clear();
        plugin_press_id_.clear();
        plugin_press_started_at_ = 0.0;
        plugin_press_panned_ = false;
        plugin_press_on_switch_ = false;
        plugin_reel_armed_ = false;
        plugin_grid_drag_ = false;
        plugin_switch_drag_active_ = false;
        plugin_switch_drag_id_.clear();
        plugin_switch_drag_px_ = 0.0f;
        plugin_switch_drag_velocity_ = 0.0f;
    }

    void DrawPluginsShell() {
        auto& state = model_.State();
        const bool horizontal_layout = settings_snapshot_.values.interface_horizontal_layout;
        if (horizontal_layout) {
            compact_plugin_detail_ = false;
            compact_plugin_detail_pending_id_.clear();
        } else {
            ResolveCompactPluginDetail();
        }
        const bool compact_detail = !horizontal_layout && IsCompact() && compact_plugin_detail_ &&
            state.plugin_tab == Tab::Installed;
        const auto* selected = model_.Snapshot().FindPlugin(state.selected_plugin_id);
        if (compact_detail && selected != nullptr) {
            DrawShellPageHeader(Text(anomaly::MessageId::ShellRoutePlugins), {},
                [](const ImVec2&, const ImVec2&) {});
            if (DrawShellIconButton("back-to-plugin-list", ShellGlyph::ChevronLeft,
                    Text(anomaly::MessageId::CommonBack))) {
                compact_plugin_detail_ = false;
            }
            ImGui::SameLine();
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() +
                (Scaled(30.0f) - ImGui::GetTextLineHeight()) * 0.5f);
            ImGui::TextUnformatted(
                selected->name.empty() ? selected->id.c_str() : selected->name.c_str());
            ImGui::BeginChild("PlatformCompactPluginDetail", ImVec2(0.0f, 0.0f), false,
                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            DrawPluginPublicDetail(*selected);
            ImGui::EndChild();
            return;
        }

        const bool installed = state.plugin_tab == Tab::Installed;
        const bool third_party = state.plugin_tab == Tab::ThirdParty;
        const bool repository_catalog =
            state.plugin_tab == Tab::Available || state.plugin_tab == Tab::Updates;
        const auto& repository = model_.Snapshot().repository;
        const std::string_view repository_subtitle = repository.BrowseAvailable()
            ? DisplayRepositoryState(repository.state)
            : repository.reason;
        DrawShellPageHeader(Text(anomaly::MessageId::ShellRoutePlugins),
            installed ? std::string_view{} : repository_subtitle,
            [this, installed, repository_catalog](const ImVec2& origin, const ImVec2& size) {
                const float more_x = size.x - Scaled(42.0f);
                const ImVec2 disc = Offset(origin, more_x, Scaled(10.0f));
                DrawGlass(ImGui::GetWindowDrawList(), Offset(disc, -Scaled(4.0f), -Scaled(4.0f)),
                    Offset(disc, Scaled(34.0f), Scaled(34.0f)),
                    anomaly::glass::Variant::Regular, 12.0f);
                ImGui::SetCursorScreenPos(disc);
                if (repository_catalog) {
                    if (DrawShellIconButton("repository-refresh", ShellGlyph::Refresh,
                            Text(anomaly::MessageId::PluginsRefreshRepositories)) &&
                        diagnostics_.repository_refresh) {
                        const auto submission = diagnostics_.repository_refresh();
                        if (submission.accepted) {
                            status_ = Text(anomaly::MessageId::RepositoryRefreshQueued);
                            status_failure_ = false;
                        } else {
                            const std::array<std::string_view, 1> arguments{submission.message};
                            status_ = Format(
                                anomaly::MessageId::RepositoryRefreshFailed, arguments);
                            status_failure_ = true;
                        }
                    }
                    return;
                }
                if (installed && DrawShellIconButton("plugin-page-more", ShellGlyph::More,
                        Text(anomaly::MessageId::PluginsMoreActions))) {
                    ImGui::OpenPopup("Plugin page actions");
                }
                if (ImGui::BeginPopup("Plugin page actions")) {
                    const bool reload_pending = HasPendingMutation({}, Mutation::ReloadAll);
                    if (ImGui::MenuItem(Text(anomaly::MessageId::PluginsReloadAll),
                            nullptr, false, !reload_pending)) {
                        SubmitIntent(model_.NewIntent(
                            anomaly::PlatformUiIntentKind::ReloadAllInstalled, {}, Mutation::ReloadAll));
                    }
                    if (reload_pending) {
                        DrawTooltip(Text(anomaly::MessageId::PluginsReloadAllPending));
                    }
                    ImGui::EndPopup();
                }
            });

        ImGui::BeginChild("PlatformPluginsRoute", ImVec2(0.0f, 0.0f), false,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        DrawPluginsTopBar(installed);
        if (third_party) {
            BeginShellBodyChild("PlatformThirdPartyPlugins", {}, true);
            DrawRepositoryChannelsEditor();
            EndShellBodyChild();
        } else if (!installed) {
            if (repository.BrowseAvailable()) {
                BeginShellBodyChild("PlatformRepositoryCatalog", {}, true);
                DrawRepositoryWorkspace(state.plugin_tab == Tab::Updates);
                EndShellBodyChild();
            } else {
                DrawShellProviderUnavailable(
                    Text(state.plugin_tab == Tab::Available
                        ? anomaly::MessageId::PluginsCatalogTitle
                        : anomaly::MessageId::PluginsUpdatesTitle),
                    repository.reason.c_str());
            }
        } else {
            DrawInstalledPluginWorkspace();
        }
        ImGui::EndChild();
    }

    // The tabs, the search field, the state filter and the sort order sit on
    // one row; a window too narrow for that moves the filter and the sort to a
    // second row under the search field.
    void DrawPluginsTopBar(const bool installed) {
        auto& state = model_.State();
        const std::size_t installed_count = model_.Snapshot().runtime_summary.installed;
        const std::string installed_label =
            std::string(PluginTabLabel(Tab::Installed)) + "  " + std::to_string(installed_count);
        const std::array<const char*, 4> tab_labels{installed_label.c_str(),
            PluginTabLabel(Tab::Available), PluginTabLabel(Tab::Updates),
            PluginTabLabel(Tab::ThirdParty)};
        anomaly::glass::SegmentedOptions tab_options;
        tab_options.height = 40.0f;
        tab_options.scale = PlatformUiScale();
        tab_options.padding_x = IsCompact() ? 10.0f : 16.0f;
        const float tabs_width = anomaly::glass::SegmentedControlWidth(tab_labels, tab_options);
        const std::array<const char*, 5> filter_labels{FilterLabel(Filter::All),
            FilterLabel(Filter::Favorites), FilterLabel(Filter::Running),
            FilterLabel(Filter::Disabled), FilterLabel(Filter::Issues)};
        const float filter_width = IsCompact() ? Scaled(100.0f)
            : anomaly::glass::SegmentedControlWidth(filter_labels, FilterSegmentOptions());
        const float sort_width = Scaled(IsCompact() ? 86.0f : 112.0f);
        const float edge = Scaled(4.0f);
        const float gap = Scaled(10.0f);
        const float row_height = Scaled(52.0f);
        const float available = ImGui::GetContentRegionAvail().x;
        const float search_collapsed = Scaled(40.0f);
        const bool one_row = !installed || available >= edge + tabs_width + gap +
            search_collapsed + Scaled(8.0f) + filter_width + Scaled(8.0f) + sort_width + edge;
        ImGui::BeginChild("PlatformPluginsTopBar",
            ImVec2(0.0f, one_row ? row_height : row_height * 2.0f), false,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        const ImVec2 origin = ImGui::GetWindowPos();
        const float width = ImGui::GetWindowSize().x;
        ImGui::SetCursorScreenPos(Offset(origin, edge, Scaled(6.0f)));
        int selected = static_cast<int>(state.plugin_tab);
        if (anomaly::glass::SegmentedControl("plugin-tabs", tab_labels, selected, tab_options)) {
            state.plugin_tab = static_cast<Tab>(selected);
            compact_plugin_detail_ = false;
            compact_plugin_detail_pending_id_.clear();
            ResetPluginReelTransientState();
        }
        if (installed) {
            const float controls_y = one_row ? Scaled(8.0f) : row_height + Scaled(8.0f);
            const float sort_x = width - edge - sort_width;
            const float filter_x = sort_x - Scaled(8.0f) - filter_width;
            // The search field is anchored to the filter and grows to the
            // left; on its own row it may reach the left edge.
            const float search_right = filter_x - Scaled(8.0f);
            const float search_limit = one_row ? edge + tabs_width + gap : edge;
            DrawPluginSearchField(Offset(origin, search_right, controls_y),
                std::max(search_collapsed, std::min(Scaled(320.0f), search_right - search_limit)),
                search_collapsed);
            ImGui::SetCursorScreenPos(Offset(origin, filter_x, controls_y));
            DrawPluginFilterControl(IsCompact());
            ImGui::SetCursorScreenPos(Offset(origin, sort_x, controls_y));
            DrawPluginSortControl();
        }
        // Dragging is resolved after the controls, and only where none of them sits
        // under the pointer: an item submitted first would otherwise swallow the
        // press for the tabs, the search field, the filter segments, or the sort control.
        {
            const ImVec2 pointer = ImGui::GetIO().MousePos;
            const ImRect drag_bounds(origin,
                Offset(origin, width, one_row ? row_height : row_height * 2.0f));
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
                drag_bounds.Contains(pointer) && !ImGui::IsAnyItemHovered() &&
                PointerOverShell()) {
                plugin_topbar_drag_ = true;
            }
            if (plugin_topbar_drag_) {
                if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                    DragShellWindow(ImGui::GetCurrentWindow()->RootWindow);
                } else {
                    plugin_topbar_drag_ = false;
                }
            }
        }
        ImGui::EndChild();
    }

    // A search field that rests as a magnifier button and opens to the left,
    // toward `expanded` width, while the pointer is over it, while it has
    // keyboard focus and for as long as it holds text. `right` is the
    // top-right corner it is anchored to.
    void DrawPluginSearchField(const ImVec2 right, const float expanded, const float collapsed) {
        auto& state = model_.State();
        const auto& theme = anomaly::PlatformUiTheme();
        const float height = Scaled(36.0f);
        const float shown_width = collapsed + (expanded - collapsed) * plugin_search_reveal_;
        const ImVec2 field_min(right.x - shown_width, right.y);
        const ImVec2 field_max(right.x, right.y + height);
        const bool pointer_over = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
            ImGui::IsMouseHoveringRect(field_min, field_max);
        const bool open = pointer_over || plugin_search_active_ || focus_plugin_search_ ||
            !state.search.empty();
        const float target = open ? 1.0f : 0.0f;
        if (anomaly::glass::ReduceMotion()) {
            plugin_search_reveal_ = target;
        } else {
            const float step = 1.0f - std::exp(-16.0f * std::max(0.0f, ImGui::GetIO().DeltaTime));
            plugin_search_reveal_ += (target - plugin_search_reveal_) * step;
            if (std::abs(target - plugin_search_reveal_) < 0.002f) plugin_search_reveal_ = target;
        }
        const float reveal = plugin_search_reveal_;
        const float field_width = collapsed + (expanded - collapsed) * reveal;
        const ImVec2 min(right.x - field_width, right.y);
        ImDrawList* const list = ImGui::GetWindowDrawList();
        const ImVec4 fill = ImGui::GetStyleColorVec4(ImGuiCol_FrameBg);
        if (reveal < 0.02f) {
            // Resting state: just the magnifier on a small rounded tile.
            ImGui::SetCursorScreenPos(min);
            if (ImGui::InvisibleButton("##plugin-search-button", ImVec2(collapsed, height))) {
                focus_plugin_search_ = true;
            }
            list->AddRectFilled(min, Offset(min, collapsed, height),
                ImGui::GetColorU32(fill), Scaled(11.0f));
            const char* const glyph = ShellGlyphText(ShellGlyph::Search);
            const ImVec2 glyph_size = ImGui::CalcTextSize(glyph);
            list->AddText(Offset(min, (collapsed - glyph_size.x) * 0.5f,
                    (height - ImGui::GetTextLineHeight()) * 0.5f + Scaled(1.0f)),
                ImGui::GetColorU32(ImGui::IsItemHovered()
                    ? ThemeColor(theme.text) : ThemeColor(theme.text_muted)), glyph);
            DrawTooltip(Text(anomaly::MessageId::PluginsSearchHint));
            plugin_search_active_ = false;
            return;
        }
        ImGui::SetCursorScreenPos(min);
        if (focus_plugin_search_) {
            ImGui::SetKeyboardFocusHere();
            focus_plugin_search_ = false;
        }
        ImGui::SetNextItemWidth(field_width);
        ImGui::SetNextItemAllowOverlap();
        const bool show_clear = !state.search.empty() && reveal > 0.6f;
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Scaled(30.0f), FieldPaddingY()));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, Scaled(11.0f));
        if (ImGui::InputTextWithHint("##plugin-search",
                reveal > 0.6f ? Text(anomaly::MessageId::PluginsSearchHint) : "",
                search_.data(), search_.size())) {
            state.search = search_.data();
            anomaly::ReconcileUiStateSelection(model_.Snapshot(), state, developer_mode_);
        }
        ImGui::PopStyleVar(2);
        plugin_search_active_ = ImGui::IsItemActive();
        const ImVec2 field_rect_min = ImGui::GetItemRectMin();
        const ImVec2 field_rect_max = ImGui::GetItemRectMax();
        list->AddText(FieldGlyphPosition(),
            ImGui::ColorConvertFloat4ToU32(ThemeColor(theme.text_muted)),
            ShellGlyphText(ShellGlyph::Search));
        if (show_clear) {
            ImGui::SetCursorScreenPos(ImVec2(field_rect_max.x - Scaled(33.0f),
                field_rect_min.y + (field_rect_max.y - field_rect_min.y - Scaled(30.0f)) * 0.5f));
            if (DrawShellIconButton("clear-plugin-search", ShellGlyph::Close,
                    Text(anomaly::MessageId::PluginsClearSearch))) {
                search_.fill('\0');
                state.search.clear();
                anomaly::ReconcileUiStateSelection(model_.Snapshot(), state, developer_mode_);
                focus_plugin_search_ = true;
            }
        }
    }

    void DrawPluginFilterControl(const bool compact_control) {
        auto& state = model_.State();
        constexpr std::array<Filter, 5> filters{
            Filter::All, Filter::Favorites, Filter::Running, Filter::Disabled,
            Filter::Issues};
        if (compact_control) {
            ImGui::SetNextItemWidth(Scaled(100.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, Scaled(11.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                ImVec2(ImGui::GetStyle().FramePadding.x, FieldPaddingY()));
            const bool filter_open =
                anomaly::glass::BeginCombo("##plugin-filter", FilterLabel(state.plugin_filter));
            ImGui::PopStyleVar(2);
            if (filter_open) {
                for (const Filter filter : filters) {
                    if (ImGui::Selectable(FilterLabel(filter), state.plugin_filter == filter)) {
                        state.plugin_filter = filter;
                        anomaly::ReconcileUiStateSelection(
                            model_.Snapshot(), state, developer_mode_);
                    }
                }
                ImGui::EndCombo();
            }
            DrawTooltip(Text(anomaly::MessageId::PluginsFilterAll));
            return;
        }
        const std::array<const char*, 5> labels{FilterLabel(filters[0]),
            FilterLabel(filters[1]), FilterLabel(filters[2]), FilterLabel(filters[3]),
            FilterLabel(filters[4])};
        // The segmented control reports the displayed slot, and the slots no
        // longer follow the enum order, so both directions go through `filters`.
        int selected = 0;
        for (std::size_t index = 0; index < filters.size(); ++index) {
            if (filters[index] == state.plugin_filter) {
                selected = static_cast<int>(index);
                break;
            }
        }
        if (anomaly::glass::SegmentedControl(
                "plugin-filter", labels, selected, FilterSegmentOptions())) {
            if (selected >= 0 && static_cast<std::size_t>(selected) < filters.size()) {
                state.plugin_filter = filters[static_cast<std::size_t>(selected)];
            }
            anomaly::ReconcileUiStateSelection(model_.Snapshot(), state, developer_mode_);
        }
    }

    [[nodiscard]] static anomaly::glass::SegmentedOptions FilterSegmentOptions() noexcept {
        anomaly::glass::SegmentedOptions options;
        options.height = 36.0f;
        options.padding_x = 11.0f;
        options.scale = PlatformUiScale();
        options.glass_track = false;
        return options;
    }

    void DrawPluginSortControl() {
        auto& state = model_.State();
        ImGui::SetNextItemWidth(Scaled(IsCompact() ? 86.0f : 112.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, Scaled(11.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
            ImVec2(ImGui::GetStyle().FramePadding.x, FieldPaddingY()));
        const bool sort_open = anomaly::glass::BeginCombo("##plugin-sort", SortLabel(state.plugin_sort));
        ImGui::PopStyleVar(2);
        if (sort_open) {
            constexpr std::array<Sort, 3> sorts{Sort::Name, Sort::State, Sort::Author};
            for (const Sort sort : sorts) {
                const char* label = sort == Sort::State
                    ? Text(anomaly::MessageId::PluginsSortStateIssuesFirst)
                    : SortLabel(sort);
                ImGui::PushID(static_cast<int>(sort));
                if (ImGui::Selectable(label, state.plugin_sort == sort)) {
                    state.plugin_sort = sort;
                    anomaly::ReconcileUiStateSelection(
                        model_.Snapshot(), state, developer_mode_);
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        DrawTooltip(Text(anomaly::MessageId::PluginsSortName));
    }

    [[nodiscard]] const std::vector<anomaly::InstalledPluginView>& CachedVisiblePlugins() {
        const auto& snapshot = model_.Snapshot();
        const auto& state = model_.State();
        if (!visible_plugins_cache_valid_ ||
            visible_plugins_cache_revision_ != snapshot.revision ||
            visible_plugins_cache_search_ != state.search ||
            visible_plugins_cache_filter_ != state.plugin_filter ||
            visible_plugins_cache_sort_ != state.plugin_sort ||
            visible_plugins_cache_developer_mode_ != developer_mode_ ||
            visible_plugins_cache_favorites_revision_ != favorites_revision_) {
            visible_plugins_cache_ = model_.VisiblePlugins(developer_mode_);
            visible_plugins_cache_revision_ = snapshot.revision;
            visible_plugins_cache_search_ = state.search;
            visible_plugins_cache_filter_ = state.plugin_filter;
            visible_plugins_cache_sort_ = state.plugin_sort;
            visible_plugins_cache_developer_mode_ = developer_mode_;
            visible_plugins_cache_favorites_revision_ = favorites_revision_;
            visible_plugins_cache_valid_ = true;
        }
        return visible_plugins_cache_;
    }

    void DrawInstalledPluginWorkspace() {
        const auto& visible = CachedVisiblePlugins();
        if (!visible.empty() && std::ranges::none_of(visible, [&](const auto& plugin) {
                return plugin.id == model_.State().selected_plugin_id;
            })) {
            model_.State().selected_plugin_id = visible.front().id;
        }
        keyboard_plugin_navigation_consumed_ = false;
        if (visible.empty()) {
            keyboard_plugin_focus_id_.clear();
            BeginShellBodyChild("PlatformPluginEmpty", {}, true);
            if (model_.Snapshot().installed_plugins.empty()) {
                ImGui::TextDisabled("%s", Text(anomaly::MessageId::PluginsNoInstalled));
            } else if (!model_.State().search.empty()) {
                const std::array<std::string_view, 1> arguments{model_.State().search};
                const std::string no_match =
                    Format(anomaly::MessageId::PluginsNoSearchMatch, arguments);
                ImGui::TextUnformatted(no_match.c_str());
                const std::string clear_search = StableLabel(
                    anomaly::MessageId::PluginsClearSearch, "empty-clear-search");
                if (ImGui::Button(clear_search.c_str())) {
                    search_.fill('\0');
                    model_.State().search.clear();
                    focus_plugin_search_ = true;
                }
            } else {
                ImGui::TextDisabled("%s", Text(anomaly::MessageId::PluginsNoFilterMatch));
                const std::string reset_filters = StableLabel(
                    anomaly::MessageId::PluginsResetFilters, "empty-reset-filters");
                if (ImGui::Button(reset_filters.c_str())) {
                    model_.State().plugin_filter = Filter::All;
                    anomaly::ReconcileUiStateSelection(
                        model_.Snapshot(), model_.State(), developer_mode_);
                }
            }
            EndShellBodyChild();
            return;
        }

        if (settings_snapshot_.values.interface_horizontal_layout) {
            DrawPluginTileGrid(visible);
            return;
        }

        const auto draw_plugin_list = [&](const float width) {
            BeginCardChild("PlatformPluginList", ImVec2(width, 0.0f), 6.0f);
            const float row_height = Scaled(IsCompact() ? 60.0f : 64.0f);
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(visible.size()), row_height);
            const std::string_view selected_id = model_.State().selected_plugin_id;
            const std::string_view focus_id = keyboard_plugin_focus_id_;
            for (int index = 0; index < static_cast<int>(visible.size()); ++index) {
                const std::string_view id = visible[static_cast<std::size_t>(index)].id;
                if ((!selected_id.empty() && id == selected_id) ||
                    (!focus_id.empty() && id == focus_id)) {
                    clipper.IncludeItemByIndex(index);
                }
            }
            while (clipper.Step()) {
                for (int display_index = clipper.DisplayStart; display_index < clipper.DisplayEnd;
                     ++display_index) {
                    const std::size_t index = static_cast<std::size_t>(display_index);
                    DrawShellPluginRow(visible[index],
                        index == 0 ? std::string_view{} : std::string_view{visible[index - 1].id},
                        index + 1 == visible.size() ? std::string_view{}
                                                   : std::string_view{visible[index + 1].id});
                }
            }
            EndCardChild();
        };

        if (IsCompact()) {
            draw_plugin_list(0.0f);
            return;
        }

        const float available = ImGui::GetContentRegionAvail().x;
        const float list_width = PluginListWidth(available);
        draw_plugin_list(list_width);
        ImGui::SameLine(0.0f, 0.0f);
        const ImVec2 splitter_origin = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("PlatformPluginSplit",
            ImVec2(Scaled(10.0f), ImGui::GetContentRegionAvail().y));
        if (ImGui::IsItemActive()) {
            plugin_list_width_ =
                (list_width + ImGui::GetIO().MouseDelta.x) / PlatformUiScale();
        }
        // A grabber capsule that only shows while the divider is in use.
        if (ImGui::IsItemHovered() || ImGui::IsItemActive()) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            const float middle = splitter_origin.y + ImGui::GetItemRectSize().y * 0.5f;
            ImGui::GetWindowDrawList()->AddRectFilled(
                ImVec2(splitter_origin.x + Scaled(3.5f), middle - Scaled(18.0f)),
                ImVec2(splitter_origin.x + Scaled(6.5f), middle + Scaled(18.0f)),
                ImGui::GetColorU32(InkColor(ImGui::IsItemActive() ? 0.40f : 0.24f)),
                Scaled(2.0f));
        }
        ImGui::SameLine(0.0f, 0.0f);
        BeginCardChild("PlatformPluginDetail", ImVec2(0.0f, 0.0f), 0.0f,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        const auto* selected = model_.Snapshot().FindPlugin(model_.State().selected_plugin_id);
        if (selected != nullptr) DrawPluginPublicDetail(*selected);
        else ImGui::TextDisabled("%s", Text(anomaly::MessageId::PluginsSelectDetails));
        EndCardChild();
    }

    [[nodiscard]] bool PluginToggleAllowed(
        const anomaly::InstalledPluginView& plugin) const noexcept {
        if (HasPendingMutation(plugin.id, Mutation::None)) {
            return false;
        }
        const auto state = plugin.UiState();
        if (state == anomaly::PlatformUiPluginState::Quarantined ||
            state == anomaly::PlatformUiPluginState::Stopping) {
            return false;
        }
        return plugin.enabled || state == anomaly::PlatformUiPluginState::Disabled;
    }

    [[nodiscard]] std::string PluginToggleDisabledReason(
        const anomaly::InstalledPluginView& plugin) const {
        if (HasPendingMutation(plugin.id, Mutation::None)) {
            return Text(anomaly::MessageId::OperationInProgress);
        }
        switch (plugin.UiState()) {
        case anomaly::PlatformUiPluginState::Quarantined:
            return Text(anomaly::MessageId::PluginStateQuarantined);
        case anomaly::PlatformUiPluginState::Stopping:
            return Text(anomaly::MessageId::PluginStateStopping);
        default: return Text(anomaly::MessageId::PluginsNeedsAttention);
        }
    }

    void SubmitPluginToggle(const anomaly::InstalledPluginView& plugin) {
        Intent intent = model_.NewIntent(anomaly::PlatformUiIntentKind::SetPluginEnabled, plugin.id);
        intent.bool_value = !plugin.enabled;
        SubmitIntent(std::move(intent));
    }

    [[nodiscard]] bool IsPluginFavorite(
        const anomaly::InstalledPluginView& plugin) const {
        return model_.State().favorite_plugin_ids.contains(plugin.id);
    }

    // The favorite toggle is a bare star: no tile, no fill. Only the star's own
    // colour tells the two states apart, so it never changes the action row's
    // weight the way a filled button would.
    [[nodiscard]] bool DrawFavoriteToggle(const char* id, const bool favorite) const {
        const auto& theme = anomaly::PlatformUiTheme();
        ImGui::PushID(id);
        const bool pressed = ImGui::InvisibleButton(
            "##favorite", Scaled(kPluginFavoriteButtonWidth, 30.0f));
        const bool hovered = ImGui::IsItemHovered();
        const ImVec4 color = favorite
            ? ThemeColor(hovered ? theme.accent_hovered : theme.accent)
            : ThemeColor(hovered ? theme.text : theme.text_muted);
        DrawGlyphCentred(favorite ? ShellGlyph::StarFilled : ShellGlyph::Star,
            ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
            ImGui::ColorConvertFloat4ToU32(color),
            ImGui::GetFontSize() * kFavoriteStarButtonScale);
        ImGui::PopID();
        if (hovered) {
            ImGui::SetTooltip("%s", Text(favorite
                ? anomaly::MessageId::PluginsRemoveFavorite
                : anomaly::MessageId::PluginsAddFavorite));
        }
        return pressed;
    }

    // Favorites are view state the shell owns: the set decides the favorites
    // filter immediately, and the manager persists it with the other UI state.
    void TogglePluginFavorite(const anomaly::InstalledPluginView& plugin) {
        auto& favorites = model_.State().favorite_plugin_ids;
        const bool favorite = !favorites.contains(plugin.id);
        if (favorite) favorites.insert(plugin.id);
        else favorites.erase(plugin.id);
        ++favorites_revision_;
        plugins_.SetPluginFavorite(plugin.id, favorite);
        anomaly::ReconcileUiStateSelection(model_.Snapshot(), model_.State(), developer_mode_);
    }

    void DrawShellPluginRow(const anomaly::InstalledPluginView& plugin,
        const std::string_view previous_plugin_id, const std::string_view next_plugin_id) {
        const float height = Scaled(IsCompact() ? 60.0f : 64.0f);
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        const ImVec2 toggle_size = Scaled(40.0f, 24.0f);
        const float toggle_x = width - toggle_size.x - Scaled(12.0f);
        const ImVec2 toggle_position = Offset(
            origin, toggle_x, (height - toggle_size.y) * 0.5f);
        const bool toggle_hovered = ImGui::IsMouseHoveringRect(
            toggle_position, Offset(toggle_position, toggle_size.x, toggle_size.y));
        const bool selected = model_.State().selected_plugin_id == plugin.id;
        ImGui::PushID(plugin.id.c_str());
        // Keep the row hit target clear of the toggle. Overlapping invisible
        // buttons otherwise leave the later toggle unable to own the click.
        if (keyboard_plugin_focus_id_ == plugin.id) {
            ImGui::SetKeyboardFocusHere();
            keyboard_plugin_focus_id_.clear();
        }
        const bool row_clicked = ImGui::InvisibleButton("row", ImVec2(
            std::max(0.0f, toggle_x - Scaled(4.0f)), height));
        const bool row_focused = ImGui::IsItemFocused();
        const bool row_right_clicked = ImGui::IsItemClicked(ImGuiMouseButton_Right);
        const bool enter_pressed = row_focused && ImGui::IsKeyPressed(ImGuiKey_Enter, false);
        const bool row_hovered = ImGui::IsMouseHoveringRect(origin, Offset(origin, width, height));
        if (row_clicked) {
            model_.State().selected_plugin_id = plugin.id;
            if (IsCompact() && !enter_pressed) {
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                    compact_plugin_detail_pending_id_.clear();
                    if (!plugin.IsRunning() || !plugin.visibility_control) {
                        compact_plugin_detail_ = true;
                    }
                } else {
                    compact_plugin_detail_pending_id_ = plugin.id;
                    compact_plugin_detail_requested_at_ = ImGui::GetTime();
                }
            }
        }
        if (row_focused && !keyboard_plugin_navigation_consumed_) {
            std::string_view next_focus;
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) next_focus = previous_plugin_id;
            if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) next_focus = next_plugin_id;
            if (!next_focus.empty()) {
                model_.State().selected_plugin_id = std::string(next_focus);
                keyboard_plugin_focus_id_ = next_focus;
                compact_plugin_detail_pending_id_.clear();
                keyboard_plugin_navigation_consumed_ = true;
            }
            if (enter_pressed && plugin.IsRunning() &&
                plugin.visibility_control) {
                Intent intent = model_.NewIntent(
                    anomaly::PlatformUiIntentKind::SetPluginVisible, plugin.id,
                    Mutation::SetVisible);
                intent.bool_value = !plugin.visible;
                SubmitIntent(std::move(intent));
            }
        }
        if (row_hovered && !toggle_hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
            plugin.IsRunning() && plugin.visibility_control) {
            compact_plugin_detail_pending_id_.clear();
            Intent intent = model_.NewIntent(
                anomaly::PlatformUiIntentKind::SetPluginVisible, plugin.id, Mutation::SetVisible);
            intent.bool_value = !plugin.visible;
            SubmitIntent(std::move(intent));
        }
        if (row_right_clicked) {
            model_.State().selected_plugin_id = plugin.id;
            compact_plugin_detail_pending_id_.clear();
            ImGui::OpenPopup("Platform plugin context");
        }

        const auto& theme = anomaly::PlatformUiTheme();
        ImDrawList* const draw_list = ImGui::GetWindowDrawList();
        // The selected row sits under a glass lens; its content is drawn on top.
        if (selected) {
            anomaly::glass::DrawThumb(draw_list, Offset(origin, 0.0f, Scaled(2.0f)),
                Offset(origin, width, height - Scaled(2.0f)), Scaled(12.0f),
                PlatformUiScale(), false);
        }
        const float icon_size = Scaled(IsCompact() ? 36.0f : 40.0f);
        const ImVec2 icon_position = Offset(
            origin, Scaled(11.0f), (height - icon_size) * 0.5f);
        DrawGenericPluginIcon(icon_position, icon_size);
        const float text_x = icon_position.x + icon_size + Scaled(8.0f);
        const float status_x = toggle_x - Scaled(27.0f);
        const float text_width = std::max(
            Scaled(20.0f), origin.x + status_x - text_x - Scaled(8.0f));
        // A favorited plugin carries a small star after its name; the marker
        // takes its room out of the name so the two can never overlap.
        const bool favorite = IsPluginFavorite(plugin);
        const float font_size = ImGui::GetFontSize();
        const float star_size = font_size * kFavoriteStarScale;
        ImVec2 star_extent{};
        float star_room = 0.0f;
        if (favorite) {
            star_extent = ImGui::GetFont()->CalcTextSizeA(
                star_size, FLT_MAX, 0.0f, ShellGlyphText(ShellGlyph::StarFilled));
            star_room = star_extent.x + Scaled(4.0f);
        }
        const std::uint64_t snapshot_rev = model_.Snapshot().revision;
        if (row_text_cache_revision_ != snapshot_rev ||
            std::abs(row_text_cache_font_size_ - font_size) > 0.01f) {
            row_text_cache_.clear();
            row_text_cache_revision_ = snapshot_rev;
            row_text_cache_font_size_ = font_size;
        }
        auto& cached_row = row_text_cache_[plugin.id];
        if (!cached_row.valid ||
            std::abs(cached_row.text_width - text_width) > 0.5f ||
            cached_row.favorite != favorite) {
            cached_row.name = Ellipsize(plugin.name.empty() ? plugin.id : plugin.name,
                std::max(Scaled(20.0f), text_width - star_room));
            cached_row.name_width = favorite
                ? ImGui::CalcTextSize(
                      cached_row.name.data(), cached_row.name.data() + cached_row.name.size()).x
                : 0.0f;
            cached_row.metadata.clear();
            if (!plugin.author.empty() || !plugin.version.empty()) {
                std::string metadata;
                if (!plugin.author.empty()) metadata = plugin.author;
                if (!plugin.version.empty()) {
                    if (!metadata.empty()) metadata += "  ";
                    metadata += "v";
                    metadata += plugin.version;
                }
                cached_row.metadata = Ellipsize(metadata, text_width);
            }
            cached_row.text_width = text_width;
            cached_row.favorite = favorite;
            cached_row.valid = true;
        }
        const ImVec2 name_position(text_x, origin.y + Scaled(12.0f));
        draw_list->AddText(name_position,
            ImGui::ColorConvertFloat4ToU32(ThemeColor(theme.text)),
            cached_row.name.data(), cached_row.name.data() + cached_row.name.size());
        if (favorite) {
            const ImVec2 star_min(
                name_position.x + cached_row.name_width + Scaled(4.0f),
                name_position.y);
            DrawGlyphCentred(ShellGlyph::StarFilled, star_min,
                Offset(star_min, star_extent.x, ImGui::GetTextLineHeight()),
                ImGui::ColorConvertFloat4ToU32(ThemeColor(theme.accent)), star_size);
        }
        if (!cached_row.metadata.empty()) {
            draw_list->AddText(ImVec2(text_x, origin.y + Scaled(33.0f)),
                ImGui::ColorConvertFloat4ToU32(ThemeColor(theme.text_muted)),
                cached_row.metadata.data(),
                cached_row.metadata.data() + cached_row.metadata.size());
        }
        draw_list->AddText(Offset(origin, status_x,
                (height - ImGui::GetTextLineHeight()) * 0.5f),
            ImGui::ColorConvertFloat4ToU32(PluginStateColor(plugin.UiState())),
            ShellGlyphText(StateGlyph(plugin.UiState())));

        const bool toggle_allowed = PluginToggleAllowed(plugin);
        ImGui::SetCursorScreenPos(toggle_position);
        ImGui::BeginDisabled(!toggle_allowed);
        const bool toggle_clicked = ImGui::InvisibleButton("enable-toggle", toggle_size);
        const bool toggle_held = ImGui::IsItemActive();
        ImGui::EndDisabled();
        const bool current_toggle_hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
        if (toggle_clicked && toggle_allowed) {
            model_.State().selected_plugin_id = plugin.id;
            SubmitPluginToggle(plugin);
        }
        // The switch follows the requested state while the toggle is in
        // flight, so it does not snap back until the host reports a result.
        const bool pending = HasPendingMutation(plugin.id, Mutation::None);
        const ImGuiID switch_id = ImGui::GetID("enable-switch");
        const float switch_on = anomaly::glass::Animate(
            switch_id, plugin.enabled ? 1.0f : 0.0f, 15.0f);
        const float switch_press = anomaly::glass::Animate(
            switch_id ^ 0x9e3779b9U, toggle_held ? 1.0f : 0.0f, 22.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha,
            ImGui::GetStyle().Alpha * (toggle_allowed || pending ? 1.0f : 0.45f));
        anomaly::glass::DrawSwitch(draw_list, toggle_position,
            Offset(toggle_position, toggle_size.x, toggle_size.y), switch_on, switch_press,
            current_toggle_hovered && toggle_allowed, PlatformUiScale());
        ImGui::PopStyleVar();
        if (current_toggle_hovered && !toggle_allowed) {
            const std::string reason = PluginToggleDisabledReason(plugin);
            ImGui::SetTooltip("%s", reason.c_str());
        } else if (row_hovered && !toggle_hovered) {
            ImGui::SetTooltip("%s", DisplayPluginState(plugin.UiState()));
        }
        ImGui::SetCursorScreenPos(Offset(origin, 0.0f, height));
        DrawPluginContextMenu(plugin);
        ImGui::PopID();
    }

    // The plugin page's only card shape. Every plugin shares one box, so the grid
    // stays even no matter how long a name or a description is; the long-press
    // enlargement grows this box on top of the grid instead of reflowing it.
    static constexpr float kPluginTileWidth = 240.0f;
    static constexpr float kPluginTileHeight = 84.0f;
    static constexpr float kPluginTileGap = 18.0f;

    // The shipped atlas carries one weight. Emphasis is a second hairline pass of
    // the same glyphs: at UI sizes that reads as semibold over a bright backdrop
    // without a second bake, and it never changes the measured line height.
    static void AddTextEmphasized(ImDrawList* const list, ImFont* const font, const float size,
        const ImVec2 position, const ImU32 color, const char* const text) {
        if (font != nullptr && size > 0.0f) {
            list->AddText(font, size, position, color, text);
            list->AddText(font, size, Offset(position, Scaled(0.6f), 0.0f), color, text);
            return;
        }
        list->AddText(position, color, text);
        list->AddText(Offset(position, Scaled(0.6f), 0.0f), color, text);
    }

    // Ellipsize against the font and size the string is actually drawn with: the
    // default-font measurement would let a scaled name run under the star.
    static std::string EllipsizeFont(ImFont* const font, const float size,
        const std::string_view text, const float width) {
        if (font == nullptr) return Ellipsize(text, width);
        const auto measure = [&](const char* const begin, const char* const end) {
            return font->CalcTextSizeA(size, FLT_MAX, 0.0f, begin, end).x;
        };
        if (text.empty() || measure(text.data(), text.data() + text.size()) <= width) {
            return std::string(text);
        }
        constexpr std::string_view suffix{"..."};
        const float suffix_width = measure(suffix.data(), suffix.data() + suffix.size());
        if (suffix_width > width) return {};
        const float target_width = width - suffix_width;
        std::size_t lo = 0;
        std::size_t hi = text.size();
        while (lo < hi) {
            std::size_t mid = lo + (hi - lo + 1) / 2;
            while (mid > lo && (static_cast<unsigned char>(text[mid]) & 0xc0U) == 0x80U) {
                --mid;
            }
            if (mid == lo) {
                mid = lo + 1;
                while (mid < hi && (static_cast<unsigned char>(text[mid]) & 0xc0U) == 0x80U) {
                    ++mid;
                }
            }
            if (measure(text.data(), text.data() + mid) <= target_width) {
                lo = mid;
            } else {
                std::size_t prev = mid - 1;
                while (prev > lo && (static_cast<unsigned char>(text[prev]) & 0xc0U) == 0x80U) {
                    --prev;
                }
                hi = prev;
            }
        }
        std::string result;
        result.reserve(lo + suffix.size());
        result.append(text.data(), lo);
        result.append(suffix);
        while (lo > 0 && measure(result.data(), result.data() + result.size()) > width) {
            --lo;
            while (lo > 0 && (static_cast<unsigned char>(text[lo]) & 0xc0U) == 0x80U) {
                --lo;
            }
            result.assign(text.data(), lo);
            result.append(suffix);
        }
        return result;
    }

    struct PluginTileFrameMetrics {
        float scale_factor{};
        float icon_scale{};
        float switch_scale{};
        float pad{};
        ImVec2 switch_size{};
        float star_size{};
        float rounding{};
        float icon_size{};
        float name_size{};
        float small_size{};
        ImFont* glyph_font{};
        ImFont* name_font{};
        ImFont* small_font{};
        bool glass_active{};
        bool dark_appearance{};
        ImU32 glass_frost_color{};
    };

    void DrawPluginTile(const anomaly::InstalledPluginView& plugin, const ImVec2 size,
        const PluginTileFrameMetrics& metrics) {
        const auto& theme = anomaly::PlatformUiTheme();
        ImDrawList* const draw_list = ImGui::GetWindowDrawList();
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 maximum = Offset(origin, size.x, size.y);
        plugin_card_bounds_next_.Add(ImRect(origin, maximum));
        const float switch_scale = metrics.switch_scale;
        const float pad = metrics.pad;
        const ImVec2 switch_size = metrics.switch_size;
        const ImVec2 switch_position(
            origin.x + size.x - pad - switch_size.x, origin.y + pad * 0.8f);
        const float star_size = metrics.star_size;
        const ImVec2 star_min(switch_position.x - Scaled(8.0f) * switch_scale - star_size,
            switch_position.y + (switch_size.y - star_size) * 0.5f);
        ImGui::PushID(plugin.id.c_str());
        const float hit_width = (std::max)(
            Scaled(20.0f), switch_position.x - origin.x - Scaled(6.0f));
        ImGui::InvisibleButton("tile", ImVec2(hit_width, size.y));
        const bool hovered = ImGui::IsItemHovered();
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const bool shell_owns_pointer = PointerOverShell();
        const bool pointer_on_switch =
            mouse.x >= switch_position.x && mouse.x <= switch_position.x + switch_size.x &&
            mouse.y >= switch_position.y && mouse.y <= switch_position.y + switch_size.y;
        {
            const bool over = !pointer_on_switch &&
                mouse.x >= origin.x && mouse.x <= maximum.x &&
                mouse.y >= origin.y && mouse.y <= maximum.y && shell_owns_pointer;
            if (over && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                plugin_press_started_at_ = ImGui::GetTime();
                plugin_press_scroll_ = plugin_scroll_px_;
                plugin_press_id_ = plugin.id;
                plugin_press_rect_min_ = origin;
                plugin_press_rect_max_ = maximum;
            }
            if (plugin_press_id_ == plugin.id && !plugin_press_panned_ &&
                ImGui::IsMouseDown(ImGuiMouseButton_Left) && over &&
                std::abs(plugin_scroll_px_ - plugin_press_scroll_) < Scaled(24.0f) &&
                plugin_press_started_at_ > 0.0 &&
                ImGui::GetTime() - plugin_press_started_at_ >= 0.35) {
                plugin_zoom_id_ = plugin.id;
            }
        }
        // The star is resolved from the pointer like the switch: item activation
        // bookkeeping inside the tile cannot be allowed to swallow it.
        const bool pointer_on_star =
            mouse.x >= star_min.x && mouse.x <= star_min.x + star_size &&
            mouse.y >= star_min.y && mouse.y <= star_min.y + star_size;
        if (pointer_on_star && shell_owns_pointer &&
            ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            TogglePluginFavorite(plugin);
        }
        if (!pointer_on_star && ImGui::IsItemClicked() && shell_owns_pointer) {
            model_.State().selected_plugin_id = plugin.id;
        }
        // Double-clicking a card opens or hides the plugin window, the same intent
        // the native row uses.
        if (!pointer_on_star && !pointer_on_switch && shell_owns_pointer &&
            mouse.x >= origin.x && mouse.x <= maximum.x &&
            mouse.y >= origin.y && mouse.y <= maximum.y &&
            plugin.IsRunning() && plugin.visibility_control &&
            ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            Intent intent = model_.NewIntent(
                anomaly::PlatformUiIntentKind::SetPluginVisible, plugin.id, Mutation::SetVisible);
            intent.bool_value = !plugin.visible;
            SubmitIntent(std::move(intent));
        }

        const float rounding = metrics.rounding;
        if (metrics.glass_active) {
            // The glass backing surface for every visible tile was batched in a single
            // consecutive pass before tile content so BoundFrameCaptures reuses the glass
            // pipeline state and elides redundant ResetRenderState callbacks.
            draw_list->AddRectFilled(origin, maximum, metrics.glass_frost_color, rounding);
        } else {
            ImU32 face_top = 0;
            ImU32 face_bottom = 0;
            if (metrics.dark_appearance) {
                face_top = IM_COL32(255, 255, 255, hovered ? 32 : 26);
                face_bottom = IM_COL32(255, 255, 255, 12);
            } else {
                const ImVec4 accent = ThemeColor(theme.accent);
                const int top_alpha = hovered ? 244 : 236;
                face_top = IM_COL32(252, 253, 255, top_alpha);
                face_bottom = IM_COL32(static_cast<int>(248.0f - accent.x * 10.0f),
                    static_cast<int>(250.0f - accent.y * 8.0f),
                    static_cast<int>(255.0f - accent.z * 2.0f), top_alpha - 12);
            }
            DrawSoftSurface(draw_list, origin, maximum, rounding, face_top, face_bottom);
            draw_list->AddRect(origin, maximum,
                ImGui::ColorConvertFloat4ToU32(ThemeColorWithAlpha(theme.border,
                    hovered ? 0.22f : 0.10f)),
                rounding, 0, 1.0f);
        }

        const float icon_size = metrics.icon_size;
        DrawGenericPluginIcon(Offset(origin, pad, pad * 0.9f), icon_size);

        const float text_x = pad + icon_size + Scaled(9.0f) * switch_scale;
        // A plugin that failed to start carries the same state glyph the list
        // page draws, placed immediately to the left of the favourite star.
        const anomaly::PlatformUiPluginState tile_state = plugin.UiState();
        const bool show_state_mark = plugin.HasIssue();
        const char* state_glyph = nullptr;
        ImVec2 state_extent{};
        float state_room = 0.0f;
        if (show_state_mark) {
            state_glyph = ShellGlyphText(StateGlyph(tile_state));
            state_extent = metrics.glyph_font->CalcTextSizeA(
                star_size, FLT_MAX, 0.0f, state_glyph);
            state_room = state_extent.x + Scaled(6.0f);
        }
        const float text_width = (std::max)(
            Scaled(24.0f), star_min.x - origin.x - text_x - Scaled(6.0f) - state_room);
        auto& cached_tile = tile_text_cache_[plugin.id];
        if (!cached_tile.valid || std::abs(cached_tile.text_width - text_width) > 0.5f) {
            cached_tile.name = EllipsizeFont(metrics.name_font, metrics.name_size,
                plugin.name.empty() ? plugin.id : plugin.name, text_width);
            cached_tile.metadata.clear();
            if (!plugin.author.empty() || !plugin.version.empty()) {
                std::string metadata;
                if (!plugin.author.empty()) metadata = plugin.author;
                if (!plugin.version.empty()) {
                    if (!metadata.empty()) metadata += "  ";
                    metadata += "v";
                    metadata += plugin.version;
                }
                cached_tile.metadata = EllipsizeFont(
                    metrics.small_font, metrics.small_size, metadata, text_width);
            }
            cached_tile.text_width = text_width;
            cached_tile.valid = true;
        }
        draw_list->AddText(metrics.name_font, metrics.name_size,
            Offset(origin, text_x, pad * 0.75f),
            ImGui::ColorConvertFloat4ToU32(ThemeColor(theme.text)),
            cached_tile.name.data(), cached_tile.name.data() + cached_tile.name.size());

        if (!cached_tile.metadata.empty()) {
            draw_list->AddText(metrics.small_font, metrics.small_size,
                Offset(origin, text_x, pad * 0.75f + metrics.name_size + Scaled(2.0f) * switch_scale),
                ImGui::ColorConvertFloat4ToU32(ThemeColor(theme.text_muted)),
                cached_tile.metadata.data(),
                cached_tile.metadata.data() + cached_tile.metadata.size());
        }

        const bool favorite = IsPluginFavorite(plugin);
        DrawGlyphCentred(favorite ? ShellGlyph::StarFilled : ShellGlyph::Star,
            star_min, Offset(star_min, star_size, star_size),
            ImGui::ColorConvertFloat4ToU32(
                ThemeColor(favorite ? theme.accent : theme.text_muted)),
            star_size);
        if (show_state_mark) {
            const ImVec2 mark_position(
                star_min.x - Scaled(6.0f) - state_extent.x,
                star_min.y + (star_size - state_extent.y) * 0.5f);
            draw_list->AddText(metrics.glyph_font,
                star_size, mark_position,
                ImGui::ColorConvertFloat4ToU32(PluginStateColor(tile_state)),
                state_glyph);
            if (mouse.x >= mark_position.x &&
                mouse.x <= mark_position.x + state_extent.x &&
                mouse.y >= mark_position.y &&
                mouse.y <= mark_position.y + state_extent.y) {
                ImGui::SetTooltip("%s", DisplayPluginState(tile_state));
            }
        }

        const float description_width = (std::max)(Scaled(24.0f), size.x - pad * 2.0f);
        const float body_top = pad * 0.9f + icon_size + Scaled(10.0f) * switch_scale;
        if (!plugin.description.empty()) {
            draw_list->PushClipRect(
                ImVec2(origin.x + pad, origin.y + body_top),
                ImVec2(maximum.x - pad, maximum.y - pad * 0.6f), true);
            draw_list->AddText(metrics.small_font, metrics.small_size,
                Offset(origin, pad, body_top),
                ImGui::ColorConvertFloat4ToU32(ThemeColor(theme.text)),
                plugin.description.data(),
                plugin.description.data() + plugin.description.size(),
                description_width);
            draw_list->PopClipRect();
        }

        const bool toggle_allowed = PluginToggleAllowed(plugin);
        ImGui::SetCursorScreenPos(switch_position);
        ImGui::BeginDisabled(!toggle_allowed);
        ImGui::InvisibleButton("enable-toggle", switch_size);
        const bool toggle_held = ImGui::IsItemActive();
        ImGui::EndDisabled();
        // The press is resolved from the pointer against the switch rectangle: the
        // tile's own button owns the rest of the card, and item hover/disabled
        // bookkeeping there must not be able to swallow the toggle.
        // A window drawn above the shell owns the pointer: geometric hits must not
        // fire through it.
        const bool toggle_hovered = pointer_on_switch && shell_owns_pointer;
        // Pressing the switch starts a drag of its own: the reel must not page while
        // the pointer is on the knob, and the release decides on/off.
        if (pointer_on_switch && shell_owns_pointer && toggle_allowed &&
            ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            model_.State().selected_plugin_id = plugin.id;
            plugin_switch_drag_active_ = true;
            plugin_switch_drag_id_ = plugin.id;
            plugin_switch_drag_px_ = 0.0f;
            plugin_switch_drag_velocity_ = 0.0f;
            plugin_press_on_switch_ = true;
            plugin_reel_armed_ = false;
        }
        if (plugin_switch_drag_active_ && plugin_switch_drag_id_ == plugin.id) {
            const ImGuiIO& drag_io = ImGui::GetIO();
            if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                const float dx = drag_io.MouseDelta.x;
                plugin_switch_drag_px_ = (std::clamp)(plugin_switch_drag_px_ + dx,
                    -switch_size.x, switch_size.x);
                const float dt = (std::max)(drag_io.DeltaTime, 1.0f / 240.0f);
                plugin_switch_drag_velocity_ +=
                    (dx / dt - plugin_switch_drag_velocity_) * 0.45f;
            } else {
                const bool dragged = std::abs(plugin_switch_drag_px_) > Scaled(4.0f);
                const float flick = Scaled(900.0f);
                bool target_on = plugin.enabled;
                if (plugin_switch_drag_velocity_ > flick) {
                    target_on = true;
                } else if (plugin_switch_drag_velocity_ < -flick) {
                    target_on = false;
                } else if (dragged) {
                    target_on = plugin_switch_drag_px_ > 0.0f;
                } else {
                    target_on = !plugin.enabled;
                }
                if (target_on != plugin.enabled && toggle_allowed) SubmitPluginToggle(plugin);
                plugin_switch_drag_active_ = false;
                plugin_switch_drag_id_.clear();
                plugin_switch_drag_px_ = 0.0f;
                plugin_switch_drag_velocity_ = 0.0f;
            }
        }
        const bool pending = HasPendingMutation(plugin.id, Mutation::None);
        const ImGuiID switch_id = ImGui::GetID("enable-switch");
        const float switch_travel = (std::max)(1.0f, switch_size.x - switch_size.y * 0.5f);
        const float switch_drag_offset =
            (plugin_switch_drag_active_ && plugin_switch_drag_id_ == plugin.id)
            ? plugin_switch_drag_px_ / switch_travel : 0.0f;
        const float switch_target = (std::clamp)(
            (plugin.enabled ? 1.0f : 0.0f) + switch_drag_offset, 0.0f, 1.0f);
        const float switch_on = anomaly::glass::Animate(
            switch_id, switch_target, switch_drag_offset != 0.0f ? 40.0f : 15.0f);
        const float switch_press = anomaly::glass::Animate(
            switch_id ^ 0x9e3779b9U, toggle_held ? 1.0f : 0.0f, 22.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha,
            ImGui::GetStyle().Alpha * (toggle_allowed || pending ? 1.0f : 0.45f));
        anomaly::glass::DrawSwitch(draw_list, switch_position,
            Offset(switch_position, switch_size.x, switch_size.y), switch_on, switch_press,
            toggle_hovered && toggle_allowed, PlatformUiScale());
        ImGui::PopStyleVar();
        if (toggle_hovered && !toggle_allowed) {
            ImGui::SetTooltip("%s", PluginToggleDisabledReason(plugin).c_str());
        }

        ImGui::SetCursorScreenPos(Offset(origin, 0.0f, size.y));
        ImGui::PopID();
    }

    // Long-press peek: a larger copy of the card over a scrim, carrying the whole
    // description instead of the clipped line. The grid underneath never moves.
    void DrawPluginZoomOverlay(const anomaly::InstalledPluginView& plugin, const float grow) {
        const auto& theme = anomaly::PlatformUiTheme();
        ImDrawList* const list = ImGui::GetWindowDrawList();
        ImGuiWindow* const shell_window = ImGui::GetCurrentWindow()->RootWindow;
        const ImVec2 window_min = shell_window->Pos;
        const ImVec2 window_size = shell_window->Size;
        const ImVec2 window_max = Offset(window_min, window_size.x, window_size.y);
        const float eased = 1.0f - (1.0f - grow) * (1.0f - grow);
        list->PushClipRect(window_min, window_max, false);
        if (grow > 0.01f) {
            anomaly::glass::SurfaceOptions veil;
            veil.variant = anomaly::glass::Variant::Material;
            veil.rounding = Scaled(10.0f);
            veil.scale = PlatformUiScale();
            veil.shadow = false;
            veil.face_blur = 0.85f;
            veil.tint_strength = 0.10f;
            veil.minimum_alpha = 0.42f;
            veil.edge_feather = 26.0f;
            anomaly::glass::CaptureBackdrop(list, true);
            anomaly::glass::DrawSurface(list, window_min, window_max, veil);
        }
        list->AddRectFilled(window_min, window_max,
            IM_COL32(8, 12, 20, static_cast<int>(44.0f * eased)), Scaled(10.0f));
        list->PopClipRect();

        const float width = (std::min)(Scaled(460.0f), window_size.x - Scaled(32.0f));
        const float height = (std::min)(Scaled(230.0f), window_size.y - Scaled(32.0f));
        const ImVec2 to_min(std::round(window_min.x + (window_size.x - width) * 0.5f),
            std::round(window_min.y + (window_size.y - height) * 0.5f));
        const ImVec2 to_max = Offset(to_min, width, height);
        const bool has_from = plugin_press_rect_max_.x > plugin_press_rect_min_.x &&
            plugin_press_rect_max_.y > plugin_press_rect_min_.y;
        const ImVec2 from_min = has_from ? plugin_press_rect_min_ : to_min;
        const ImVec2 from_max = has_from ? plugin_press_rect_max_ : to_max;
        const ImVec2 min(from_min.x + (to_min.x - from_min.x) * eased,
            from_min.y + (to_min.y - from_min.y) * eased);
        const ImVec2 max(from_max.x + (to_max.x - from_max.x) * eased,
            from_max.y + (to_max.y - from_max.y) * eased);
        const float radius = Scaled(12.0f) + Scaled(4.0f) * eased;
        if (anomaly::glass::Active()) {
            anomaly::glass::DrawThumb(list, min, max, radius, PlatformUiScale(), false);
        } else {
            list->AddRectFilled(min, max,
                ImGui::ColorConvertFloat4ToU32(
                    ThemeColorWithAlpha(theme.child_background, 0.97f)), radius);
            list->AddRect(min, max,
                ImGui::ColorConvertFloat4ToU32(ThemeColorWithAlpha(theme.accent, 0.50f)),
                radius, 0, Scaled(1.2f));
        }

        list->PushClipRect(min, max, true);
        // The content rides with the growing frame and only fades in once the card
        // has taken shape, so it never appears early at its final position.
        const float content = ImClamp((eased - 0.55f) / 0.45f, 0.0f, 1.0f);
        const float content_drift = (1.0f - content) * Scaled(10.0f);
        const ImVec2 layout_min = Offset(min, 0.0f, content_drift);
        const float pad = Scaled(18.0f);
        const float icon_size = Scaled(44.0f) *
            (0.55f + 0.45f * (std::clamp)((max.y - min.y) / (std::max)(1.0f, height), 0.0f, 1.0f));
        DrawGenericPluginIcon(Offset(layout_min, pad, pad), icon_size);
        const float text_x = pad + icon_size + Scaled(12.0f);
        const float text_width = (std::max)(
            Scaled(40.0f), width - text_x - pad - Scaled(16.0f));
        const float name_px = ue5mem::PlatformUiBaseFontSize() * 1.35f + 4.0f;
        ImFont* name_font = ue5mem::PlatformUiFontForScale(
            PlatformUiScale() * (name_px / ue5mem::PlatformUiBaseFontSize()));
        if (name_font == nullptr) name_font = ImGui::GetFont();
        const std::string name = EllipsizeFont(name_font, Scaled(name_px),
            plugin.name.empty() ? plugin.id : plugin.name, text_width);
        list->AddText(name_font, Scaled(name_px), Offset(layout_min, text_x, pad),
            ImGui::ColorConvertFloat4ToU32(ThemeColorWithAlpha(theme.text, content)),
            name.c_str());

        const float base_font = ue5mem::PlatformUiBaseFontSize();
        ImFont* small_font = ue5mem::PlatformUiFontForScale(PlatformUiScale() * 1.02f);
        if (small_font == nullptr) small_font = ImGui::GetFont();
        const float small_size = Scaled(base_font * 1.02f + 4.0f);
        std::string metadata;
        if (!plugin.author.empty()) metadata = plugin.author;
        if (!plugin.version.empty()) {
            if (!metadata.empty()) metadata += "  ";
            metadata += "v" + plugin.version;
        }
        if (!metadata.empty()) {
            list->AddText(small_font, small_size,
                Offset(layout_min, text_x, pad + Scaled(22.0f)),
                ImGui::ColorConvertFloat4ToU32(
                    ThemeColorWithAlpha(theme.text_muted, content)), metadata.c_str());
        }

        const char* const about = Text(anomaly::MessageId::PluginsAbout);
        const float body_top = pad + icon_size + Scaled(16.0f);
        list->AddText(small_font, small_size, Offset(layout_min, pad, body_top),
            ImGui::ColorConvertFloat4ToU32(
                ThemeColorWithAlpha(theme.accent, 0.9f * content)), about);
        list->AddText(small_font, small_size,
            Offset(layout_min, pad, body_top + Scaled(18.0f)),
            ImGui::ColorConvertFloat4ToU32(ThemeColorWithAlpha(theme.text, content)),
            plugin.description.c_str(), nullptr, width - pad * 2.0f);
        list->PopClipRect();
    }

    // Page dots under the grid: fixed slots with one lit capsule that slides
    // between them. Clicking a slot jumps to that page.
    void DrawPluginPager(const int page_count, const ImVec2 origin, const float width,
        const float height, const float position) {
        plugin_pager_rect_ = ImRect();
        if (page_count <= 1) return;
        const auto& theme = anomaly::PlatformUiTheme();
        ImDrawList* const list = ImGui::GetWindowDrawList();
        const float gap = Scaled(9.0f);
        const float dot = Scaled(7.0f);
        const float active_width = Scaled(20.0f);
        const float slots_width = dot * static_cast<float>(page_count) +
            gap * static_cast<float>(page_count - 1);
        const float pill_width = slots_width + Scaled(26.0f) + (active_width - dot);
        const ImVec2 pill_min(origin.x + (width - pill_width) * 0.5f, origin.y);
        const ImVec2 pill_max = Offset(pill_min, pill_width, height);
        plugin_pager_rect_ = ImRect(pill_min, pill_max);
        list->AddRectFilled(pill_min, pill_max,
            ImGui::ColorConvertFloat4ToU32(
                ThemeColorWithAlpha(theme.child_background, 0.55f)),
            height * 0.5f);
        const float first = pill_min.x + Scaled(13.0f) + (active_width - dot) * 0.5f;
        const float eased = (std::clamp)(position, 0.0f,
            static_cast<float>(page_count - 1));
        plugin_pager_anim_ = eased;
        const float lit_x = first + eased * (dot + gap) - (active_width - dot) * 0.5f;
        const float slots_y = pill_min.y + (height - dot) * 0.5f;
        list->AddRectFilled(ImVec2(lit_x, slots_y), Offset(ImVec2(lit_x, slots_y),
            active_width, dot), ImGui::ColorConvertFloat4ToU32(ThemeColor(theme.accent)),
            dot * 0.5f);
        for (int index = 0; index < page_count; ++index) {
            const float slot_x = first + static_cast<float>(index) * (dot + gap);
            ImGui::SetCursorScreenPos(ImVec2(slot_x - Scaled(6.0f), slots_y - Scaled(4.0f)));
            ImGui::PushID(index);
            if (ImGui::InvisibleButton("page",
                    ImVec2(dot + Scaled(12.0f), dot + Scaled(8.0f)))) {
                plugin_page_ = index;
                plugin_zoom_id_.clear();
            }
            ImGui::PopID();
            if (index != plugin_page_) {
                list->AddRectFilled(ImVec2(slot_x, slots_y),
                    ImVec2(slot_x + dot, slots_y + dot),
                    ImGui::ColorConvertFloat4ToU32(
                        ThemeColorWithAlpha(theme.text_muted, 0.55f)),
                    dot * 0.5f);
            }
        }
    }

    // Three even columns, three rows at most. The list is paged rather than
    // scrolled: a held press that slides sideways turns the page, and the dots
    // under the grid show where the page sits.
    void DrawPluginTileGrid(const std::vector<anomaly::InstalledPluginView>& visible) {
        const float gap = Scaled(16.0f);
        const float minimum_width = Scaled(240.0f);
        const float pager_height = Scaled(26.0f);
        BeginShellBodyChild("PlatformPluginGrid", {}, false);
        const ImVec2 area = ImGui::GetContentRegionAvail();
        const int fitting = static_cast<int>((area.x + gap) / (minimum_width + gap));
        const int columns = (std::clamp)(fitting, 1, 3);
        const std::size_t per_page = static_cast<std::size_t>(columns) * 3u;
        const int page_count = (std::max)(1,
            static_cast<int>((visible.size() + per_page - 1) / per_page));
        plugin_page_ = (std::clamp)(plugin_page_, 0, page_count - 1);
        ImGuiIO& io = ImGui::GetIO();
        const float pitch = (std::max)(Scaled(80.0f), area.x) + Scaled(24.0f);
        {
            const ImGuiWindow* const shell = ImGui::GetCurrentWindow()->RootWindow;
            const ImRect strip(shell->Pos,
                ImVec2(shell->Pos.x + shell->Size.x, ImGui::GetWindowPos().y));
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                plugin_press_in_strip_ = strip.Contains(io.MouseClickedPos[0]);
            }
        }
        plugin_scroll_px_ = (std::clamp)(plugin_scroll_px_,
            -static_cast<float>(page_count - 1) * pitch, 0.0f);
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            plugin_press_started_at_ = 0.0;
            plugin_press_id_.clear();
            plugin_press_on_switch_ = false;
        }
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            plugin_press_panned_ = false;
        }
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            const ImVec2 press = io.MouseClickedPos[0];
            const bool inside_cards = plugin_card_bounds_.Contains(press);
            const bool over_pager = !plugin_pager_rect_.IsInverted() &&
                plugin_pager_rect_.Contains(press);
            const bool inside_grid = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
            plugin_reel_armed_ = !plugin_press_in_strip_ && inside_grid && inside_cards;
            // Only the padding outside the card block drags the shell, and only once
            // the pointer actually travels: a press that lands near the cards must
            // never be mistaken for a window grab.
            plugin_grid_drag_ = !plugin_press_in_strip_ && inside_grid &&
                !inside_cards && !over_pager && PointerOverShell();
            plugin_grid_drag_origin_ = press;
        }
        if (plugin_grid_drag_) {
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                plugin_grid_drag_ = false;
            } else {
                const ImVec2 travel(io.MousePos.x - plugin_grid_drag_origin_.x,
                    io.MousePos.y - plugin_grid_drag_origin_.y);
                if (travel.x * travel.x + travel.y * travel.y > Scaled(9.0f)) {
                    DragShellWindow(ImGui::GetCurrentWindow()->RootWindow);
                }
            }
        }
        const bool tracking = plugin_reel_armed_ && plugin_zoom_id_.empty() &&
            ImGui::IsMouseDown(ImGuiMouseButton_Left) && io.MouseDownDuration[0] > 0.12;
        if (tracking &&
            std::abs(plugin_scroll_px_ - plugin_press_scroll_) > Scaled(6.0f)) {
            // Once this press has panned the reel it is a drag, not a hold: the
            // peek must stay suppressed until the button is released.
            plugin_press_panned_ = true;
        }
        if (tracking) {
            plugin_scroll_px_ += io.MouseDelta.x;
            plugin_scroll_px_ = (std::clamp)(plugin_scroll_px_,
                -static_cast<float>(page_count - 1) * pitch, 0.0f);
            const float dt = (std::max)(io.DeltaTime, 1.0f / 240.0f);
            const float instant = io.MouseDelta.x / dt;
            plugin_scroll_velocity_ += (instant - plugin_scroll_velocity_) * 0.45f;
        } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            plugin_scroll_velocity_ *= 0.55f;
            if (std::abs(plugin_scroll_velocity_) < 8.0f) plugin_scroll_velocity_ = 0.0f;
        }
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            plugin_reel_armed_ = false;
            const float page_position = -plugin_scroll_px_ / pitch;
            const float flick = Scaled(900.0f);
            float target = page_position;
            if (plugin_scroll_velocity_ < -flick) {
                target = std::ceil(page_position + 0.0001f);
            } else if (plugin_scroll_velocity_ > flick) {
                target = std::floor(page_position - 0.0001f);
            } else {
                target = std::round(page_position);
            }
            plugin_page_ = (std::clamp)(static_cast<int>(target), 0, page_count - 1);
        }
        const float rest = -static_cast<float>(plugin_page_) * pitch;
        if (!tracking && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            const float step = 1.0f - std::exp(-12.0f * io.DeltaTime);
            plugin_scroll_px_ += (rest - plugin_scroll_px_) * step;
            if (std::abs(rest - plugin_scroll_px_) < 0.4f) plugin_scroll_px_ = rest;
        }
        const std::size_t page_items = (std::min)(per_page, visible.size());
        const std::size_t rows = (std::max)(std::size_t{1},
            (page_items + static_cast<std::size_t>(columns) - 1) /
                static_cast<std::size_t>(columns));
        const ImGuiWindow* const root = ImGui::GetCurrentWindow()->RootWindow;
        const float nav_top = root->Pos.y + root->Size.y -
            Scaled(kTabBarBottomMargin) - Scaled(kTabBarItemHeight);
        const float child_bottom = ImGui::GetWindowPos().y + ImGui::GetWindowSize().y -
            ImGui::GetStyle().WindowPadding.y;
        const float grid_limit = (std::min)(child_bottom, nav_top) - Scaled(28.0f);
        const float grid_height = (std::max)(Scaled(120.0f),
            grid_limit - ImGui::GetCursorScreenPos().y - pager_height);
        const float width = (area.x - gap * static_cast<float>(columns - 1)) /
            static_cast<float>(columns);
        const float height = (std::clamp)(
            (grid_height - gap * static_cast<float>(rows - 1)) / static_cast<float>(rows),
            Scaled(110.0f), Scaled(200.0f));
        const ImVec2 tile((std::max)(minimum_width, width), height);
        const ImVec2 start = ImGui::GetCursorScreenPos();
        const float pitch_y = tile.y + gap;

        // Precompute per-frame tile metrics and fonts once for the entire visible grid.
        const auto& theme = anomaly::PlatformUiTheme();
        const float ui_scale = PlatformUiScale();
        const float base_font = ue5mem::PlatformUiBaseFontSize();
        constexpr float kPluginTypeBoost = 4.0f;
        constexpr float kBodyScale = 0.82f;
        PluginTileFrameMetrics metrics;
        metrics.scale_factor = (std::clamp)(tile.y / Scaled(kPluginTileHeight), 1.0f, 2.4f);
        metrics.icon_scale = 1.0f + (metrics.scale_factor - 1.0f) * 0.55f;
        metrics.switch_scale = 1.0f + (metrics.scale_factor - 1.0f) * 0.35f;
        metrics.pad = Scaled(10.0f) * (1.0f + (metrics.scale_factor - 1.0f) * 0.45f);
        metrics.switch_size = ImVec2(
            Scaled(38.0f) * metrics.switch_scale, Scaled(22.0f) * metrics.switch_scale);
        metrics.star_size = Scaled(15.0f);
        metrics.rounding = Scaled(12.0f) * (std::min)(1.0f, metrics.scale_factor * 0.75f);
        metrics.icon_size = Scaled(30.0f) * metrics.icon_scale;
        const float name_px = base_font + kPluginTypeBoost;
        const float small_px = base_font * kBodyScale + kPluginTypeBoost;
        metrics.name_size = Scaled(name_px);
        metrics.small_size = Scaled(small_px);
        metrics.glyph_font = ue5mem::PlatformUiFontForScale(
            ui_scale * (metrics.star_size / base_font));
        if (metrics.glyph_font == nullptr) metrics.glyph_font = ImGui::GetFont();
        metrics.name_font = ue5mem::PlatformUiFontForScale(ui_scale * (name_px / base_font));
        if (metrics.name_font == nullptr) metrics.name_font = ImGui::GetFont();
        metrics.small_font = ue5mem::PlatformUiFontForScale(ui_scale * (small_px / base_font));
        if (metrics.small_font == nullptr) metrics.small_font = ImGui::GetFont();
        metrics.glass_active = anomaly::glass::Active();
        metrics.dark_appearance = anomaly::glass::DarkAppearance();
        metrics.glass_frost_color = ImGui::ColorConvertFloat4ToU32(ThemeColorWithAlpha(
            theme.child_background, metrics.dark_appearance ? 0.16f : 0.30f));

        const std::uint64_t snapshot_rev = model_.Snapshot().revision;
        if (tile_text_cache_revision_ != snapshot_rev ||
            std::abs(tile_text_cache_name_size_ - metrics.name_size) > 0.01f ||
            std::abs(tile_text_cache_small_size_ - metrics.small_size) > 0.01f) {
            tile_text_cache_.clear();
            tile_text_cache_revision_ = snapshot_rev;
            tile_text_cache_name_size_ = metrics.name_size;
            tile_text_cache_small_size_ = metrics.small_size;
        }

        if (metrics.glass_active) {
            // Capture once and emit every visible card's glass backing consecutively so
            // BoundFrameCaptures reuses the glass pipeline state across cards and elides
            // redundant ResetRenderState callbacks between tiles.
            ImDrawList* const grid_draw_list = ImGui::GetWindowDrawList();
            anomaly::glass::CaptureBackdrop(grid_draw_list, true, false);
            anomaly::glass::SurfaceOptions surface_options;
            surface_options.variant = anomaly::glass::Variant::Regular;
            surface_options.rounding = metrics.rounding;
            surface_options.scale = ui_scale;
            surface_options.shadow = false;
            surface_options.tint_strength = metrics.dark_appearance ? 0.30f : 0.16f;
            for (int page = 0; page < page_count; ++page) {
                const float page_x = static_cast<float>(page) * pitch + plugin_scroll_px_;
                if (page_x + area.x < -Scaled(4.0f) || page_x > area.x + Scaled(4.0f)) continue;
                const std::size_t page_first = static_cast<std::size_t>(page) * per_page;
                const std::size_t page_last = (std::min)(visible.size(), page_first + per_page);
                for (std::size_t index = page_first; index < page_last; ++index) {
                    const std::size_t slot = index - page_first;
                    const std::size_t column = slot % static_cast<std::size_t>(columns);
                    const std::size_t row = slot / static_cast<std::size_t>(columns);
                    const ImVec2 tile_origin = Offset(start,
                        page_x + static_cast<float>(column) * (tile.x + gap),
                        static_cast<float>(row) * pitch_y);
                    anomaly::glass::DrawSurface(grid_draw_list, tile_origin,
                        Offset(tile_origin, tile.x, tile.y), surface_options);
                }
            }
        }

        ImGui::SetCursorScreenPos(start);
        ImGui::InvisibleButton("##plugin-reel-surface",
            ImVec2((std::max)(area.x, Scaled(1.0f)),
                (std::max)(Scaled(1.0f), static_cast<float>(rows) * pitch_y - gap)));
        for (int page = 0; page < page_count; ++page) {
            const float page_x = static_cast<float>(page) * pitch + plugin_scroll_px_;
            if (page_x + area.x < -Scaled(4.0f) || page_x > area.x + Scaled(4.0f)) continue;
            const std::size_t page_first = static_cast<std::size_t>(page) * per_page;
            const std::size_t page_last = (std::min)(visible.size(), page_first + per_page);
            for (std::size_t index = page_first; index < page_last; ++index) {
                const std::size_t slot = index - page_first;
                const std::size_t column = slot % static_cast<std::size_t>(columns);
                const std::size_t row = slot / static_cast<std::size_t>(columns);
                ImGui::SetCursorScreenPos(Offset(start,
                    page_x + static_cast<float>(column) * (tile.x + gap),
                    static_cast<float>(row) * pitch_y));
                DrawPluginTile(visible[index], tile, metrics);
            }
        }
        const float grid_bottom = static_cast<float>(rows) * pitch_y - gap;
        const ImVec2 pager_origin = Offset(start, 0.0f, grid_bottom + Scaled(10.0f));
        ImGui::SetCursorScreenPos(pager_origin);
        ImGui::Dummy(ImVec2(1.0f, 1.0f));
        const float pager_position = (std::clamp)(-plugin_scroll_px_ / pitch, 0.0f,
            static_cast<float>(page_count - 1));
        DrawPluginPager(page_count, pager_origin, area.x, pager_height, pager_position);
        if (!plugin_zoom_id_.empty()) {
            // Releasing the press keeps the overlay drawn while the card shrinks
            // back into its slot; the id is only dropped once the shrink ends.
            const bool closing = !ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
                ImGui::IsKeyPressed(ImGuiKey_Escape, false);
            plugin_zoom_grow_ = anomaly::glass::Animate(
                ImGui::GetID("##plugin-zoom-grow"), closing ? 0.0f : 1.0f,
                closing ? 11.0f : 9.0f);
            const auto* zoomed = model_.Snapshot().FindPlugin(plugin_zoom_id_);
            if (zoomed != nullptr) {
                DrawPluginZoomOverlay(*zoomed, plugin_zoom_grow_);
            }
            if (zoomed == nullptr || (closing && plugin_zoom_grow_ <= 0.01f)) {
                plugin_zoom_id_.clear();
                plugin_press_started_at_ = 0.0;
                plugin_zoom_grow_ = 0.0f;
            }
        } else {
            plugin_zoom_grow_ = anomaly::glass::Animate(
                ImGui::GetID("##plugin-zoom-grow"), 0.0f, 11.0f);
        }
        plugin_card_bounds_ = plugin_card_bounds_next_;
        plugin_card_bounds_next_ = ImRect();
        EndShellBodyChild();
    }

    void DrawPluginContextMenu(const anomaly::InstalledPluginView& plugin) {
        if (!ImGui::BeginPopup("Platform plugin context")) return;
        const bool frozen = HasPendingMutation(plugin.id, Mutation::None);
        const auto* repository_plugin = RepositoryPlugin(plugin.id);
        const auto* repository_operation = RepositoryOperation(plugin.id);
        const bool repository_removed = repository_operation != nullptr &&
            repository_operation->kind == anomaly::RepositoryOperationKind::Uninstall &&
            repository_operation->state == anomaly::RepositoryOperationState::Succeeded;
        const bool repository_pending = repository_operation != nullptr &&
            repository_operation->state != anomaly::RepositoryOperationState::Succeeded &&
            repository_operation->state != anomaly::RepositoryOperationState::Failed &&
            repository_operation->state != anomaly::RepositoryOperationState::Cancelled;
        const auto submit_visibility = [this, &plugin] {
            Intent intent = model_.NewIntent(
                anomaly::PlatformUiIntentKind::SetPluginVisible, plugin.id, Mutation::SetVisible);
            intent.bool_value = !plugin.visible;
            SubmitIntent(std::move(intent));
        };
        if (plugin.UiState() == anomaly::PlatformUiPluginState::Active &&
            plugin.visibility_control) {
            if (ImGui::MenuItem(Text(plugin.visible ? anomaly::MessageId::CommonHide
                                                   : anomaly::MessageId::CommonOpen),
                    nullptr, false, !frozen)) {
                submit_visibility();
            }
            if (frozen) DrawTooltip(Text(anomaly::MessageId::OperationInProgress));
        }

        const bool toggle_allowed = PluginToggleAllowed(plugin);
        if (ImGui::MenuItem(Text(plugin.enabled ? anomaly::MessageId::CommonDisable
                                               : anomaly::MessageId::CommonEnable),
                nullptr, false, toggle_allowed)) {
            SubmitPluginToggle(plugin);
        }
        if (!toggle_allowed) {
            const std::string reason = PluginToggleDisabledReason(plugin);
            DrawTooltip(reason.c_str());
        }

        if (plugin.has_runtime_view) {
            if (ImGui::MenuItem(Text(anomaly::MessageId::CommonReload),
                    nullptr, false, !frozen)) {
                SubmitIntent(model_.NewIntent(
                    anomaly::PlatformUiIntentKind::ReloadPlugin, plugin.id, Mutation::Reload));
            }
            if (frozen) DrawTooltip(Text(anomaly::MessageId::OperationInProgress));
        }

        ImGui::Separator();
        const bool favorite = IsPluginFavorite(plugin);
        if (ImGui::MenuItem(Text(favorite ? anomaly::MessageId::PluginsRemoveFavorite
                                         : anomaly::MessageId::PluginsAddFavorite))) {
            TogglePluginFavorite(plugin);
        }

        if (repository_plugin != nullptr && !repository_removed) {
            ImGui::Separator();
            if (ImGui::MenuItem(Text(anomaly::MessageId::CommonUninstall),
                    nullptr, false, !repository_pending)) {
                RequestRepositoryUninstall(plugin.id,
                    plugin.name.empty() ? plugin.id : plugin.name);
            }
            if (repository_pending) {
                DrawTooltip(Text(anomaly::MessageId::OperationInProgress));
            }
        }

        if (developer_mode_) {
            ImGui::Separator();
            if (ImGui::MenuItem(Text(anomaly::MessageId::PluginsOpenDeveloperDetails))) {
                OpenDeveloperPlugin(plugin.id);
            }
            if (ImGui::MenuItem(Text(anomaly::MessageId::PluginsViewLogs))) {
                OpenPluginLogs(plugin.id);
            }
            if (ImGui::MenuItem(Text(anomaly::MessageId::PluginsCopyId))) {
                ImGui::SetClipboardText(plugin.id.c_str());
                status_ = Text(anomaly::MessageId::PluginsIdCopied);
                status_failure_ = false;
            }
        }
        ImGui::EndPopup();
    }

    [[nodiscard]] bool ShowPluginReloadAction(
        const anomaly::InstalledPluginView& plugin) const {
        const auto state = plugin.UiState();
        // Lifecycle snapshots can temporarily lose the runtime view or report
        // Stopping. Keep the reload slot until the operation settles.
        const bool pending = HasPendingMutation(plugin.id, Mutation::None);
        return (plugin.has_runtime_view || pending) &&
            (state != anomaly::PlatformUiPluginState::Stopping || pending) &&
            state != anomaly::PlatformUiPluginState::Faulted;
    }

    [[nodiscard]] float PluginPublicActionsWidth(
        const anomaly::InstalledPluginView& plugin,
        const bool compact_secondary) const {
        const auto state = plugin.UiState();
        const bool can_open = state == anomaly::PlatformUiPluginState::Active &&
            plugin.visibility_control;
        const char* primary_label = can_open
            ? Text(plugin.visible ? anomaly::MessageId::CommonHide
                                  : anomaly::MessageId::CommonOpen)
            : state == anomaly::PlatformUiPluginState::Disabled
                ? Text(anomaly::MessageId::CommonEnable)
            : state == anomaly::PlatformUiPluginState::Faulted
                ? Text(anomaly::MessageId::CommonReload)
            : state == anomaly::PlatformUiPluginState::DependencyBlocked
                ? Text(anomaly::MessageId::PluginsViewStatus)
                : Text(anomaly::MessageId::CommonDisable);
        // The favorite toggle leads the action row, immediately left of the
        // primary start/enable action.
        float width = Scaled(kPluginFavoriteButtonWidth) + Scaled(kPluginActionGap) +
            std::max(Scaled(74.0f), ImGui::CalcTextSize(primary_label).x + Scaled(38.0f));
        const bool show_reload = ShowPluginReloadAction(plugin);
        if (show_reload) width += Scaled(compact_secondary ? 36.0f : 82.0f);
        const auto* repository_plugin = RepositoryPlugin(plugin.id);
        const auto* repository_operation = RepositoryOperation(plugin.id);
        const bool repository_removed = repository_operation != nullptr &&
            repository_operation->kind == anomaly::RepositoryOperationKind::Uninstall &&
            repository_operation->state == anomaly::RepositoryOperationState::Succeeded;
        if (developer_mode_ || (repository_plugin != nullptr && !repository_removed)) {
            width += Scaled(34.0f);
        }
        // The render path adds each scaled gap separately; round the allocation
        // up so float rounding cannot make the last button fail its fit check.
        return std::ceil(width);
    }

    void DrawPluginPublicDetail(const anomaly::InstalledPluginView& plugin) {
        ImGui::PushID(plugin.id.c_str());
        const float available_width = ImGui::GetContentRegionAvail().x;
        const float icon_size = Scaled(IsCompact() ? 44.0f : 56.0f);
        const float inset = Scaled(IsCompact() ? 12.0f : 16.0f);
        const float title_x = inset + icon_size + Scaled(12.0f);
        const float full_actions_width = PluginPublicActionsWidth(plugin, false);
        const float minimum_identity_width = PluginStateBadgeWidth(plugin.UiState()) +
            Scaled(IsCompact() ? 64.0f : 88.0f);
        const bool compact_actions = available_width < title_x + full_actions_width +
            minimum_identity_width + inset;
        const float actions_width = compact_actions
            ? PluginPublicActionsWidth(plugin, true) : full_actions_width;
        const bool stack_actions = available_width < title_x + actions_width +
            minimum_identity_width + inset;
        const float height = Scaled(stack_actions
            ? (IsCompact() ? 118.0f : 132.0f)
            : (IsCompact() ? 84.0f : 96.0f));
        ImGui::PushStyleColor(ImGuiCol_ChildBg,
            ThemeColor(anomaly::PlatformUiTheme().panel_background));
        ImGui::BeginChild("PlatformPluginDetailHeader", ImVec2(0.0f, height), false,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        const ImVec2 origin = ImGui::GetWindowPos();
        const ImVec2 size = ImGui::GetWindowSize();
        DrawGenericPluginIcon(Offset(origin, inset,
            stack_actions ? inset : (height - icon_size) * 0.5f), icon_size);
        const float identity_width = std::max(
            Scaled(80.0f), size.x - title_x -
                (stack_actions ? inset : actions_width + inset + Scaled(12.0f)));
        const float name_width = std::max(Scaled(20.0f),
            identity_width - PluginStateBadgeWidth(plugin.UiState()) - Scaled(8.0f));
        const std::string name = Ellipsize(
            plugin.name.empty() ? plugin.id : plugin.name, name_width);
        ImGui::SetCursorScreenPos(Offset(
            origin, title_x, Scaled(IsCompact() ? 17.0f : 20.0f)));
        ImGui::SetWindowFontScale(1.15f);
        ImGui::TextUnformatted(name.c_str());
        ImGui::SetWindowFontScale(1.0f);
        // Centring the pill on the name line box keeps its text on the same
        // baseline as the label; hanging it from the bottom edge left it high.
        const ImVec2 name_rect_min = ImGui::GetItemRectMin();
        const ImVec2 name_rect_max = ImGui::GetItemRectMax();
        DrawPluginStateBadge(ImVec2(name_rect_max.x + Scaled(8.0f),
            (name_rect_min.y + name_rect_max.y) * 0.5f -
                PluginStateBadgeHeight() * 0.5f),
            plugin.UiState());
        if (!plugin.author.empty() || !plugin.version.empty()) {
            std::string metadata = plugin.author;
            if (!plugin.version.empty()) {
                if (!metadata.empty()) metadata += "  ";
                metadata += "v" + plugin.version;
            }
            ImGui::SetCursorScreenPos(Offset(
                origin, title_x, Scaled(IsCompact() ? 43.0f : 49.0f)));
            ImGui::TextDisabled("%s", metadata.c_str());
        }
        const ImVec2 actions_origin = stack_actions
            ? Offset(origin, title_x, Scaled(IsCompact() ? 76.0f : 86.0f))
            : Offset(origin, size.x - actions_width - inset,
                Scaled(IsCompact() ? 16.0f : 33.0f));
        DrawPluginPublicActions(plugin, actions_origin,
            stack_actions ? size.x - title_x - inset : actions_width,
            compact_actions && !stack_actions);
        ImGui::GetWindowDrawList()->AddLine(
            Offset(origin, inset, size.y - 1.0f), Offset(origin, size.x - inset, size.y - 1.0f),
            ImGui::GetColorU32(InkColor(0.08f)));
        ImGui::EndChild();
        ImGui::PopStyleColor();

        const float body_padding = Scaled(IsCompact() ? 12.0f : 16.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(body_padding, body_padding));
        ImGui::BeginChild("PlatformPluginDetailBody", ImVec2(0.0f, 0.0f),
            ImGuiChildFlags_AlwaysUseWindowPadding);
        ImGui::TextUnformatted(Text(anomaly::MessageId::PluginsAbout));
        ImGui::Separator();
        ImGui::Spacing();
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() +
            std::min(Scaled(620.0f), ImGui::GetContentRegionAvail().x));
        ImGui::TextDisabled("%s", plugin.description.empty()
            ? Text(anomaly::MessageId::PluginsNoIntroduction)
            : plugin.description.c_str());
        ImGui::PopTextWrapPos();
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopID();
    }

    void DrawPluginPublicActions(const anomaly::InstalledPluginView& plugin,
        const ImVec2 origin, const float available, const bool compact_secondary) {
        const bool frozen = HasPendingMutation(plugin.id, Mutation::None);
        // Pending work blocks input without flashing both buttons at disabled alpha.
        ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha,
            frozen ? 1.0f : ImGui::GetStyle().DisabledAlpha);
        const auto* repository_plugin = RepositoryPlugin(plugin.id);
        const auto* repository_operation = RepositoryOperation(plugin.id);
        const bool repository_removed = repository_operation != nullptr &&
            repository_operation->kind == anomaly::RepositoryOperationKind::Uninstall &&
            repository_operation->state == anomaly::RepositoryOperationState::Succeeded;
        const bool repository_pending = repository_operation != nullptr &&
            repository_operation->state != anomaly::RepositoryOperationState::Succeeded &&
            repository_operation->state != anomaly::RepositoryOperationState::Failed &&
            repository_operation->state != anomaly::RepositoryOperationState::Cancelled;
        const auto state = plugin.UiState();
        const auto submit_visibility = [this, &plugin] {
            Intent intent = model_.NewIntent(
                anomaly::PlatformUiIntentKind::SetPluginVisible, plugin.id, Mutation::SetVisible);
            intent.bool_value = !plugin.visible;
            SubmitIntent(std::move(intent));
        };
        const auto submit_reload = [this, &plugin] {
            SubmitIntent(model_.NewIntent(
                anomaly::PlatformUiIntentKind::ReloadPlugin, plugin.id, Mutation::Reload));
        };
        const bool can_open = state == anomaly::PlatformUiPluginState::Active && plugin.visibility_control;
        const char* primary_label = can_open
            ? Text(plugin.visible ? anomaly::MessageId::CommonHide
                                  : anomaly::MessageId::CommonOpen)
            : state == anomaly::PlatformUiPluginState::Disabled
                ? Text(anomaly::MessageId::CommonEnable)
            : state == anomaly::PlatformUiPluginState::Faulted
                ? Text(anomaly::MessageId::CommonReload)
            : state == anomaly::PlatformUiPluginState::DependencyBlocked
                ? Text(anomaly::MessageId::PluginsViewStatus)
                : Text(anomaly::MessageId::CommonDisable);
        const ShellGlyph primary_glyph = can_open ? (plugin.visible ? ShellGlyph::EyeOff : ShellGlyph::Eye)
            : state == anomaly::PlatformUiPluginState::Disabled ? ShellGlyph::Play
            : state == anomaly::PlatformUiPluginState::Faulted ? ShellGlyph::Refresh
            : state == anomaly::PlatformUiPluginState::DependencyBlocked ? ShellGlyph::Info
            : ShellGlyph::Stop;
        const bool primary_allowed = can_open ? !frozen
            : state == anomaly::PlatformUiPluginState::Faulted
                ? !frozen && plugin.has_runtime_view
            : state == anomaly::PlatformUiPluginState::DependencyBlocked
                ? true
                : PluginToggleAllowed(plugin);
        const float primary_width = std::max(
            Scaled(74.0f), ImGui::CalcTextSize(primary_label).x + Scaled(38.0f));
        const float favorite_width = Scaled(kPluginFavoriteButtonWidth);
        const float favorite_gap = Scaled(kPluginActionGap);
        const float favorite_block = favorite_width + favorite_gap;
        ImGui::SetCursorScreenPos(origin);
        const bool favorite = IsPluginFavorite(plugin);
        if (DrawFavoriteToggle("detail-favorite", favorite)) {
            TogglePluginFavorite(plugin);
        }
        ImGui::SetCursorScreenPos(Offset(origin, favorite_block, 0.0f));
        if (DrawShellCommandButton("detail-primary", primary_label, primary_glyph, true,
                primary_allowed, ImVec2(primary_width, Scaled(30.0f)))) {
            if (can_open) submit_visibility();
            else if (state == anomaly::PlatformUiPluginState::Faulted) submit_reload();
            else if (state == anomaly::PlatformUiPluginState::DependencyBlocked) OpenDeveloperPlugin(plugin.id);
            else if (PluginToggleAllowed(plugin)) {
                SubmitPluginToggle(plugin);
            }
        }
        if (!primary_allowed) DrawTooltip(
            frozen ? Text(anomaly::MessageId::OperationInProgress)
                   : PluginToggleDisabledReason(plugin).c_str());
        const bool show_reload = ShowPluginReloadAction(plugin);
        const bool reload_allowed = !frozen && plugin.has_runtime_view;
        const float reload_width = Scaled(compact_secondary ? 30.0f : 76.0f);
        if (show_reload &&
            favorite_block + primary_width + Scaled(6.0f) + reload_width <= available) {
            ImGui::SameLine(0.0f, Scaled(6.0f));
            const bool reload_pressed = compact_secondary
                ? DrawShellIconButton("detail-reload", ShellGlyph::Refresh,
                    Text(anomaly::MessageId::CommonReload), reload_allowed)
                : DrawShellCommandButton("detail-reload",
                    Text(anomaly::MessageId::CommonReload), ShellGlyph::Refresh, false,
                    reload_allowed, ImVec2(reload_width, Scaled(30.0f)));
            if (reload_pressed) {
                submit_reload();
            }
        }
        const bool show_uninstall = repository_plugin != nullptr && !repository_removed;
        const bool show_more = developer_mode_ || show_uninstall;
        const float used_width = favorite_block + primary_width +
            (show_reload ? Scaled(6.0f) + reload_width : 0.0f);
        if (show_more && used_width + Scaled(34.0f) <= available) {
            ImGui::SameLine(0.0f, Scaled(4.0f));
            if (DrawShellIconButton("detail-menu", ShellGlyph::More,
                    Text(anomaly::MessageId::PluginsMoreActions))) {
                ImGui::OpenPopup("Platform plugin actions");
            }
        }
        if (show_more) {
            if (ImGui::BeginPopup("Platform plugin actions")) {
                if (show_uninstall) {
                    if (ImGui::MenuItem(Text(anomaly::MessageId::CommonUninstall),
                            nullptr, false, !repository_pending)) {
                        RequestRepositoryUninstall(plugin.id,
                            plugin.name.empty() ? plugin.id : plugin.name);
                    }
                    if (repository_pending) {
                        DrawTooltip(Text(anomaly::MessageId::OperationInProgress));
                    }
                }
                if (developer_mode_) {
                    if (show_uninstall) ImGui::Separator();
                    if (ImGui::MenuItem(Text(anomaly::MessageId::PluginsOpenDeveloperDetails))) {
                        OpenDeveloperPlugin(plugin.id);
                    }
                    if (ImGui::MenuItem(Text(anomaly::MessageId::PluginsViewLogs))) {
                        OpenPluginLogs(plugin.id);
                    }
                    if (ImGui::MenuItem(Text(anomaly::MessageId::PluginsCopyId))) {
                        ImGui::SetClipboardText(plugin.id.c_str());
                        status_ = Text(anomaly::MessageId::PluginsIdCopied);
                        status_failure_ = false;
                    }
                }
                ImGui::EndPopup();
            }
        }
        if (frozen) DrawTooltip(Text(anomaly::MessageId::OperationInProgress));
        ImGui::PopStyleVar();
    }

    void OpenDeveloperPlugin(const std::string_view plugin_id) {
        model_.State().selected_plugin_id = std::string(plugin_id);
        model_.State().route = Route::Diagnostics;
        model_.State().diagnostics_tab = DiagnosticTab::Developer;
        developer_panel_ = DeveloperPanel::Plugins;
        developer_plugin_tab_ = DeveloperPluginTab::Overview;
        compact_plugin_detail_ = false;
        compact_plugin_detail_pending_id_.clear();
    }

    void DrawNteFeatureMatrix() {
        const auto& compatibility = model_.Snapshot().nte_compatibility;
        ImGui::TextUnformatted(Text(anomaly::MessageId::PluginsFeatureMatrix));
        if (compatibility.features.empty()) {
            ImGui::TextDisabled("%s", Text(anomaly::MessageId::PluginsFeatureProviderMissing));
        } else {
            const int columns = IsCompact() ? 3 : 4;
            if (ImGui::BeginTable("PlatformNteFeatures", columns,
                    ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonFeature),
                    ImGuiTableColumnFlags_WidthStretch, 1.0f);
                ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonAvailability),
                    ImGuiTableColumnFlags_WidthFixed, 96.0f);
                ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonValidation),
                    ImGuiTableColumnFlags_WidthFixed, 88.0f);
                if (!IsCompact()) {
                    ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonReason),
                        ImGuiTableColumnFlags_WidthStretch, 1.2f);
                }
                ImGui::TableHeadersRow();
                for (const auto& feature : compatibility.features) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(feature.id.c_str());
                    ImGui::TableNextColumn();
                    ImGui::TextColored(feature.available ? SuccessColor() : WarningColor(),
                        "%s", Text(feature.available ? anomaly::MessageId::PluginsTabAvailable
                                                     : anomaly::MessageId::CommonUnavailable));
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(Text(feature.validated
                        ? anomaly::MessageId::PluginsValidated
                        : anomaly::MessageId::PluginsMissing));
                    if (!IsCompact()) {
                        ImGui::TableNextColumn();
                        ImGui::TextWrapped("%s", feature.reason.empty() ? "-" : feature.reason.c_str());
                    }
                }
                ImGui::EndTable();
            }
        }
        ImGui::Spacing();
        ImGui::TextUnformatted(Text(anomaly::MessageId::PluginsPublishedServices));
        if (compatibility.services.empty()) {
            ImGui::TextDisabled("%s", Text(anomaly::MessageId::PluginsNoPublishedServices));
        } else {
            for (const auto& service : compatibility.services) {
                ImGui::Separator();
                ImGui::TextUnformatted(service.id.c_str());
                ImGui::SameLine();
                ImGui::TextDisabled("v%u", service.version);
            }
        }
    }

    void DrawNteBuildPanel() {
        const auto& compatibility = model_.Snapshot().nte_compatibility;
        ImGui::TextUnformatted(Text(anomaly::MessageId::PluginsBuildDetails));
        if (ImGui::BeginTable("PlatformNteBuild", 2,
                ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
            const auto row = [this](const char* label, const std::string& value) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextDisabled("%s", label);
                ImGui::TableNextColumn();
                ImGui::TextWrapped("%s", value.empty()
                    ? Text(anomaly::MessageId::CommonUnavailable) : value.c_str());
            };
            row(Text(anomaly::MessageId::PluginsBuildId), compatibility.build_id);
            row(Text(anomaly::MessageId::PluginsProfileSource), compatibility.profile_source);
            row(Text(anomaly::MessageId::PluginsProfileHash), compatibility.profile_hash);
            row(Text(anomaly::MessageId::PluginsResolverReason), compatibility.reason);
            ImGui::EndTable();
        }
    }

    void DrawDiagnosticsShell() {
        if (!developer_mode_ && model_.State().diagnostics_tab == DiagnosticTab::Developer) {
            model_.State().diagnostics_tab = DiagnosticTab::Overview;
        }
        DrawShellPageHeader(Text(anomaly::MessageId::ShellRouteDiagnostics), {},
            [](const ImVec2&, const ImVec2&) {});
        ImGui::BeginChild("PlatformDiagnosticsRoute", ImVec2(0.0f, 0.0f), false,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        DrawDiagnosticTabs();
        switch (model_.State().diagnostics_tab) {
        case DiagnosticTab::Overview: DrawDiagnosticsOverviewShell(); break;
        case DiagnosticTab::PluginPerformance: DrawPerformanceShell(); break;
        case DiagnosticTab::Logs: DrawLogsShell(); break;
        case DiagnosticTab::Developer: DrawDeveloperShell(); break;
        }
        ImGui::EndChild();
    }

    void DrawDiagnosticTabs() {
        ImGui::BeginChild("PlatformDiagnosticTabs", ImVec2(0.0f, Scaled(54.0f)), false,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        const std::array<const char*, 4> labels{
            DiagnosticTabLabel(DiagnosticTab::Overview),
            DiagnosticTabLabel(DiagnosticTab::PluginPerformance),
            DiagnosticTabLabel(DiagnosticTab::Logs),
            DiagnosticTabLabel(DiagnosticTab::Developer)};
        const std::span<const char* const> shown(
            labels.data(), developer_mode_ ? labels.size() : labels.size() - 1);
        ImGui::SetCursorPos(ImVec2(Scaled(IsCompact() ? 4.0f : 8.0f), Scaled(6.0f)));
        int selected = static_cast<int>(model_.State().diagnostics_tab);
        anomaly::glass::SegmentedOptions options;
        options.height = 40.0f;
        options.scale = PlatformUiScale();
        options.padding_x = IsCompact() ? 10.0f : 16.0f;
        if (anomaly::glass::SegmentedControl("diagnostic-tabs", shown, selected, options)) {
            model_.State().diagnostics_tab = static_cast<DiagnosticTab>(selected);
        }
        ImGui::EndChild();
    }

    void DrawDiagnosticsOverviewShell() {
        const auto& snapshot = model_.Snapshot();
        BeginShellBodyChild("PlatformDiagnosticsOverview", {}, true);
        const int summary_columns = IsCompact() ? 2 : 4;
        if (ImGui::BeginTable("PlatformDiagnosticsSummary", summary_columns,
                ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
            const auto summary = [](const char* label, const std::string& value) {
                ImGui::TableNextColumn();
                ImGui::TextDisabled("%s", label);
                ImGui::TextUnformatted(value.c_str());
            };
            summary(Text(anomaly::MessageId::DiagnosticsRuntime),
                snapshot.diagnostics.runtime_version.empty()
                    ? std::string{Text(anomaly::MessageId::CommonUnavailable)}
                    : snapshot.diagnostics.runtime_version);
            summary(Text(anomaly::MessageId::DiagnosticsProcess),
                "PID " + std::to_string(snapshot.diagnostics.process_id));
            summary(Text(anomaly::MessageId::DiagnosticsInstalledRunningIssues),
                std::to_string(snapshot.runtime_summary.installed) +
                " / " + std::to_string(snapshot.runtime_summary.running) +
                " / " + std::to_string(snapshot.runtime_summary.issues));
            ImGui::EndTable();
        }
        ImGui::Spacing();
        ImGui::TextUnformatted(Text(anomaly::MessageId::DiagnosticsRecentFaults));
        ImGui::Separator();
        if (snapshot.diagnostics.recent_faults.empty()) {
            ImGui::TextDisabled("%s", Text(anomaly::MessageId::DiagnosticsNoRecentFaults));
        } else {
            for (const auto& fault : snapshot.diagnostics.recent_faults) {
                ImGui::TextColored(ErrorColor(), "!");
                ImGui::SameLine();
                ImGui::TextWrapped("%s", fault.c_str());
            }
        }
        ImGui::Spacing();
        ImGui::TextUnformatted(Text(anomaly::MessageId::DiagnosticsRecentOperations));
        ImGui::Separator();
        if (const auto* operation = PresentedOperation()) {
            const std::string label = OperationDisplayLabel(*operation);
            ImGui::TextColored(OperationStateColor(operation->state), "%s", label.c_str());
            ImGui::SameLine();
            const std::string view_details = StableLabel(
                anomaly::MessageId::DiagnosticsViewDetails, "diagnostics-view-operation");
            if (ImGui::Button(view_details.c_str())) RequestOperationDetailsPopup();
        } else {
            ImGui::TextDisabled("%s", Text(anomaly::MessageId::DiagnosticsNoCurrentOperations));
        }
        EndShellBodyChild();
    }

    void DrawPerformanceShell() {
        ImGui::BeginChild("PlatformPerformanceToolbar",
            ImVec2(0.0f, Scaled(IsCompact() ? 82.0f : 50.0f)), false,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        SetAvailableItemWidth(IsCompact() ? 40.0f : 0.0f, 260.0f);
        ImGui::InputTextWithHint("##performance-search",
            Text(anomaly::MessageId::PluginsSearchHint), performance_search_.data(),
            performance_search_.size());
        if (IsCompact()) ImGui::NewLine();
        else ImGui::SameLine();
        ImGui::SetNextItemWidth(Scaled(88.0f));
        const char* callbacks[] = {
            Text(anomaly::MessageId::PluginsFilterAll),
            Text(anomaly::MessageId::CommonUpdate),
            Text(anomaly::MessageId::CommonDraw)};
        anomaly::glass::Combo("##performance-callback", &performance_callback_filter_, callbacks, IM_ARRAYSIZE(callbacks));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(Scaled(90.0f));
        const char* states[] = {
            Text(anomaly::MessageId::PluginsFilterAll),
            Text(anomaly::MessageId::PluginStateRunning),
            Text(anomaly::MessageId::PluginsFilterIssues),
            Text(anomaly::MessageId::PluginStateDisabled)};
        anomaly::glass::Combo("##performance-state", &performance_state_filter_, states, IM_ARRAYSIZE(states));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(Scaled(106.0f));
        const char* sorts[] = {"p95", "p99", Text(anomaly::MessageId::CommonFaults),
            Text(anomaly::MessageId::DiagnosticsSlowCalls),
            Text(anomaly::MessageId::CommonName)};
        anomaly::glass::Combo("##performance-sort", &performance_sort_, sorts, IM_ARRAYSIZE(sorts));
        ImGui::EndChild();

        std::vector<PerformanceRow> rows;
        const std::string_view query(performance_search_.data());
        for (const auto& plugin : model_.Snapshot().installed_plugins) {
            if (!developer_mode_ && plugin.audience == anomaly::PluginAudience::Developer) continue;
            if (!query.empty() && !anomaly::MatchesPluginSearch(plugin, query)) continue;
            if (performance_state_filter_ == 1 && !plugin.IsRunning()) continue;
            if (performance_state_filter_ == 2 && !plugin.HasIssue()) continue;
            if (performance_state_filter_ == 3 && !plugin.IsDisabled()) continue;
            if (performance_callback_filter_ != 2) {
                rows.push_back({&plugin, &plugin.update_metrics, true});
            }
            if (performance_callback_filter_ != 1) {
                rows.push_back({&plugin, &plugin.draw_metrics, false});
            }
        }
        const auto metric_sort_value = [this](const PerformanceRow& row) {
            switch (performance_sort_) {
            case 0: return row.metrics->p95_milliseconds;
            case 1: return row.metrics->p99_milliseconds;
            case 2: return static_cast<double>(row.metrics->faults);
            case 3: return static_cast<double>(row.metrics->slow_calls);
            default: return 0.0;
            }
        };
        std::sort(rows.begin(), rows.end(), [&](const PerformanceRow& left, const PerformanceRow& right) {
            if (performance_sort_ == 4) {
                const std::string& left_name = left.plugin->name.empty() ? left.plugin->id : left.plugin->name;
                const std::string& right_name = right.plugin->name.empty() ? right.plugin->id : right.plugin->name;
                return left_name == right_name ? left.update > right.update : left_name < right_name;
            }
            const double left_value = metric_sort_value(left);
            const double right_value = metric_sort_value(right);
            if (left_value != right_value) return left_value > right_value;
            return left.plugin->id == right.plugin->id
                ? left.update > right.update : left.plugin->id < right.plugin->id;
        });

        if (layout_mode_ == LayoutMode::Wide) {
            const float table_width = std::max(420.0f, ImGui::GetContentRegionAvail().x * 0.62f);
            BeginShellBodyChild("PlatformPerformanceTablePane", ImVec2(table_width, 0.0f), true,
                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            DrawPerformanceTable(rows);
            EndShellBodyChild();
            ImGui::SameLine(0.0f, 0.0f);
            BeginShellBodyChild("PlatformPerformanceDetail", {}, true);
            DrawSelectedPerformanceDetail();
            EndShellBodyChild();
            return;
        }

        const float detail_height = IsCompact() ? 0.0f : 168.0f;
        BeginShellBodyChild("PlatformPerformanceTablePane", ImVec2(0.0f,
            detail_height == 0.0f ? 0.0f : -detail_height - 4.0f), true,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        DrawPerformanceTable(rows);
        EndShellBodyChild();
        if (!IsCompact()) {
            BeginShellBodyChild("PlatformPerformanceDetail", ImVec2(0.0f, detail_height), true);
            DrawSelectedPerformanceDetail();
            EndShellBodyChild();
        }
    }

    void DrawPerformanceTable(const std::vector<PerformanceRow>& rows) {
        const int columns = IsCompact() ? 5 : 9;
        if (!ImGui::BeginTable("PlatformPerformanceTable", columns,
                ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY |
                ImGuiTableFlags_SizingStretchProp, ImVec2(0.0f, 0.0f))) {
            return;
        }
        ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonPlugin),
            ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonCallback),
            ImGuiTableColumnFlags_WidthFixed, 72.0f);
        ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonCalls),
            ImGuiTableColumnFlags_WidthFixed, 64.0f);
        if (IsCompact()) {
            ImGui::TableSetupColumn("p95", ImGuiTableColumnFlags_WidthFixed, 66.0f);
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonState),
                ImGuiTableColumnFlags_WidthFixed, 72.0f);
        } else {
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonFaults),
                ImGuiTableColumnFlags_WidthFixed, 60.0f);
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonSlow),
                ImGuiTableColumnFlags_WidthFixed, 58.0f);
            ImGui::TableSetupColumn("p50", ImGuiTableColumnFlags_WidthFixed, 62.0f);
            ImGui::TableSetupColumn("p95", ImGuiTableColumnFlags_WidthFixed, 62.0f);
            ImGui::TableSetupColumn("p99", ImGuiTableColumnFlags_WidthFixed, 62.0f);
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonState),
                ImGuiTableColumnFlags_WidthFixed, 82.0f);
        }
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(rows.size()));
        while (clipper.Step()) {
            for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index) {
                const PerformanceRow& row = rows[static_cast<std::size_t>(index)];
                const CallbackMetricsView& metrics = *row.metrics;
                ImGui::PushID((row.plugin->id + (row.update ? "-update" : "-draw")).c_str());
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                const std::string& name = row.plugin->name.empty() ? row.plugin->id : row.plugin->name;
                if (ImGui::Selectable(name.c_str(), performance_selected_plugin_id_ == row.plugin->id,
                        ImGuiSelectableFlags_SpanAllColumns)) {
                    performance_selected_plugin_id_ = row.plugin->id;
                }
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(Text(row.update
                    ? anomaly::MessageId::CommonUpdate : anomaly::MessageId::CommonDraw));
                ImGui::TableNextColumn();
                ImGui::Text("%llu", static_cast<unsigned long long>(metrics.calls));
                if (IsCompact()) {
                    ImGui::TableNextColumn();
                    if (metrics.calls == 0) {
                        ImGui::TextDisabled("%s", Text(anomaly::MessageId::CommonNone));
                    }
                    else ImGui::Text("%.3f", metrics.p95_milliseconds);
                    ImGui::TableNextColumn();
                    ImGui::TextColored(PluginStateColor(row.plugin->UiState()), "%s",
                        DisplayPluginState(row.plugin->UiState()));
                } else {
                    ImGui::TableNextColumn(); ImGui::Text("%llu", static_cast<unsigned long long>(metrics.faults));
                    ImGui::TableNextColumn(); ImGui::Text("%llu", static_cast<unsigned long long>(metrics.slow_calls));
                    ImGui::TableNextColumn();
                    if (metrics.calls == 0) ImGui::TextDisabled(
                        "%s", Text(anomaly::MessageId::CommonNoSamples));
                    else ImGui::Text("%.3f", metrics.p50_milliseconds);
                    ImGui::TableNextColumn();
                    if (metrics.calls == 0) ImGui::TextDisabled(
                        "%s", Text(anomaly::MessageId::CommonNoSamples));
                    else ImGui::Text("%.3f", metrics.p95_milliseconds);
                    ImGui::TableNextColumn();
                    if (metrics.calls == 0) ImGui::TextDisabled(
                        "%s", Text(anomaly::MessageId::CommonNoSamples));
                    else ImGui::Text("%.3f", metrics.p99_milliseconds);
                    ImGui::TableNextColumn();
                    ImGui::TextColored(PluginStateColor(row.plugin->UiState()), "%s",
                        DisplayPluginState(row.plugin->UiState()));
                }
                ImGui::PopID();
            }
        }
        ImGui::EndTable();
    }

    void DrawSelectedPerformanceDetail() {
        const auto* plugin = model_.Snapshot().FindPlugin(performance_selected_plugin_id_);
        if (plugin == nullptr) {
            ImGui::TextUnformatted(Text(anomaly::MessageId::DiagnosticsSelectedCallback));
            ImGui::TextDisabled("%s", Text(anomaly::MessageId::DiagnosticsSelectCallback));
            return;
        }
        ImGui::Text("%s", plugin->name.empty() ? plugin->id.c_str() : plugin->name.c_str());
        const std::string generation = std::to_string(plugin->generation);
        const std::array<std::string_view, 1> arguments{generation};
        const std::string generation_text =
            Format(anomaly::MessageId::DiagnosticsGeneration, arguments);
        ImGui::TextDisabled("%s", generation_text.c_str());
        ImGui::Separator();
        ImGui::TextDisabled("%s", Text(anomaly::MessageId::DiagnosticsUpdateBudget));
        ImGui::TextDisabled("%s", Text(anomaly::MessageId::DiagnosticsDrawBudget));
        ImGui::TextDisabled("%s", Text(anomaly::MessageId::DiagnosticsDeveloperHint));
    }

    void DrawLogsShell() {
        ImGui::BeginChild("PlatformLogsToolbar",
            ImVec2(0.0f, Scaled(IsCompact() ? 82.0f : 50.0f)), false,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        SetAvailableItemWidth(IsCompact() ? 40.0f : 0.0f, 280.0f);
        if (ImGui::InputTextWithHint("##diagnostic-log-filter",
                Text(anomaly::MessageId::DiagnosticsSearchLogs), log_filter_.data(),
                log_filter_.size())) {
            model_.State().diagnostics_log_filter = log_filter_.data();
        }
        ImGui::SameLine();
        if (DrawShellIconButton("clear-log-filter", ShellGlyph::Close,
                Text(anomaly::MessageId::PluginsClearSearch),
                !model_.State().diagnostics_log_filter.empty())) {
            log_filter_.fill('\0');
            model_.State().diagnostics_log_filter.clear();
        }
        ImGui::SameLine();
        if (DrawShellCommandButton("diagnostics-live", Text(anomaly::MessageId::DiagnosticsLive),
                ShellGlyph::Activity, logs_follow_live_)) {
            logs_follow_live_ = !logs_follow_live_;
        }

        const std::uint64_t events_revision = plugins_.EventsRevision();
        const std::string_view text_filter(log_filter_.data());
        const std::string_view plugin_filter(model_.State().diagnostics_plugin_id);
        const bool events_changed = !logs_cache_valid_ || logs_cache_revision_ != events_revision;
        if (events_changed) {
            cached_log_events_ = plugins_.Events();
            logs_cache_revision_ = events_revision;
        }
        if (events_changed || logs_cache_text_filter_ != text_filter ||
            logs_cache_plugin_filter_ != plugin_filter) {
            cached_log_filtered_.clear();
            cached_log_filtered_.reserve(cached_log_events_.size());
            for (std::size_t index = 0; index < cached_log_events_.size(); ++index) {
                if (!text_filter.empty() &&
                    cached_log_events_[index].find(text_filter) == std::string::npos) {
                    continue;
                }
                if (!plugin_filter.empty() &&
                    cached_log_events_[index].find(plugin_filter) == std::string::npos) {
                    continue;
                }
                cached_log_filtered_.push_back(index);
            }
            logs_cache_text_filter_.assign(text_filter);
            logs_cache_plugin_filter_.assign(plugin_filter);
            logs_cache_valid_ = true;
        }
        const auto& events = cached_log_events_;
        const auto& filtered = cached_log_filtered_;
        ImGui::SameLine();
        if (DrawShellCommandButton("diagnostics-copy-filtered",
                Text(anomaly::MessageId::DiagnosticsCopyFiltered), ShellGlyph::Copy, false,
                !filtered.empty())) {
            std::string copied;
            for (const std::size_t index : filtered) {
                copied += events[index];
                copied += '\n';
            }
            ImGui::SetClipboardText(copied.c_str());
            status_ = Text(anomaly::MessageId::DiagnosticsFilteredCopied);
            status_failure_ = false;
        }
        ImGui::EndChild();

        if (selected_log_index_ >= events.size() && !filtered.empty()) selected_log_index_ = filtered.front();
        const float detail_height = IsCompact() ? 0.0f : 160.0f;
        BeginShellBodyChild("PlatformLogRecords", ImVec2(0.0f,
            detail_height == 0.0f ? 0.0f : -detail_height - 4.0f), true,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::TextUnformatted(Text(anomaly::MessageId::DiagnosticsRawLogStream));
        ImGui::SameLine();
        const std::string event_count = std::to_string(events.size());
        const std::array<std::string_view, 1> count_arguments{event_count};
        const std::string buffered =
            Format(anomaly::MessageId::DiagnosticsBufferedRecords, count_arguments);
        ImGui::TextDisabled("%s", buffered.c_str());
        if (ImGui::BeginTable("PlatformLogTable", IsCompact() ? 1 : 2,
                ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY |
                ImGuiTableFlags_SizingStretchProp, ImVec2(0.0f, 0.0f))) {
            if (!IsCompact()) ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonRecord),
                ImGuiTableColumnFlags_WidthFixed, 84.0f);
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonMessage),
                ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableHeadersRow();
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(filtered.size()));
            while (clipper.Step()) {
                for (int display_index = clipper.DisplayStart; display_index < clipper.DisplayEnd; ++display_index) {
                    const std::size_t event_index = filtered[static_cast<std::size_t>(display_index)];
                    ImGui::PushID(static_cast<int>(event_index));
                    ImGui::TableNextRow();
                    if (!IsCompact()) {
                        ImGui::TableNextColumn();
                        ImGui::Text("%zu", event_index + 1);
                    }
                    ImGui::TableNextColumn();
                    if (ImGui::Selectable(events[event_index].c_str(), selected_log_index_ == event_index,
                            ImGuiSelectableFlags_SpanAllColumns)) {
                        selected_log_index_ = event_index;
                    }
                    ImGui::PopID();
                }
            }
            if (logs_follow_live_ && !filtered.empty()) ImGui::SetScrollHereY(1.0f);
            ImGui::EndTable();
        }
        EndShellBodyChild();
        if (!IsCompact()) {
            BeginShellBodyChild("PlatformLogDetail", ImVec2(0.0f, detail_height), true);
            ImGui::TextUnformatted(Text(anomaly::MessageId::DiagnosticsSelectedRecord));
            if (selected_log_index_ < events.size()) {
                ImGui::Separator();
                ImGui::TextWrapped("%s", events[selected_log_index_].c_str());
            } else {
                ImGui::TextDisabled("%s", Text(anomaly::MessageId::DiagnosticsSelectRecord));
            }
            EndShellBodyChild();
        }
    }

    [[nodiscard]] const char* DeveloperPanelLabel(const DeveloperPanel panel) const noexcept {
        switch (panel) {
        case DeveloperPanel::Plugins: return Text(anomaly::MessageId::DeveloperPanelPlugins);
        case DeveloperPanel::Services: return Text(anomaly::MessageId::DeveloperPanelServices);
        case DeveloperPanel::Hooks: return Text(anomaly::MessageId::DeveloperPanelHooks);
        case DeveloperPanel::Memory: return Text(anomaly::MessageId::DeveloperPanelMemory);
        case DeveloperPanel::NteProfile:
            return Text(anomaly::MessageId::DeveloperPanelNteProfile);
        }
        return Text(anomaly::MessageId::DeveloperPanelPlugins);
    }

    void DrawDeveloperShell() {
        const auto draw_content = [this] {
            switch (developer_panel_) {
            case DeveloperPanel::Plugins: DrawDeveloperPluginShell(); break;
            case DeveloperPanel::Services: DrawServices(); break;
            case DeveloperPanel::Hooks: DrawHooks(); break;
            case DeveloperPanel::Memory: DrawMemory(); break;
            case DeveloperPanel::NteProfile: DrawDeveloperNteCompatibility(); break;
            }
        };
        const auto draw_content_panel = [this, &draw_content] {
            if (developer_panel_ == DeveloperPanel::Plugins) {
                ImGui::BeginChild("PlatformDeveloperContent", ImVec2(0.0f, 0.0f), false);
                draw_content();
                ImGui::EndChild();
                return;
            }
            BeginShellBodyChild("PlatformDeveloperContent", {}, true);
            draw_content();
            EndShellBodyChild();
        };
        if (IsCompact()) {
            ImGui::BeginChild("PlatformDeveloperPicker", ImVec2(0.0f, Scaled(48.0f)), false,
                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            SetAvailableItemWidth();
            if (anomaly::glass::BeginCombo("##developer-panel", DeveloperPanelLabel(developer_panel_))) {
                constexpr std::array<DeveloperPanel, 5> panels{
                    DeveloperPanel::Plugins, DeveloperPanel::Services, DeveloperPanel::Hooks,
                    DeveloperPanel::Memory, DeveloperPanel::NteProfile};
                for (const DeveloperPanel panel : panels) {
                    ImGui::PushID(static_cast<int>(panel));
                    if (ImGui::Selectable(DeveloperPanelLabel(panel), developer_panel_ == panel)) {
                        developer_panel_ = panel;
                    }
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            ImGui::EndChild();
            draw_content_panel();
            return;
        }

        constexpr std::array<DeveloperPanel, 5> panels{
            DeveloperPanel::Plugins, DeveloperPanel::Services, DeveloperPanel::Hooks,
            DeveloperPanel::Memory, DeveloperPanel::NteProfile};
        BeginCardChild("PlatformDeveloperRail", ImVec2(Scaled(168.0f), 0.0f), 8.0f);
        std::size_t panel_index = static_cast<std::size_t>(
            std::ranges::find(panels, developer_panel_) - panels.begin());
        DrawLensRail("developer-panels", panels.size(), panel_index,
            [&](const std::size_t index) { return std::string(DeveloperPanelLabel(panels[index])); },
            40.0f);
        if (panel_index < panels.size()) developer_panel_ = panels[panel_index];
        EndCardChild();
        ImGui::SameLine(0.0f, Scaled(10.0f));
        draw_content_panel();
    }

    void DrawDeveloperPluginShell() {
        const auto& plugins = model_.Snapshot().installed_plugins;
        if (plugins.empty()) {
            DrawShellProviderUnavailable(
                Text(anomaly::MessageId::DeveloperPluginsTitle),
                Text(anomaly::MessageId::DeveloperCatalogUnavailable));
            return;
        }
        const auto* selected = model_.Snapshot().FindPlugin(model_.State().selected_plugin_id);
        if (selected == nullptr) selected = &plugins.front();
        ImGui::BeginChild("PlatformDeveloperPluginToolbar", ImVec2(0.0f, Scaled(48.0f)), false,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::TextDisabled("%s", Text(anomaly::MessageId::CommonPlugin));
        ImGui::SameLine();
        SetAvailableItemWidth(56.0f, 300.0f);
        if (anomaly::glass::BeginCombo("##developer-plugin", selected->name.empty()
                ? selected->id.c_str() : selected->name.c_str())) {
            for (const auto& plugin : plugins) {
                const char* name = plugin.name.empty() ? plugin.id.c_str() : plugin.name.c_str();
                if (ImGui::Selectable(name, plugin.id == selected->id)) {
                    model_.State().selected_plugin_id = plugin.id;
                    selected = &plugin;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::EndChild();

        ImGui::PushID(selected->id.c_str());
        BeginCardChild("PlatformDeveloperPluginHeader", ImVec2(0.0f, Scaled(84.0f)), 0.0f,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        const ImVec2 icon_position = Offset(ImGui::GetCursorScreenPos(), 12.0f, 14.0f);
        DrawGenericPluginIcon(icon_position, 56.0f);
        ImGui::Dummy(ImVec2(68.0f, 0.0f));
        ImGui::SameLine();
        ImGui::BeginGroup();
        ImGui::SetWindowFontScale(1.12f);
        ImGui::TextUnformatted(selected->name.empty() ? selected->id.c_str() : selected->name.c_str());
        ImGui::SetWindowFontScale(1.0f);
        ImGui::SameLine();
        ImGui::TextColored(PluginStateColor(selected->UiState()), "%s",
            DisplayPluginState(selected->UiState()));
        ImGui::TextDisabled("%s", selected->id.c_str());
        ImGui::EndGroup();
        EndCardChild();

        ImGui::Dummy(Scaled(0.0f, 4.0f));
        {
            std::vector<DeveloperPluginTab> tabs{DeveloperPluginTab::Overview};
            if (selected->has_runtime_view) {
                tabs.push_back(DeveloperPluginTab::Capabilities);
                tabs.push_back(DeveloperPluginTab::Performance);
            }
            tabs.push_back(DeveloperPluginTab::Logs);
            std::vector<const char*> labels;
            labels.reserve(tabs.size());
            for (const DeveloperPluginTab tab : tabs) {
                switch (tab) {
                case DeveloperPluginTab::Overview:
                    labels.push_back(Text(anomaly::MessageId::DiagnosticsTabOverview));
                    break;
                case DeveloperPluginTab::Capabilities:
                    labels.push_back(Text(anomaly::MessageId::DeveloperTabCapabilities));
                    break;
                case DeveloperPluginTab::Performance:
                    labels.push_back(Text(anomaly::MessageId::DeveloperTabPerformance));
                    break;
                case DeveloperPluginTab::Logs:
                    labels.push_back(Text(anomaly::MessageId::DiagnosticsTabLogs));
                    break;
                }
            }
            const auto found = std::ranges::find(tabs, developer_plugin_tab_);
            int current = found == tabs.end() ? 0 : static_cast<int>(found - tabs.begin());
            anomaly::glass::SegmentedOptions options;
            options.height = 36.0f;
            options.scale = PlatformUiScale();
            options.padding_x = 14.0f;
            if (anomaly::glass::SegmentedControl(
                    "developer-plugin-tabs", labels, current, options)) {
                developer_plugin_tab_ = tabs[static_cast<std::size_t>(current)];
            }
        }
        ImGui::Dummy(Scaled(0.0f, 4.0f));

        if (!selected->has_runtime_view &&
            (developer_plugin_tab_ == DeveloperPluginTab::Capabilities ||
             developer_plugin_tab_ == DeveloperPluginTab::Performance)) {
            developer_plugin_tab_ = DeveloperPluginTab::Overview;
        }
        BeginShellBodyChild("PlatformDeveloperPluginBody", {}, true);
        switch (developer_plugin_tab_) {
        case DeveloperPluginTab::Overview: DrawDeveloperPluginOverview(*selected); break;
        case DeveloperPluginTab::Capabilities: DrawDeveloperPluginCapabilities(*selected); break;
        case DeveloperPluginTab::Performance: DrawDeveloperPluginPerformance(*selected); break;
        case DeveloperPluginTab::Logs: DrawDeveloperPluginLogs(*selected); break;
        }
        EndShellBodyChild();
        ImGui::PopID();
    }

    void DrawDeveloperPluginOverview(const anomaly::InstalledPluginView& plugin) {
        std::string dependencies;
        for (const auto& dependency : plugin.dependencies) {
            if (!dependencies.empty()) dependencies += ", ";
            dependencies += dependency.id;
        }
        if (dependencies.empty()) dependencies = Text(anomaly::MessageId::CommonNone);
        const std::string generation = std::to_string(plugin.generation);
        const std::array<std::string_view, 1> generation_arguments{generation};
        const std::string runtime_identity = plugin.has_runtime_view
            ? Format(anomaly::MessageId::DeveloperCurrentAbi, generation_arguments)
            : Text(anomaly::MessageId::DeveloperNoGeneration);
        if (ImGui::BeginTable("PlatformDeveloperOverview", 2,
                ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
            const auto row = [](const char* label, const std::string_view value) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextDisabled("%s", label);
                ImGui::TableNextColumn();
                ImGui::TextWrapped("%.*s", static_cast<int>(value.size()), value.data());
            };
            row(Text(anomaly::MessageId::CommonState), DisplayPluginState(plugin.UiState()));
            const std::string_view reason = plugin.Reason();
            row(Text(anomaly::MessageId::DeveloperStatusReason), reason.empty()
                ? Text(anomaly::MessageId::DeveloperNoCompatibilityIssues) : reason);
            row(Text(anomaly::MessageId::DeveloperDependencies), dependencies);
            row(Text(anomaly::MessageId::DeveloperRuntimeIdentity), runtime_identity);
            row(Text(anomaly::MessageId::DeveloperPackage), plugin.package_directory.empty()
                ? Text(anomaly::MessageId::CommonUnavailable)
                : std::string_view{plugin.package_directory.string()});
            row(Text(anomaly::MessageId::DeveloperPluginId), plugin.id);
            ImGui::EndTable();
        }
        const std::string copy_id = StableLabel(
            anomaly::MessageId::PluginsCopyId, "developer-copy-plugin-id");
        if (ImGui::Button(copy_id.c_str())) {
            ImGui::SetClipboardText(plugin.id.c_str());
            status_ = Text(anomaly::MessageId::PluginsIdCopied);
            status_failure_ = false;
        }
    }

    void DrawDeveloperPluginCapabilities(const anomaly::InstalledPluginView& plugin) {
        if (!plugin.has_runtime_view) {
            ImGui::TextDisabled("%s", Text(anomaly::MessageId::DeveloperNoGeneration));
            return;
        }
        const auto& diagnostics = plugin.platform_diagnostics;
        ImGui::TextUnformatted(Text(anomaly::MessageId::DeveloperGrantedCapabilities));
        ImGui::Separator();
        if (diagnostics.capabilities.empty()) ImGui::TextDisabled(
            "%s", Text(anomaly::MessageId::DeveloperNoCapabilities));
        else for (const auto& capability : diagnostics.capabilities) ImGui::BulletText("%s", capability.c_str());
        ImGui::Spacing();
        ImGui::TextUnformatted(Text(anomaly::MessageId::DeveloperServiceVersions));
        if (diagnostics.services.empty()) ImGui::TextDisabled(
            "%s", Text(anomaly::MessageId::DeveloperNoServices));
        else for (const auto& service : diagnostics.services) {
            ImGui::BulletText("%s v%u", service.id.c_str(), service.version);
        }
        ImGui::Spacing();
        ImGui::TextUnformatted(Text(anomaly::MessageId::DeveloperResourceCounts));
        if (ImGui::BeginTable("PlatformDeveloperResources", 2,
                ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
            const PluginResourceCountsView& resources = diagnostics.resources;
            const std::array<std::pair<const char*, std::size_t>, 13> rows{{
                {Text(anomaly::MessageId::DeveloperResourceLedger), resources.ledger_resources},
                {Text(anomaly::MessageId::DeveloperResourceConfig), resources.configs},
                {Text(anomaly::MessageId::DeveloperResourceSelfTest), resources.self_tests},
                {Text(anomaly::MessageId::DeveloperResourceTask), resources.tasks},
                {Text(anomaly::MessageId::DeveloperResourceIpc), resources.ipc_resources},
                {Text(anomaly::MessageId::DeveloperResourceCommand), resources.commands},
                {Text(anomaly::MessageId::DeveloperResourceNotification), resources.notifications},
                {Text(anomaly::MessageId::DeveloperResourceHook), resources.hooks},
                {Text(anomaly::MessageId::DeveloperResourcePatch), resources.patches},
                {Text(anomaly::MessageId::DeveloperResourceWindow), resources.windows},
                {Text(anomaly::MessageId::DeveloperResourceFont), resources.fonts},
                {Text(anomaly::MessageId::DeveloperResourceTexture), resources.textures},
                {Text(anomaly::MessageId::DeveloperResourceHotkey), resources.hotkeys},
            }};
            for (const auto& [label, count] : rows) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn(); ImGui::TextUnformatted(label);
                ImGui::TableNextColumn(); ImGui::Text("%zu", count);
            }
            ImGui::EndTable();
        }
        if (!diagnostics.deny_reasons.empty()) {
            ImGui::Spacing();
            ImGui::TextUnformatted(Text(anomaly::MessageId::DeveloperCapabilityDenies));
            for (const auto& reason : diagnostics.deny_reasons) ImGui::BulletText("%s", reason.c_str());
        }
    }

    void DrawDeveloperPluginPerformance(const anomaly::InstalledPluginView& plugin) {
        if (!plugin.has_runtime_view) {
            ImGui::TextDisabled("%s", Text(anomaly::MessageId::DeveloperNoGeneration));
            return;
        }
        if (ImGui::BeginTable("PlatformDeveloperPluginPerformance", 7,
                ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonCallback));
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonCalls));
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonFaults));
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonSlow));
            ImGui::TableSetupColumn("p50"); ImGui::TableSetupColumn("p95");
            ImGui::TableSetupColumn("p99"); ImGui::TableHeadersRow();
            const auto row = [this](const char* label, const CallbackMetricsView& metrics) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn(); ImGui::TextUnformatted(label);
                ImGui::TableNextColumn(); ImGui::Text("%llu", static_cast<unsigned long long>(metrics.calls));
                ImGui::TableNextColumn(); ImGui::Text("%llu", static_cast<unsigned long long>(metrics.faults));
                ImGui::TableNextColumn(); ImGui::Text("%llu", static_cast<unsigned long long>(metrics.slow_calls));
                for (const double percentile : {metrics.p50_milliseconds, metrics.p95_milliseconds,
                                                metrics.p99_milliseconds}) {
                    ImGui::TableNextColumn();
                    if (metrics.calls == 0) ImGui::TextDisabled(
                        "%s", Text(anomaly::MessageId::CommonNoSamples));
                    else ImGui::Text("%.3f ms", percentile);
                }
            };
            row(Text(anomaly::MessageId::CommonUpdate), plugin.update_metrics);
            row(Text(anomaly::MessageId::CommonDraw), plugin.draw_metrics);
            ImGui::EndTable();
        }
        ImGui::TextDisabled("%s", Text(anomaly::MessageId::DeveloperCallbackBudget));
        const auto& endpoints = plugin.platform_diagnostics.ipc_endpoints;
        ImGui::Spacing();
        ImGui::TextUnformatted(Text(anomaly::MessageId::DeveloperIpcEndpoints));
        if (endpoints.empty()) {
            ImGui::TextDisabled("%s", Text(anomaly::MessageId::DeveloperNoIpcEndpoints));
            return;
        }
        if (ImGui::BeginTable("PlatformDeveloperPluginIpc", 8,
                ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                    ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_ScrollX)) {
            ImGui::TableSetupColumn(Text(anomaly::MessageId::DeveloperEndpoint));
            ImGui::TableSetupColumn(Text(anomaly::MessageId::DeveloperRole));
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonVersion));
            ImGui::TableSetupColumn(Text(anomaly::MessageId::DeveloperConsumers));
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonCalls));
            ImGui::TableSetupColumn(Text(anomaly::MessageId::DeveloperFailuresTimeouts));
            ImGui::TableSetupColumn(Text(anomaly::MessageId::DeveloperSubscriptionsPending));
            ImGui::TableSetupColumn("p95");
            ImGui::TableHeadersRow();
            for (const anomaly::IpcEndpointDiagnostics& endpoint : endpoints) {
                std::string consumers;
                for (const std::string& consumer : endpoint.consumers) {
                    if (!consumers.empty()) consumers += ", ";
                    consumers += consumer;
                }
                if (consumers.empty()) consumers = Text(anomaly::MessageId::CommonNone);
                ImGui::TableNextRow();
                ImGui::TableNextColumn(); ImGui::TextUnformatted(endpoint.id.c_str());
                ImGui::TableNextColumn(); ImGui::TextUnformatted(
                    Text(endpoint.provider == plugin.id
                        ? anomaly::MessageId::CommonProvider
                        : anomaly::MessageId::CommonConsumer));
                ImGui::TableNextColumn(); ImGui::Text("%u.%u",
                    endpoint.major_version, endpoint.minor_version);
                ImGui::TableNextColumn(); ImGui::TextWrapped("%s", consumers.c_str());
                ImGui::TableNextColumn(); ImGui::Text("%llu",
                    static_cast<unsigned long long>(endpoint.calls));
                ImGui::TableNextColumn(); ImGui::Text("%llu / %llu",
                    static_cast<unsigned long long>(endpoint.failures),
                    static_cast<unsigned long long>(endpoint.timeouts));
                ImGui::TableNextColumn(); ImGui::Text("%zu / %zu",
                    endpoint.subscriptions, endpoint.pending_calls);
                ImGui::TableNextColumn(); ImGui::Text("%.3f ms", endpoint.p95_milliseconds);
            }
            ImGui::EndTable();
        }
        ImGui::Spacing();
        for (const anomaly::IpcEndpointDiagnostics& endpoint : endpoints) {
            ImGui::TextUnformatted(endpoint.id.c_str());
            const std::array<std::string_view, 1> request_arguments{
                endpoint.request_schema_hash};
            const std::array<std::string_view, 1> response_arguments{
                endpoint.response_schema_hash};
            const std::array<std::string_view, 1> event_arguments{
                endpoint.event_schema_hash};
            ImGui::TextWrapped("%s", Format(
                anomaly::MessageId::DeveloperRequestSchema, request_arguments).c_str());
            ImGui::TextWrapped("%s", Format(
                anomaly::MessageId::DeveloperResponseSchema, response_arguments).c_str());
            ImGui::TextWrapped("%s", Format(
                anomaly::MessageId::DeveloperEventSchema, event_arguments).c_str());
        }
    }

    void DrawDeveloperPluginLogs(const anomaly::InstalledPluginView& plugin) {
        ImGui::TextUnformatted(Text(anomaly::MessageId::DeveloperRecentRecords));
        ImGui::TextDisabled("%s", Text(anomaly::MessageId::DeveloperRawRecordsHint));
        const std::string open_logs = StableLabel(
            anomaly::MessageId::DeveloperOpenFullLogs, "developer-open-full-logs");
        if (ImGui::Button(open_logs.c_str())) OpenPluginLogs(plugin.id);
    }

    void DrawDeveloperNteCompatibility() {
        const auto& compatibility = model_.Snapshot().nte_compatibility;
        ImGui::TextUnformatted(Text(anomaly::MessageId::ShellRouteNteCompatibility));
        ImGui::TextDisabled("%s", Text(anomaly::MessageId::DeveloperExactBuildHint));
        ImGui::Separator();
        const std::array<std::string_view, 1> level_arguments{
            NteLevelName(compatibility.level)};
        const std::string level = Format(anomaly::MessageId::DeveloperLevel, level_arguments);
        ImGui::TextUnformatted(level.c_str());
        const std::string_view reason = compatibility.reason.empty()
            ? Text(anomaly::MessageId::DeveloperNoCompatibilityProvider)
            : std::string_view{compatibility.reason};
        const std::array<std::string_view, 1> reason_arguments{reason};
        const std::string reason_text =
            Format(anomaly::MessageId::DeveloperReason, reason_arguments);
        ImGui::TextWrapped("%s", reason_text.c_str());
        ImGui::Spacing();
        if (IsCompact()) {
            DrawNteFeatureMatrix();
            DrawNteBuildPanel();
        } else if (ImGui::BeginTable("PlatformDeveloperNteColumns", 2,
                       ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn(Text(anomaly::MessageId::DeveloperMatrix),
                ImGuiTableColumnFlags_WidthStretch, 2.0f);
            ImGui::TableSetupColumn(Text(anomaly::MessageId::DeveloperBuild),
                ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            DrawNteFeatureMatrix();
            ImGui::TableNextColumn();
            DrawNteBuildPanel();
            ImGui::EndTable();
        }
        ImGui::Separator();
        ImGui::TextUnformatted(Text(anomaly::MessageId::DeveloperRawProfileJson));
        if (!diagnostics_.profile_json) {
            ImGui::TextDisabled("%s", Text(anomaly::MessageId::DeveloperProfileUnavailable));
            return;
        }
        const std::string profile = diagnostics_.profile_json();
        if (profile.empty()) {
            ImGui::TextDisabled("%s", Text(anomaly::MessageId::DeveloperProfileUnavailable));
            return;
        }
        ImGui::TextWrapped("%s", profile.c_str());
    }

    const char* SettingsSectionName(const SettingsSection section) const noexcept {
        switch (section) {
        case SettingsSection::Interface: return Text(anomaly::MessageId::SettingsSectionInterface);
        case SettingsSection::Input: return Text(anomaly::MessageId::SettingsSectionInput);
        case SettingsSection::Updates: return Text(anomaly::MessageId::SettingsSectionUpdates);
        case SettingsSection::Diagnostics:
            return Text(anomaly::MessageId::SettingsSectionDiagnostics);
        case SettingsSection::Advanced: return Text(anomaly::MessageId::SettingsSectionAdvanced);
        case SettingsSection::About: return Text(anomaly::MessageId::SettingsSectionAbout);
        }
        return Text(anomaly::MessageId::ShellRouteSettings);
    }

    [[nodiscard]] bool SettingMatches(
        const std::string_view label,
        const std::string_view description,
        const std::string_view keywords = {}) const {
        const std::string_view query(settings_search_.data());
        if (query.empty()) return true;
        const auto contains = [](const std::string_view value, const std::string_view needle) {
            std::string haystack(value);
            std::string lowered(needle);
            std::ranges::transform(haystack, haystack.begin(), [](const unsigned char character) {
                return static_cast<char>(std::tolower(character));
            });
            std::ranges::transform(lowered, lowered.begin(), [](const unsigned char character) {
                return static_cast<char>(std::tolower(character));
            });
            return haystack.find(lowered) != std::string::npos;
        };
        return contains(label, query) || contains(description, query) || contains(keywords, query);
    }

    [[nodiscard]] const char* SettingError(const std::string_view id) const noexcept {
        const auto found = std::ranges::find(settings_validation_errors_, id,
            &anomaly::PlatformSettingsValidationError::setting_id);
        if (found == settings_validation_errors_.end()) return nullptr;
        if (id == "interface.language") {
            return Text(anomaly::MessageId::SettingsValidationLanguage);
        }
        if (id == "interface.scale_percent") {
            return Text(anomaly::MessageId::SettingsValidationScale);
        }
        if (id == "interface.opacity_percent") {
            return Text(anomaly::MessageId::SettingsValidationOpacity);
        }
        if (id == "input.hide_all_toggle" && settings_draft_ &&
            settings_draft_->input_hide_all_toggle == settings_draft_->input_menu_toggle) {
            return Text(anomaly::MessageId::SettingsValidationHotkeyConflict);
        }
        if (id == "input.menu_toggle" || id == "input.hide_all_toggle") {
            return Text(anomaly::MessageId::SettingsValidationMenuToggle);
        }
        if (id == "diagnostics.ring_capacity") {
            return Text(anomaly::MessageId::SettingsValidationRingCapacity);
        }
        if (id == "interface.custom_accent" || id == "interface.custom_text" ||
            id == "interface.custom_window_background" ||
            id == "interface.custom_child_background" || id == "interface.custom_border") {
            return Text(anomaly::MessageId::SettingsValidationColor);
        }
        return found->message.c_str();
    }

    template <typename DrawControl>
    bool DrawSettingRow(
        const char* id,
        const char* label,
        const char* consequence,
        const char* keywords,
        DrawControl&& draw_control,
        const char* badge = nullptr) {
        if (!SettingMatches(label, consequence, keywords)) return false;
        if (!settings_section_heading_drawn_) {
            ImGui::SetWindowFontScale(1.3f);
            ImGui::TextUnformatted(SettingsSectionName(settings_drawing_section_));
            ImGui::SetWindowFontScale(1.0f);
            ImGui::Spacing();
            settings_section_heading_drawn_ = true;
        }
        ImGui::PushID(id);
        if (ImGui::BeginTable("##setting-row", 2, ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("##setting", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn(
                "##control", ImGuiTableColumnFlags_WidthFixed, Scaled(250.0f));
            ImGui::TableNextRow(ImGuiTableRowFlags_None, Scaled(58.0f));
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(label);
            if (badge != nullptr) {
                ImGui::SameLine(0.0f, Scaled(8.0f));
                const ImVec2 badge_size = ImGui::CalcTextSize(badge);
                const ImVec2 badge_min = Offset(ImGui::GetCursorScreenPos(), 0.0f, -Scaled(1.0f));
                const ImVec2 badge_max = Offset(badge_min, badge_size.x + Scaled(14.0f),
                    badge_size.y + Scaled(2.0f));
                ImGui::GetWindowDrawList()->AddRectFilled(badge_min, badge_max,
                    ImGui::GetColorU32(InkColor(0.07f)), (badge_max.y - badge_min.y) * 0.4f);
                ImGui::SetCursorScreenPos(Offset(badge_min, Scaled(7.0f), Scaled(1.0f)));
                ImGui::TextDisabled("%s", badge);
            }
            ImGui::TextDisabled("%s", consequence);
            ImGui::TableNextColumn();
            SetAvailableItemWidth(0.0f, 238.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, Scaled(10.0f));
            draw_control();
            ImGui::PopStyleVar();
            if (const char* error = SettingError(id)) {
                ImGui::TextColored(ErrorColor(), "%s", error);
            }
            ImGui::EndTable();
        }
        // A hairline between rows, inset on the label side like a grouped list.
        const ImVec2 line_start = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine(Offset(line_start, Scaled(2.0f), -Scaled(3.0f)),
            Offset(line_start, ImGui::GetContentRegionAvail().x, -Scaled(3.0f)),
            ImGui::GetColorU32(InkColor(0.07f)));
        ImGui::PopID();
        return true;
    }

    std::string VirtualKeyName(const std::uint32_t key) const {
        const auto fallback = [&] {
            const std::string key_text = std::to_string(key);
            const std::array<std::string_view, 1> arguments{key_text};
            return Format(anomaly::MessageId::SettingsVirtualKey, arguments);
        };
        const UINT scan_code = MapVirtualKeyW(key, MAPVK_VK_TO_VSC);
        wchar_t buffer[64]{};
        const LONG parameter = static_cast<LONG>(scan_code << 16U);
        if (GetKeyNameTextW(parameter, buffer, static_cast<int>(std::size(buffer))) <= 0) {
            return fallback();
        }
        const int size = WideCharToMultiByte(
            CP_UTF8, 0, buffer, -1, nullptr, 0, nullptr, nullptr);
        if (size <= 1) return fallback();
        std::string result(static_cast<std::size_t>(size), '\0');
        static_cast<void>(WideCharToMultiByte(
            CP_UTF8, 0, buffer, -1, result.data(), size, nullptr, nullptr));
        result.pop_back();
        return result;
    }

    [[nodiscard]] const char* LanguagePreferenceLabel(
        const anomaly::LanguagePreference value) const noexcept {
        switch (value) {
        case anomaly::LanguagePreference::Auto:
            return Text(anomaly::MessageId::SettingsAutomatic);
        case anomaly::LanguagePreference::EnUs:
            return Text(anomaly::MessageId::SettingsEnglish);
        case anomaly::LanguagePreference::ZhCn:
            return Text(anomaly::MessageId::SettingsSimplifiedChinese);
        }
        return Text(anomaly::MessageId::CommonUnknown);
    }

    [[nodiscard]] const char* PaletteLabel(
        const anomaly::PlatformUiPalette value) noexcept {
        switch (value) {
        case anomaly::PlatformUiPalette::Moss:
            return Text(anomaly::MessageId::SettingsPaletteMoss);
        case anomaly::PlatformUiPalette::Aurora:
            return Text(anomaly::MessageId::SettingsPaletteAurora);
        case anomaly::PlatformUiPalette::Ember:
            return Text(anomaly::MessageId::SettingsPaletteEmber);
        case anomaly::PlatformUiPalette::Paper:
            return Text(anomaly::MessageId::SettingsPalettePaper);
        case anomaly::PlatformUiPalette::AnomalyHub: return "AnomalyHub";
        case anomaly::PlatformUiPalette::Naiwa:
            return Text(anomaly::MessageId::SettingsPaletteNaiwa);
        case anomaly::PlatformUiPalette::Custom:
            return Text(anomaly::MessageId::SettingsPaletteCustom);
        }
        return "AnomalyHub";
    }

    [[nodiscard]] const char* MinimumLogLevelLabel(
        const anomaly::PlatformMinimumLogLevel value) const noexcept {
        switch (value) {
        case anomaly::PlatformMinimumLogLevel::Trace:
            return Text(anomaly::MessageId::SettingsTrace);
        case anomaly::PlatformMinimumLogLevel::Debug:
            return Text(anomaly::MessageId::SettingsDebug);
        case anomaly::PlatformMinimumLogLevel::Info:
            return Text(anomaly::MessageId::SettingsInfo);
        case anomaly::PlatformMinimumLogLevel::Warning:
            return Text(anomaly::MessageId::SettingsWarning);
        case anomaly::PlatformMinimumLogLevel::Error:
            return Text(anomaly::MessageId::SettingsError);
        }
        return Text(anomaly::MessageId::CommonUnknown);
    }

    // Snapshot the real-time down state of every key so CaptureSettingsHotkey can
    // detect a fresh press by its rising edge. The async-input reconciler polls
    // GetAsyncKeyState every frame, which clears the "pressed since last call"
    // low-order bit, so that bit cannot be used to detect key presses here.
    void BeginSettingsHotkeyCapture(bool hide_all) {
        settings_hotkey_hide_all_ = hide_all;
        settings_hotkey_capture_ = true;
        for (std::uint32_t key = 0; key <= 0xff; ++key) {
            settings_hotkey_down_[key] = (GetAsyncKeyState(static_cast<int>(key)) & 0x8000) != 0;
        }
    }

    void CaptureSettingsHotkey() {
        if (!settings_hotkey_capture_ || !settings_draft_) return;
        const auto is_down = [](std::uint32_t key) {
            return (GetAsyncKeyState(static_cast<int>(key)) & 0x8000) != 0;
        };
        for (std::uint32_t key = 8; key <= 0xff; ++key) {
            if (key >= VK_LBUTTON && key <= VK_XBUTTON2) continue;
            // Generic modifier VKs report both physical keys. Ignore the
            // aliases and capture VK_LSHIFT/VK_RSHIFT distinctly.
            if (key == VK_SHIFT || key == VK_CONTROL || key == VK_MENU ||
                key == VK_LCONTROL || key == VK_RCONTROL ||
                key == VK_LMENU || key == VK_RMENU) continue;
            const bool down = is_down(key);
            const bool pressed = down && !settings_hotkey_down_[key];
            settings_hotkey_down_[key] = down;
            if (!pressed) continue;
            if (key == VK_ESCAPE) {
                settings_hotkey_capture_ = false;
                return;
            }
            if (settings_hotkey_hide_all_) settings_draft_->input_hide_all_toggle = key;
            else settings_draft_->input_menu_toggle = key;
            settings_hotkey_capture_ = false;
            return;
        }
    }

    // --- Third-party plugin source editor --------------------------------------

    static std::string TrimAscii(std::string_view value) {
        const auto begin = value.find_first_not_of(" \t\r\n");
        if (begin == std::string_view::npos) return {};
        const auto end = value.find_last_not_of(" \t\r\n");
        return std::string(value.substr(begin, end - begin + 1));
    }

    static void CopyToBuffer(std::array<char, 1024>& buffer, std::string_view value) {
        const std::size_t count = (std::min)(value.size(), buffer.size() - 1);
        value.copy(buffer.data(), count);
        buffer[count] = '\0';
    }

    [[nodiscard]] anomaly::PluginRepositoryConfig BuildRepositoryConfigFromEditor() const {
        anomaly::PluginRepositoryConfig config;
        config.enabled = repo_editor_master_enabled_;
        config.allow_insecure_sources = repo_editor_allow_insecure_;
        for (const auto& row : repo_editor_rows_) {
            std::string url = TrimAscii(row.url.data());
            if (url.empty()) continue;
            config.repositories.push_back({std::move(url), row.enabled});
        }
        return config;
    }

    void LoadRepositoryEditor(const anomaly::PluginRepositoryConfig& config) {
        repo_editor_master_enabled_ = config.enabled;
        repo_editor_allow_insecure_ = config.allow_insecure_sources;
        repo_editor_rows_.clear();
        for (const auto& entry : config.repositories) {
            RepositoryChannelRow row;
            row.enabled = entry.enabled;
            CopyToBuffer(row.url, entry.url);
            repo_editor_rows_.push_back(row);
        }
        repo_editor_baseline_ = config;
        repo_editor_loaded_ = true;
    }

    void EnsureRepositoryEditorLoaded() {
        if (repo_editor_loaded_ || !diagnostics_.repository_config) return;
        LoadRepositoryEditor(diagnostics_.repository_config());
    }

    [[nodiscard]] bool RepositoryEditorDirty() const {
        return repo_editor_loaded_ &&
            BuildRepositoryConfigFromEditor() != repo_editor_baseline_;
    }

    void ApplyRepositoryEditor() {
        if (!diagnostics_.repository_configure) {
            repo_editor_status_ = Text(anomaly::MessageId::SettingsRepositoriesProviderUnavailable);
            repo_editor_status_failure_ = true;
            return;
        }
        const auto config = BuildRepositoryConfigFromEditor();
        for (const auto& entry : config.repositories) {
            if (entry.enabled && !anomaly::IsPluginRepositoryUriAllowed(
                    entry.url, config.allow_insecure_sources)) {
                repo_editor_status_ = Text(anomaly::MessageId::SettingsRepositoriesInvalidUrl);
                repo_editor_status_failure_ = true;
                return;
            }
        }
        {
            std::scoped_lock operation_lock(operation_mutex_);
            pending_repository_configure_ = config;
        }
        repo_editor_save_pending_ = true;
        repo_editor_status_.clear();
    }

    void DrawRepositoryChannelsEditor() {
        if (!diagnostics_.repository_config || !diagnostics_.repository_configure) {
            ImGui::TextDisabled("%s",
                Text(anomaly::MessageId::SettingsRepositoriesProviderUnavailable));
            return;
        }
        EnsureRepositoryEditorLoaded();

        ImGui::BeginDisabled(repo_editor_save_pending_);
        anomaly::glass::Switch(StableLabel(anomaly::MessageId::SettingsRepositoriesEnable,
            "repo-master-enable").c_str(), &repo_editor_master_enabled_);
        ImGui::TextDisabled("%s", Text(anomaly::MessageId::SettingsRepositoriesEnableHint));
        ImGui::Spacing();
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(WarningColor(), "%s",
            Text(anomaly::MessageId::SettingsRepositoriesWarning));
        ImGui::PopTextWrapPos();
        ImGui::Spacing();

        // Live channel status from the coordinator snapshot.
        const auto& repository = model_.Snapshot().repository;
        const std::string online = std::to_string(repository.online_sources);
        const std::string cached = std::to_string(repository.cached_sources);
        const std::array<std::string_view, 2> source_arguments{online, cached};
        ImGui::TextDisabled("%s", DisplayRepositoryState(repository.state));
        ImGui::SameLine(0.0f, 12.0f);
        ImGui::TextDisabled("%s",
            Format(anomaly::MessageId::SettingsRepositoriesSources, source_arguments).c_str());
        ImGui::Separator();
        ImGui::Spacing();

        // One editable row per channel.
        int remove_index = -1;
        for (std::size_t index = 0; index < repo_editor_rows_.size(); ++index) {
            ImGui::PushID(static_cast<int>(index));
            auto& row = repo_editor_rows_[index];
            anomaly::glass::Switch("##channel-enabled", &row.enabled);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", Text(anomaly::MessageId::SettingsRepositoriesToggleHint));
            }
            ImGui::SameLine();
            const float remove_width = 34.0f;
            ImGui::SetNextItemWidth(
                AvailableItemWidth(remove_width + ImGui::GetStyle().ItemSpacing.x));
            ImGui::InputTextWithHint("##channel-url",
                Text(anomaly::MessageId::SettingsRepositoriesUrlHint),
                row.url.data(), row.url.size());
            ImGui::SameLine();
            if (DrawShellIconButton("remove-channel", ShellGlyph::Close,
                    Text(anomaly::MessageId::SettingsRepositoriesRemove))) {
                remove_index = static_cast<int>(index);
            }
            ImGui::PopID();
        }
        if (remove_index >= 0) {
            repo_editor_rows_.erase(repo_editor_rows_.begin() + remove_index);
        }
        if (repo_editor_rows_.empty()) {
            ImGui::TextDisabled("%s", Text(anomaly::MessageId::SettingsRepositoriesEmpty));
        }

        ImGui::Spacing();
        const std::string add_label = anomaly::StableDisplayLabel(
            "+  " + std::string(Text(anomaly::MessageId::SettingsRepositoriesAdd)),
            "repo-add-channel");
        if (ImGui::Button(add_label.c_str())) {
            repo_editor_rows_.emplace_back();
        }
        ImGui::EndDisabled();

        ImGui::Separator();
        const bool dirty = RepositoryEditorDirty();
        ImGui::BeginDisabled(!dirty || repo_editor_save_pending_);
        if (PrimaryButton(StableLabel(anomaly::MessageId::SettingsRepositoriesApply,
                "repo-apply").c_str(), ImVec2(0.0f, 32.0f))) {
            ApplyRepositoryEditor();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!dirty || repo_editor_save_pending_);
        if (ImGui::Button(StableLabel(anomaly::MessageId::SettingsRepositoriesReset,
                "repo-reset").c_str(), ImVec2(0.0f, 32.0f))) {
            LoadRepositoryEditor(repo_editor_baseline_);
            repo_editor_status_.clear();
        }
        ImGui::EndDisabled();
        if (!repo_editor_status_.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(repo_editor_status_failure_ ? ErrorColor() : InfoColor(),
                "%s", repo_editor_status_.c_str());
        }
    }

    bool DrawSettingsSection(const SettingsSection section) {
        if (!settings_draft_) return false;
        auto& values = *settings_draft_;
        bool visible{};
        settings_drawing_section_ = section;
        settings_section_heading_drawn_ = false;
        const auto heading = [&] {
            if (!settings_section_heading_drawn_) {
                ImGui::SetWindowFontScale(1.3f);
                ImGui::TextUnformatted(SettingsSectionName(section));
                ImGui::SetWindowFontScale(1.0f);
                ImGui::Spacing();
                settings_section_heading_drawn_ = true;
            }
            visible = true;
        };
        const auto row = [&](auto&&... arguments) {
            visible = DrawSettingRow(std::forward<decltype(arguments)>(arguments)...) || visible;
        };

        switch (section) {
        case SettingsSection::Interface:
            row("interface.language", Text(anomaly::MessageId::SettingsLanguage),
                Text(anomaly::MessageId::SettingsLanguageHint), "locale language", [&] {
                    if (anomaly::glass::BeginCombo(
                            "##value", LanguagePreferenceLabel(values.interface_language))) {
                        constexpr std::array<anomaly::LanguagePreference, 3> options{
                            anomaly::LanguagePreference::Auto,
                            anomaly::LanguagePreference::EnUs,
                            anomaly::LanguagePreference::ZhCn};
                        constexpr std::array<std::string_view, 3> ids{
                            "language-auto", "language-en-us", "language-zh-cn"};
                        for (std::size_t index = 0; index < options.size(); ++index) {
                            const std::string option = anomaly::StableDisplayLabel(
                                LanguagePreferenceLabel(options[index]), ids[index]);
                            if (ImGui::Selectable(option.c_str(),
                                    values.interface_language == options[index])) {
                                values.interface_language = options[index];
                            }
                        }
                        ImGui::EndCombo();
                    }
                }, Text(anomaly::MessageId::SettingsRestartRequired));
            row("interface.palette", Text(anomaly::MessageId::SettingsPalette),
                Text(anomaly::MessageId::SettingsPaletteHint),
                "palette theme color moss aurora ember paper naiwa anomalyhub custom", [&] {
                    if (anomaly::glass::BeginCombo("##value", PaletteLabel(values.interface_palette))) {
                        constexpr std::array<anomaly::PlatformUiPalette, 7> options{
                            anomaly::PlatformUiPalette::Moss,
                            anomaly::PlatformUiPalette::Aurora,
                            anomaly::PlatformUiPalette::Ember,
                            anomaly::PlatformUiPalette::Paper,
                            anomaly::PlatformUiPalette::Naiwa,
                            anomaly::PlatformUiPalette::AnomalyHub,
                            anomaly::PlatformUiPalette::Custom};
                        constexpr std::array<std::string_view, 7> ids{
                            "palette-moss", "palette-aurora", "palette-ember",
                            "palette-paper", "palette-naiwa", "palette-anomalyhub",
                            "palette-custom"};
                        for (std::size_t index = 0; index < options.size(); ++index) {
                            const std::string option = anomaly::StableDisplayLabel(
                                PaletteLabel(options[index]), ids[index]);
                            if (ImGui::Selectable(option.c_str(),
                                    values.interface_palette == options[index])) {
                                values.interface_palette = options[index];
                            }
                        }
                        ImGui::EndCombo();
                    }
                });
            if (values.interface_palette == anomaly::PlatformUiPalette::Custom) {
                const auto color_row = [&](const char* id, const anomaly::MessageId label,
                                           const anomaly::MessageId hint, const char* keywords,
                                           anomaly::PlatformUiColor& color) {
                    row(id, Text(label), Text(hint), keywords, [&] {
                        std::array channels{color.red, color.green, color.blue};
                        if (ImGui::ColorEdit3("##value", channels.data())) {
                            color = {channels[0], channels[1], channels[2], 1.0f};
                        }
                    });
                };
                color_row("interface.custom_accent",
                    anomaly::MessageId::SettingsCustomAccent,
                    anomaly::MessageId::SettingsCustomAccentHint,
                    "custom palette accent highlight selection color",
                    values.interface_custom_colors.accent);
                color_row("interface.custom_text",
                    anomaly::MessageId::SettingsCustomText,
                    anomaly::MessageId::SettingsCustomTextHint,
                    "custom palette text foreground color",
                    values.interface_custom_colors.text);
                color_row("interface.custom_window_background",
                    anomaly::MessageId::SettingsCustomWindowBackground,
                    anomaly::MessageId::SettingsCustomWindowBackgroundHint,
                    "custom palette window navigation background color",
                    values.interface_custom_colors.window_background);
                color_row("interface.custom_child_background",
                    anomaly::MessageId::SettingsCustomChildBackground,
                    anomaly::MessageId::SettingsCustomChildBackgroundHint,
                    "custom palette content panel control background color",
                    values.interface_custom_colors.child_background);
                color_row("interface.custom_border",
                    anomaly::MessageId::SettingsCustomBorder,
                    anomaly::MessageId::SettingsCustomBorderHint,
                    "custom palette border outline separator color",
                    values.interface_custom_colors.border);
            }
            // 自定义背景图：两个控件，选完即时生效。贴纸只由编辑器排版，这里保存
            // 时整份文档写回，因此不会动到贴纸。放在自定义配色之外，任何配色都能用。
            row("interface.background_image", Text(anomaly::MessageId::SettingsBackgroundImage),
                Text(anomaly::MessageId::SettingsBackgroundImageHint),
                "custom background wallpaper image pick file", [&] {
                    if (!theme_layout_applied_ || !theme_layout_applied_->available) {
                        ImGui::TextDisabled("%s",
                            Text(anomaly::MessageId::SettingsThemeLayoutUnavailable));
                        return;
                    }
                    // 背景是全局设置：勾选框开关，中间选图，右侧只选填充方式。取消勾选
                    // 后通用布局里不留背景，主题自带的那张壁纸自然回来。
                    // The cell's left edge, so the fill-mode combo can size itself to
                    // what this line has left. ImGui measures the content region
                    // against the window rather than the table cell, so any
                    // window-relative width runs the control past the column.
                    const float line_start = ImGui::GetCursorPosX();
                    constexpr int disabled =
                        static_cast<int>(anomaly::PlatformUiBackgroundMode::Disabled);
                    constexpr int crop =
                        static_cast<int>(anomaly::PlatformUiBackgroundMode::Crop);
                    bool enabled = theme_background_mode_ != disabled;
                    if (anomaly::glass::Switch("##background-enabled", &enabled)) {
                        // 从关闭切到开启时默认用裁剪。
                        const int next = enabled
                            ? (theme_background_mode_ == disabled ? crop
                                                                  : theme_background_mode_)
                            : disabled;
                        std::scoped_lock lock(theme_layout_write_mutex_);
                        theme_background_mode_request_ = next;
                        theme_background_mode_ = next;
                        // Hold the control on the new value until the worker has
                        // written it: the applied layout still reports the old one.
                        theme_background_mode_dirty_ = true;
                        theme_wait_condition_.notify_all();
                    }
                    ImGui::SameLine();
                    const std::string open = StableLabel(
                        anomaly::MessageId::SettingsBackgroundOpen, "background-open");
                    // The request slot stays occupied while the dialog is up, so the
                    // button reads as busy instead of looking dead.
                    bool dialog_pending = false;
                    {
                        std::scoped_lock lock(theme_layout_write_mutex_);
                        dialog_pending = theme_picker_dialog_request_ != nullptr;
                    }
                    ImGui::BeginDisabled(dialog_pending);
                    if (ImGui::Button(open.c_str())) {
                        // Hand the dialog to the picker thread and return, so the
                        // frame finishes and the game keeps rendering.
                        std::scoped_lock lock(theme_layout_write_mutex_);
                        theme_picker_dialog_request_ = std::make_shared<ThemeBackgroundPick>();
                        theme_wait_condition_.notify_all();
                    }
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    // Whatever this line has left, so the trio ends exactly where
                    // every other row's single control ends.
                    ImGui::SetNextItemWidth((std::max)(
                        48.0f, Scaled(238.0f) - (ImGui::GetCursorPosX() - line_start)));
                    const std::array<const char*, 3> modes{
                        Text(anomaly::MessageId::SettingsBackgroundModeCenter),
                        Text(anomaly::MessageId::SettingsBackgroundModeCrop),
                        Text(anomaly::MessageId::SettingsBackgroundModeStretch)};
                    int mode = std::clamp(theme_background_mode_, 1, 3) - 1;
                    // The row label already names the control and the hint beside
                    // it was removed, so the combo carries no visible caption.
                    if (ImGui::Combo("##background-mode", &mode, modes.data(),
                            static_cast<int>(modes.size()))) {
                        // 填充方式同样是全局设置，交给 worker 落到通用布局里。
                        std::scoped_lock lock(theme_layout_write_mutex_);
                        theme_background_mode_request_ = mode + 1;
                        theme_background_mode_ = mode + 1;
                        theme_background_mode_dirty_ = true;
                        theme_wait_condition_.notify_all();
                    }
                    // 成功/失败都回显，失败时给出具体原因。
                    std::shared_ptr<ThemeBackgroundPick> pick;
                    std::shared_ptr<std::string> write;
                    {
                        std::scoped_lock lock(theme_layout_write_mutex_);
                        pick = std::exchange(theme_background_pick_result_, nullptr);
                        write = std::exchange(theme_layout_write_result_, nullptr);
                    }
                    const std::string* failure = nullptr;
                    if (write && !write->empty()) failure = write.get();
                    if (pick && !pick->cancelled && !pick->message.empty()) {
                        failure = &pick->message;
                    }
                    if (failure) {
                        const std::array<std::string_view, 1> arguments{*failure};
                        ImGui::TextColored(ErrorColor(), "%s", Format(
                            anomaly::MessageId::SettingsBackgroundFailed, arguments).c_str());
                    } else if (pick && !pick->cancelled) {
                        ImGui::TextColored(AccentColor(), "%s",
                            Text(anomaly::MessageId::SettingsBackgroundApplied));
                    }
                });
            // The background is global, so the veil over it is global too: this row
            // writes the shared layout instead of the saved preferences, which is
            // why it sits beside the picture it dims.
            row("interface.background_visibility",
                Text(anomaly::MessageId::SettingsBackgroundVisibility),
                Text(anomaly::MessageId::SettingsBackgroundVisibilityHint),
                "veil opacity dim wallpaper readability", [&] {
                    int value = static_cast<int>(std::lround(std::clamp(
                        theme_surface_opacity_edit_.value_or(theme_surface_opacity_),
                        anomaly::kPlatformUiLayoutSurfaceOpacityMinimum, 1.0f) * 100.0f));
                    if (anomaly::glass::SliderInt("##value", &value,
                            static_cast<int>(
                                anomaly::kPlatformUiLayoutSurfaceOpacityMinimum * 100.0f),
                            100, "%d%%")) {
                        // Dragging only holds a pending value, exactly like the
                        // scale slider: committing the veil writes the shared
                        // layout and reloads the theme, so it waits for the
                        // release instead of running once per frame.
                        theme_surface_opacity_edit_ = static_cast<float>(value) / 100.0f;
                    }
                    if (theme_surface_opacity_edit_ && !ImGui::IsItemActive() &&
                        !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                        const float chosen = *theme_surface_opacity_edit_;
                        theme_surface_opacity_edit_.reset();
                        std::scoped_lock lock(theme_layout_write_mutex_);
                        theme_surface_opacity_request_ = chosen;
                        // Hold the control on the value just committed until the
                        // worker has written and applied it.
                        theme_surface_opacity_ = chosen;
                        theme_surface_opacity_dirty_ = true;
                        theme_wait_condition_.notify_all();
                    }
                });
            row("interface.scale_percent", Text(anomaly::MessageId::SettingsInterfaceScale),
                Text(anomaly::MessageId::SettingsInterfaceScaleHint),
                "dpi font size zoom", [&] {
                    int value = static_cast<int>(settings_scale_edit_percent_.value_or(
                        values.interface_scale_percent));
                    if (anomaly::glass::SliderInt("##value", &value,
                            static_cast<int>(anomaly::kPlatformInterfaceScaleMinimumPercent),
                            static_cast<int>(anomaly::kPlatformInterfaceScaleMaximumPercent),
                            "%d%%")) {
                        constexpr int step = static_cast<int>(
                            anomaly::kPlatformInterfaceScaleStepPercent);
                        value = ((value + step / 2) / step) * step;
                        settings_scale_edit_percent_ = static_cast<std::uint32_t>(value);
                    }
                    if (settings_scale_edit_percent_ && !ImGui::IsItemActive() &&
                        !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                        values.interface_scale_percent = *settings_scale_edit_percent_;
                        settings_scale_edit_percent_.reset();
                    }
                }, Text(anomaly::MessageId::SettingsUiRebuild));
            row("interface.reduced_motion", Text(anomaly::MessageId::SettingsReduceMotion),
                Text(anomaly::MessageId::SettingsReduceMotionHint),
                "animation accessibility", [&] {
                    anomaly::glass::Switch("##value", &values.interface_reduced_motion);
                });
            row("interface.reduced_transparency",
                Text(anomaly::MessageId::SettingsReduceTransparency),
                Text(anomaly::MessageId::SettingsReduceTransparencyHint),
                "glass blur transparency contrast accessibility", [&] {
                    anomaly::glass::Switch("##value", &values.interface_reduced_transparency);
                });
            row("interface.remember_last_route", Text(anomaly::MessageId::SettingsRememberLastPage),
                Text(anomaly::MessageId::SettingsRememberLastPageHint),
                "startup route page", [&] {
                    anomaly::glass::Switch("##value", &values.interface_remember_last_route);
                });
            row("interface.horizontal_layout", Text(anomaly::MessageId::SettingsHorizontalLayout),
                Text(anomaly::MessageId::SettingsHorizontalLayoutHint),
                "experimental plugin card reel horizontal layout", [&] {
                    anomaly::glass::Switch("##value", &values.interface_horizontal_layout);
                });
            break;
        case SettingsSection::Input:
            CaptureSettingsHotkey();
            row("input.menu_toggle", Text(anomaly::MessageId::SettingsMenuToggle),
                Text(anomaly::MessageId::SettingsMenuToggleHint),
                "hotkey keyboard insert", [&] {
                    const std::string label = settings_hotkey_capture_ && !settings_hotkey_hide_all_
                        ? Text(anomaly::MessageId::SettingsPressKey)
                        : VirtualKeyName(values.input_menu_toggle);
                    if (ImGui::Button(label.c_str(), FillAvailableSize(0.0f))) {
                        BeginSettingsHotkeyCapture(false);
                    }
                });
            row("input.hide_all_toggle", Text(anomaly::MessageId::SettingsHideAllToggle),
                Text(anomaly::MessageId::SettingsHideAllToggleHint),
                "hotkey keyboard delete hide all overlay", [&] {
                    const std::string label = settings_hotkey_capture_ && settings_hotkey_hide_all_
                        ? Text(anomaly::MessageId::SettingsPressKey)
                        : VirtualKeyName(values.input_hide_all_toggle);
                    if (ImGui::Button(label.c_str(), FillAvailableSize(0.0f))) {
                        BeginSettingsHotkeyCapture(true);
                    }
                });
            row("input.gamepad_navigation", Text(anomaly::MessageId::SettingsGamepadNavigation),
                Text(anomaly::MessageId::SettingsGamepadNavigationHint),
                "controller", [&] { anomaly::glass::Switch("##value", &values.input_gamepad_navigation); });
            break;
        case SettingsSection::Updates:
            row("updates.channel", Text(anomaly::MessageId::SettingsUpdateChannel),
                Text(anomaly::MessageId::SettingsUpdateChannelHint),
                "stable preview nightly", [&] {
                    const auto channel = values.updates_channel;
                    const std::string stable = StableLabel(
                        anomaly::MessageId::SettingsStable, "channel-stable");
                    if (ImGui::RadioButton(
                            stable.c_str(), channel == anomaly::PlatformUpdateChannel::Stable)) {
                        values.updates_channel = anomaly::PlatformUpdateChannel::Stable;
                    }
                    ImGui::SameLine();
                    const std::string preview = StableLabel(
                        anomaly::MessageId::SettingsPreview, "channel-preview");
                    if (ImGui::RadioButton(
                            preview.c_str(), channel == anomaly::PlatformUpdateChannel::Preview)) {
                        values.updates_channel = anomaly::PlatformUpdateChannel::Preview;
                    }
                    ImGui::SameLine();
                    const std::string nightly = StableLabel(
                        anomaly::MessageId::SettingsNightly, "channel-nightly");
                    if (ImGui::RadioButton(
                            nightly.c_str(), channel == anomaly::PlatformUpdateChannel::Nightly)) {
                        values.updates_channel = anomaly::PlatformUpdateChannel::Nightly;
                    }
                });
            row("updates.automatic_check", Text(anomaly::MessageId::SettingsAutomaticUpdates),
                Text(anomaly::MessageId::SettingsAutomaticUpdatesHint),
                "repository network", [&] { anomaly::glass::Switch("##value", &values.updates_automatic_check); });
            row("updates.include_disabled", Text(anomaly::MessageId::SettingsIncludeDisabled),
                Text(anomaly::MessageId::SettingsIncludeDisabledHint),
                "repository profile", [&] { anomaly::glass::Switch("##value", &values.updates_include_disabled); });
            break;
        case SettingsSection::Diagnostics:
            row("diagnostics.log_level", Text(anomaly::MessageId::SettingsMinimumLogLevel),
                Text(anomaly::MessageId::SettingsLogLevelHint),
                "trace debug info warning error", [&] {
                    if (anomaly::glass::BeginCombo(
                            "##value", MinimumLogLevelLabel(values.diagnostics_log_level))) {
                        constexpr std::array<anomaly::PlatformMinimumLogLevel, 5> levels{
                            anomaly::PlatformMinimumLogLevel::Trace,
                            anomaly::PlatformMinimumLogLevel::Debug,
                            anomaly::PlatformMinimumLogLevel::Info,
                            anomaly::PlatformMinimumLogLevel::Warning,
                            anomaly::PlatformMinimumLogLevel::Error};
                        constexpr std::array<std::string_view, 5> ids{
                            "log-trace", "log-debug", "log-info", "log-warning", "log-error"};
                        for (std::size_t index = 0; index < levels.size(); ++index) {
                            const std::string label = anomaly::StableDisplayLabel(
                                MinimumLogLevelLabel(levels[index]), ids[index]);
                            if (ImGui::Selectable(label.c_str(),
                                    values.diagnostics_log_level == levels[index])) {
                                values.diagnostics_log_level = levels[index];
                            }
                        }
                        ImGui::EndCombo();
                    }
                });
            row("diagnostics.ring_capacity", Text(anomaly::MessageId::SettingsRingCapacity),
                Text(anomaly::MessageId::SettingsRingCapacityHint),
                "ring buffer capacity", [&] {
                    int value = static_cast<int>(values.diagnostics_ring_capacity);
                    if (ImGui::InputInt("##value", &value, 1000, 10000)) {
                        values.diagnostics_ring_capacity = static_cast<std::uint32_t>(
                            (std::max)(0, value));
                    }
                });
            break;
        case SettingsSection::Advanced:
            row("advanced.developer_mode", Text(anomaly::MessageId::SettingsDeveloperMode),
                Text(anomaly::MessageId::SettingsDeveloperModeHint),
                "services hooks memory nte", [&] {
                    anomaly::glass::Switch("##value", &values.advanced_developer_mode);
                });
            row("advanced.detailed_performance_diagnostics",
                Text(anomaly::MessageId::SettingsDetailedPerformanceDiagnostics),
                Text(anomaly::MessageId::SettingsDetailedPerformanceDiagnosticsHint),
                "performance timing render ui tick worker plugin", [&] {
                    anomaly::glass::Switch(
                        "##value", &values.advanced_detailed_performance_diagnostics);
                });
            break;
        case SettingsSection::About:
            if (SettingMatches(Text(anomaly::MessageId::SettingsRuntimeIdentity),
                    Text(anomaly::MessageId::SettingsBuildVersions),
                    "about version sdk profile github discord contact")) {
                heading();
                if (ImGui::BeginTable("##about", 2,
                        ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                            ImGuiTableFlags_SizingStretchProp)) {
                    const auto fact = [this](const char* label, const std::string& value) {
                        ImGui::TableNextRow(ImGuiTableRowFlags_None, 38.0f);
                        ImGui::TableNextColumn(); ImGui::TextDisabled("%s", label);
                        ImGui::TableNextColumn(); ImGui::TextUnformatted(
                            value.empty() ? Text(anomaly::MessageId::CommonUnavailable) : value.c_str());
                    };
                    fact(Text(anomaly::MessageId::SettingsRuntime),
                        model_.Snapshot().diagnostics.runtime_version);
                    fact(Text(anomaly::MessageId::SettingsSdkApi),
                        "V" + std::to_string(ANOMALY_PLUGIN_API_V1_MAJOR));
                    fact(Text(anomaly::MessageId::SettingsRepository),
                        DisplayRepositoryState(model_.Snapshot().repository.state));
                    ImGui::TableNextRow(ImGuiTableRowFlags_None, 38.0f);
                    ImGui::TableNextColumn();
                    ImGui::TextDisabled(
                        "%s", Text(anomaly::MessageId::SettingsProjectRepository));
                    ImGui::TableNextColumn();
                    if (contact_ && ImGui::TextLink(contact_->repository_label.c_str())) {
                        pending_external_url_ = contact_->repository_url;
                    } else if (!contact_) {
                        ImGui::TextUnformatted(Text(anomaly::MessageId::CommonUnavailable));
                    }
                    ImGui::TableNextRow(ImGuiTableRowFlags_None, 38.0f);
                    ImGui::TableNextColumn();
                    ImGui::TextDisabled("%s", Text(anomaly::MessageId::SettingsDiscord));
                    ImGui::TableNextColumn();
                    if (contact_ && !contact_->discord_label.empty() &&
                        !contact_->discord_url.empty()) {
                        if (ImGui::TextLink(contact_->discord_label.c_str())) {
                            pending_external_url_ = contact_->discord_url;
                        }
                    } else {
                        ImGui::TextUnformatted(Text(anomaly::MessageId::CommonUnavailable));
                    }
                    ImGui::EndTable();
                }
            }
            break;
        }
        return visible;
    }

    void QueueSettingsSave(const std::optional<Route> route_after_save = std::nullopt) {
        if (!settings_draft_ || settings_save_pending_) return;
            settings_validation_errors_ = anomaly::ValidatePlatformSettings(*settings_draft_);
        if (!settings_validation_errors_.empty()) return;
        anomaly::PlatformSettingsApplyRequest request;
        request.expected_revision = settings_base_revision_;
        request.values = *settings_draft_;
        pending_settings_apply_ = request;
        settings_save_pending_ = true;
        settings_route_after_save_ = route_after_save;
    }

    void DiscardSettingsDraft() {
        if (!settings_snapshot_.ready) return;
        settings_draft_ = settings_snapshot_.values;
        settings_scale_edit_percent_.reset();
        settings_base_revision_ = settings_snapshot_.revision;
        settings_apply_error_.clear();
        settings_validation_errors_.clear();
        settings_hotkey_capture_ = false;
        ApplySettingsPreview();
    }

    void DrawSettingsLeavePopup() {
        const std::string popup_title = StableLabel(
            anomaly::MessageId::SettingsLeaveTitle, "settings-leave-popup");
        if (settings_leave_popup_requested_) {
            ImGui::OpenPopup(popup_title.c_str());
            settings_leave_popup_requested_ = false;
        }
        if (!ImGui::BeginPopupModal(popup_title.c_str(), nullptr,
                ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
            return;
        }
        ImGui::TextUnformatted(Text(anomaly::MessageId::SettingsLeaveMessage));
        ImGui::Spacing();
        const std::string keep_editing = StableLabel(
            anomaly::MessageId::CommonKeepEditing, "settings-keep-editing");
        if (ImGui::Button(keep_editing.c_str())) {
            settings_pending_route_.reset();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        const std::string discard = StableLabel(
            anomaly::MessageId::CommonDiscard, "settings-discard-leave");
        if (ImGui::Button(discard.c_str())) {
            const auto route = settings_pending_route_;
            settings_pending_route_.reset();
            DiscardSettingsDraft();
            ImGui::CloseCurrentPopup();
            if (route) Navigate(*route);
        }
        ImGui::SameLine();
        const auto errors = settings_draft_
            ? anomaly::ValidatePlatformSettings(*settings_draft_)
            : std::vector<anomaly::PlatformSettingsValidationError>{};
        ImGui::BeginDisabled(!settings_pending_route_ || !errors.empty() || settings_save_pending_);
        const std::string save = StableLabel(settings_save_pending_
                ? anomaly::MessageId::CommonSavingEllipsis
                : anomaly::MessageId::CommonSave,
            "settings-save-leave");
        if (PrimaryButton(save.c_str())) {
            QueueSettingsSave(settings_pending_route_);
            settings_pending_route_.reset();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::EndPopup();
    }

    // Faux bold: the run drawn twice, skipped when it wrapped.
    void DrawNoticeEmphasis(const std::string& text) const {
        ImGui::TextUnformatted(text.c_str());
        if (ImGui::GetItemRectSize().y > ImGui::GetTextLineHeight() * 1.6f) return;
        const ImVec2 origin = ImGui::GetItemRectMin();
        ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(), ImGui::GetFontSize(),
            ImVec2(origin.x + std::max(0.5f, Scaled(0.5f)), origin.y),
            ImGui::GetColorU32(ImGuiCol_Text), text.c_str());
    }

    // One line sequence, so emphasis and links stay inside the sentence.
    void DrawNoticeRuns(const std::vector<anomaly::NoticeRun>& runs) {
        ImGui::PushTextWrapPos(0.0f);
        for (std::size_t index = 0; index < runs.size(); ++index) {
            if (index > 0) ImGui::SameLine(0.0f, 0.0f);
            const anomaly::NoticeRun& run = runs[index];
            switch (run.style) {
            case anomaly::NoticeRunStyle::Text:
                ImGui::TextUnformatted(run.text.c_str());
                break;
            case anomaly::NoticeRunStyle::Emphasis:
                DrawNoticeEmphasis(run.text);
                break;
            case anomaly::NoticeRunStyle::Code:
                ImGui::TextColored(kNoticeMutedInk, "%s", run.text.c_str());
                break;
            case anomaly::NoticeRunStyle::Link:
                ImGui::PushStyleColor(ImGuiCol_Text, kNoticeLinkInk);
                ImGui::TextUnformatted(run.text.c_str());
                ImGui::PopStyleColor();
                if (ImGui::IsItemHovered()) {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    ImGui::SetTooltip("%s", run.url.c_str());
                }
                if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
                    pending_external_url_ = run.url;
                }
                break;
            }
        }
        ImGui::PopTextWrapPos();
    }

    // Draws the Markdown subset; unknown kinds fall back to a paragraph.
    void DrawNoticeDocument(const anomaly::NoticeDocument& document) {
        // Baked tiers, not window scaling: scaling a baked atlas blurs the glyphs.
        const float ui_scale = PlatformUiScale();
        ImFont* const body_font = ue5mem::PlatformUiFontForScale(ui_scale * 1.12f);
        ImFont* const heading_font = ue5mem::PlatformUiFontForScale(ui_scale * 1.55f);
        ImFont* const subheading_font = ue5mem::PlatformUiFontForScale(ui_scale * 1.28f);
        const auto draw_block = [&](const anomaly::NoticeBlock& block) {
            ImFont* font = body_font;
            if (block.kind == anomaly::NoticeBlockKind::Heading) font = heading_font;
            else if (block.kind == anomaly::NoticeBlockKind::Subheading) font = subheading_font;
            const bool pushed = font != nullptr;
            if (pushed) ImGui::PushFont(font);
            switch (block.kind) {
            case anomaly::NoticeBlockKind::Heading:
                DrawNoticeRuns(block.runs);
                ImGui::Spacing();
                break;
            case anomaly::NoticeBlockKind::Subheading:
                DrawNoticeRuns(block.runs);
                ImGui::Spacing();
                break;
            case anomaly::NoticeBlockKind::Paragraph:
                DrawNoticeRuns(block.runs);
                ImGui::Spacing();
                break;
            case anomaly::NoticeBlockKind::Bullet:
                ImGui::Bullet();
                ImGui::SameLine();
                DrawNoticeRuns(block.runs);
                ImGui::Spacing();
                break;
            case anomaly::NoticeBlockKind::Numbered:
                ImGui::TextUnformatted(block.marker.c_str());
                ImGui::SameLine();
                DrawNoticeRuns(block.runs);
                ImGui::Spacing();
                break;
            case anomaly::NoticeBlockKind::Separator:
                ImGui::Separator();
                break;
            }
            if (pushed) ImGui::PopFont();
        };
        for (const anomaly::NoticeBlock& block : document.blocks) {
            if (block.alert == anomaly::NoticeAlert::None) {
                draw_block(block);
                continue;
            }
            // Alert lines are indented and carry a rule, so consecutive blocks
            // read as one callout. A caution or warning is the one thing on the
            // card that must be impossible to skim past, so it is set in gold and
            // marked with the bright yellow rule; the informational alerts keep
            // the body ink and only mark themselves with a muted rule.
            const bool severe = block.alert == anomaly::NoticeAlert::Caution ||
                block.alert == anomaly::NoticeAlert::Warning;
            const ImVec4 alert_ink = severe ? kNoticeCautionInk : kNoticeInk;
            const float indent = Scaled(14.0f);
            const ImVec2 start = ImGui::GetCursorScreenPos();
            ImGui::PushStyleColor(ImGuiCol_Text, alert_ink);
            ImGui::Indent(indent);
            draw_block(block);
            ImGui::Unindent(indent);
            ImGui::PopStyleColor();
            const ImVec2 end = ImGui::GetCursorScreenPos();
            ImGui::GetWindowDrawList()->AddRectFilled(
                ImVec2(start.x, start.y - Scaled(2.0f)),
                ImVec2(start.x + Scaled(3.0f), end.y - Scaled(4.0f)),
                ImGui::GetColorU32(severe ? kNoticeCautionMark : kNoticeMutedInk),
                Scaled(1.5f));
        }
    }

    // First-launch gate: modal, no close button, no Escape.
    void DrawFirstRunNoticePopup(const bool pending) {
        if (!pending) {
            notice_popup_opened_ = false;
            return;
        }
        // Id is not localized; the document heading is the title.
        constexpr const char* kNoticePopupId = "first-run-notice";
        if (!notice_popup_opened_) {
            ImGui::OpenPopup(kNoticePopupId);
            notice_popup_opened_ = true;
        }
        // Sized against the viewport, not the shell: while the notice stands the
        // shell window is a 1x1 stub.
        const ImVec2 viewport_size = ImGui::GetMainViewport()->Size;
        const float modal_width = std::min(
            Scaled(700.0f), std::max(Scaled(360.0f), viewport_size.x - Scaled(48.0f)));
        const float modal_height = std::min(
            Scaled(620.0f), std::max(Scaled(320.0f), viewport_size.y - Scaled(56.0f)));
        ImGui::SetNextWindowSize(ImVec2(modal_width, modal_height), ImGuiCond_Appearing);
        // Centred on the viewport: there is no shell to anchor to.
        const ImGuiViewport* const viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(
            ImVec2(viewport->Pos.x + viewport->Size.x * 0.5f,
                viewport->Pos.y + viewport->Size.y * 0.5f),
            ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        // No Escape handling and no close button.
        if (!ImGui::BeginPopupModal(kNoticePopupId, nullptr,
                ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                    ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                    // Only the body scrolls; the footer stays put.
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
            return;
        }
        // The card floats on the game frame, with no themed shell behind it to
        // carry the palette's ink, so it names its own pane. The options below
        // are this card's alone -- an own copy of SurfaceOptions handed to
        // RegisterWindowSurface, exactly as a plugin window does it -- so the
        // shell's surfaces and the plugin windows keep resolving theirs and are
        // untouched. The material matches a plugin window over the game (deep
        // backdrop, heavy face, soft rim, and the variant's own saturation); only
        // the veil is a few points stronger, because near-black type needs a
        // paler face than a dark-ink window does.
        anomaly::glass::SurfaceOptions surface;
        surface.variant = anomaly::glass::Variant::Regular;
        surface.rounding = ImGui::GetStyle().PopupRounding;
        surface.scale = ImGui::GetIO().FontGlobalScale > 0.0f
            ? ImGui::GetIO().FontGlobalScale : 1.0f;
        surface.clip = false;
        surface.shadow = true;
        surface.tint = kNoticePaneTint;
        surface.tint_strength = 0.56f;
        surface.face_blur = 2.0f;
        surface.rim_blur = 1.7f;
        surface.deep_backdrop = true;
        anomaly::glass::RegisterWindowSurface(surface);
        ImGui::PushStyleColor(ImGuiCol_Text, kNoticeInk);
        ImFont* const footer_font = ue5mem::PlatformUiFontForScale(PlatformUiScale() * 1.12f);
        const bool footer_pushed = footer_font != nullptr;
        if (footer_pushed) ImGui::PushFont(footer_font);
        const float button_height = std::max(Scaled(40.0f), ImGui::GetFrameHeight());
        const float agree_height = std::max(ImGui::GetFrameHeight(), anomaly::glass::SwitchSize().y);
        if (footer_pushed) ImGui::PopFont();
        // Reserve the actual footer rows and leave ten logical pixels below the buttons.
        const float footer_height = agree_height + button_height +
            ImGui::GetStyle().ItemSpacing.y * 3.0f + Scaled(10.0f) - ImGui::GetStyle().WindowPadding.y;
        const float body_height = std::max(
            Scaled(110.0f), ImGui::GetContentRegionAvail().y - footer_height);
        ImGui::BeginChild("FirstRunNoticeBody", ImVec2(0.0f, body_height), false);
        if (notice_document_ != nullptr) {
            DrawNoticeDocument(*notice_document_);
        } else {
            // Missing document: show the expected path, keep the gate closed.
            ImGui::TextColored(kNoticeDangerInk, "!  %s",
                anomaly::NoticeDocumentPath(diagnostics_.runtime_root,
                    anomaly::kFirstRunNoticeDocument,
                    anomaly::LocaleName(diagnostics_.translator->locale()))
                    .string().c_str());
        }
        ImGui::EndChild();
        ImGui::PushStyleColor(ImGuiCol_Separator, ImVec4(0.0f, 0.0f, 0.0f, 0.14f));
        ImGui::Separator();
        ImGui::PopStyleColor();
        if (footer_pushed) ImGui::PushFont(footer_font);
        const std::string agree = StableLabel(
            anomaly::MessageId::NoticeAgree, "first-run-notice-agree");
        anomaly::glass::Switch(agree.c_str(), &notice_agreed_);
        const std::string exit_label =
            StableLabel(anomaly::MessageId::NoticeExit, "first-run-notice-exit");
        const std::string confirm_label =
            StableLabel(anomaly::MessageId::NoticeConfirm, "first-run-notice-confirm");
        const float frame_padding = ImGui::GetStyle().FramePadding.x * 2.0f;
        const float button_width = std::max({Scaled(160.0f),
            ImGui::CalcTextSize(exit_label.c_str(), nullptr, true).x + frame_padding,
            ImGui::CalcTextSize(confirm_label.c_str(), nullptr, true).x + frame_padding});
        const ImVec2 button_size(button_width, button_height);
        const float spacing = Scaled(20.0f);
        const float footer_width = button_width * 2.0f + spacing;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
            std::max(0.0f, (ImGui::GetContentRegionAvail().x - footer_width) * 0.5f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, CapsuleRounding(button_size));
        const auto notice_button = [&](const std::string& label, const bool primary) {
            const auto& theme = ue5mem::PlatformUiTheme();
            ImGui::PushStyleColor(ImGuiCol_Button,
                primary ? AccentColor() : ImVec4(0.0f, 0.0f, 0.0f, 0.07f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                primary ? AccentColor() : ImVec4(0.0f, 0.0f, 0.0f, 0.12f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                primary ? ThemeColor(theme.accent_active) : ImVec4(0.0f, 0.0f, 0.0f, 0.18f));
            ImGui::PushStyleColor(ImGuiCol_Text, kClear);
            const bool pressed = ImGui::Button(label.c_str(), button_size);
            ImGui::PopStyleColor(4);
            // Centre the visible glyphs rather than the font's ascent/descent box.
            ImFont* const font = ImGui::GetFont();
            const float font_size = ImGui::GetFontSize();
            const float font_scale = font_size / font->FontSize;
            const char* const text_end = ImGui::FindRenderedTextEnd(label.c_str());
            ImVec2 ink_min(FLT_MAX, FLT_MAX), ink_max(-FLT_MAX, -FLT_MAX);
            float advance = 0.0f;
            for (const char* text = label.c_str(); text < text_end;) {
                unsigned int codepoint{};
                text += ImTextCharFromUtf8(&codepoint, text, text_end);
                const ImFontGlyph* const glyph = font->FindGlyph(static_cast<ImWchar>(codepoint));
                if (glyph->Visible) {
                    ink_min.x = std::min(ink_min.x, advance + glyph->X0 * font_scale);
                    ink_min.y = std::min(ink_min.y, glyph->Y0 * font_scale);
                    ink_max.x = std::max(ink_max.x, advance + glyph->X1 * font_scale);
                    ink_max.y = std::max(ink_max.y, glyph->Y1 * font_scale);
                }
                advance += glyph->AdvanceX * font_scale;
            }
            const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
            ImGui::GetWindowDrawList()->AddText(font, font_size,
                ImVec2((min.x + max.x - ink_min.x - ink_max.x) * 0.5f,
                    (min.y + max.y - ink_min.y - ink_max.y) * 0.5f),
                ImGui::GetColorU32(primary ? ThemeColor(theme.inverse_text) : kNoticeInk),
                label.c_str(), text_end);
            return pressed;
        };
        if (notice_button(exit_label, false)) {
            notice_agreed_ = false;
            notice_popup_opened_ = false;
            ImGui::CloseCurrentPopup();
            CloseManagementShell();
        }
        ImGui::SameLine(0.0f, spacing);
        ImGui::BeginDisabled(!notice_agreed_);
        if (notice_button(confirm_label, true)) {
            AcceptNotice();
            notice_popup_opened_ = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::PopStyleVar();
        if (footer_pushed) ImGui::PopFont();
        ImGui::PopStyleColor();
        ImGui::EndPopup();
    }

    void DrawSettingsShell() {
        const std::string subtitle = settings_snapshot_.ready
            ? std::string{}
            : std::string(Text(anomaly::MessageId::SettingsProviderUnavailable));
        DrawShellPageHeader(Text(anomaly::MessageId::ShellRouteSettings), subtitle,
            [](const ImVec2&, const ImVec2&) {});
        if (!settings_snapshot_.ready || !settings_draft_) {
            BeginShellBodyChild("PlatformSettingsRoute");
            ImGui::SetCursorPosY(
                std::max(Scaled(32.0f), ImGui::GetContentRegionAvail().y * 0.16f));
            ImGui::TextColored(WarningColor(), "!  %s",
                Text(anomaly::MessageId::SettingsUnavailable));
            ImGui::PushTextWrapPos(
                std::min(Scaled(620.0f), ImGui::GetContentRegionAvail().x));
            ImGui::TextDisabled("%s", settings_snapshot_.reason.empty()
                ? Text(anomaly::MessageId::SettingsFacadeUnavailable)
                : settings_snapshot_.reason.c_str());
            ImGui::PopTextWrapPos();
            const std::string open_diagnostics = StableLabel(
                anomaly::MessageId::PluginsOpenDiagnostics, "settings-open-diagnostics");
            if (ImGui::Button(open_diagnostics.c_str())) {
                Navigate(Route::Diagnostics);
                model_.State().diagnostics_tab = DiagnosticTab::Overview;
            }
            ImGui::Separator();
            bool developer_mode = developer_mode_;
            const std::string developer_session = StableLabel(
                anomaly::MessageId::SettingsEnableDeveloperSession,
                "settings-developer-session");
            if (anomaly::glass::Switch(developer_session.c_str(), &developer_mode)) {
                SetDeveloperMode(developer_mode);
            }
            EndShellBodyChild();
            return;
        }

        settings_validation_errors_ = anomaly::ValidatePlatformSettings(*settings_draft_);
        ImGui::BeginChild("PlatformSettingsRoute", ImVec2(0.0f, 0.0f), false,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::BeginChild("PlatformSettingsSearch", ImVec2(0.0f, Scaled(48.0f)), false,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::SetCursorPos(Scaled(12.0f, 6.0f));
        SetAvailableItemWidth(16.0f, 520.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Scaled(30.0f), FieldPaddingY()));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, Scaled(10.0f));
        ImGui::InputTextWithHint("##settings-search", Text(anomaly::MessageId::SettingsSearchHint),
            settings_search_.data(), settings_search_.size());
        ImGui::PopStyleVar(2);
        ImGui::GetWindowDrawList()->AddText(
            FieldGlyphPosition(),
            ImGui::GetColorU32(ThemeColor(anomaly::PlatformUiTheme().text_muted)),
            ShellGlyphText(ShellGlyph::Search));
        ImGui::EndChild();

        ImGui::BeginChild("PlatformSettingsWorkspace", ImVec2(0.0f, 0.0f), false,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        constexpr std::array<SettingsSection, 6> sections{
            SettingsSection::Interface, SettingsSection::Input, SettingsSection::Updates,
            SettingsSection::Diagnostics, SettingsSection::Advanced, SettingsSection::About};
        const float rail_width = Scaled(
            layout_mode_ == LayoutMode::Wide ? 200.0f : 180.0f);
        BeginCardChild("PlatformSettingsSections", ImVec2(rail_width, 0.0f), 8.0f);
        std::size_t section_index = static_cast<std::size_t>(
            std::ranges::find(sections, settings_section_) - sections.begin());
        DrawLensRail("settings-sections", sections.size(), section_index,
            [&](const std::size_t index) {
                return anomaly::StableDisplayLabel(SettingsSectionName(sections[index]),
                    std::to_string(static_cast<int>(sections[index])));
            }, 40.0f);
        if (section_index < sections.size()) settings_section_ = sections[section_index];
        EndCardChild();
        ImGui::SameLine(0.0f, Scaled(10.0f));
        BeginCardChild("PlatformSettingsContent", ImVec2(0.0f, 0.0f), 16.0f, 0);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, Scaled(12.0f, 10.0f));
        bool any_visible{};
        if (settings_search_[0] == '\0') {
            any_visible = DrawSettingsSection(settings_section_);
        } else {
            for (const auto section : sections) {
                const bool section_visible = DrawSettingsSection(section);
                if (section_visible) ImGui::Spacing();
                any_visible = any_visible || section_visible;
            }
        }
        if (!any_visible) {
            ImGui::SetCursorPosY(Scaled(28.0f));
            const std::array<std::string_view, 1> search_arguments{
                std::string_view(settings_search_.data())};
            const std::string no_match = Format(
                anomaly::MessageId::SettingsNoSearchMatch, search_arguments);
            ImGui::TextDisabled("%s", no_match.c_str());
            const std::string clear_search = StableLabel(
                anomaly::MessageId::CommonClearSearch, "settings-clear-search");
            if (ImGui::Button(clear_search.c_str())) settings_search_.fill('\0');
        }
        ImGui::Dummy(ImVec2(0.0f, FloatingBarClearance()));
        ImGui::PopStyleVar();
        EndCardChild();
        ImGui::EndChild();

        ImGui::EndChild();
    }

    // Unsaved settings float as a glass bar in the bottom-right corner, beside
    // the tab bar, so the page never changes height while it is edited. In a
    // window too narrow for both it rises above the tab bar.
    void DrawSettingsDraftBar() {
        if (model_.State().route != Route::Settings || !settings_snapshot_.ready ||
            !settings_draft_) {
            return;
        }
        if (!SettingsDirty() && !settings_save_pending_ && settings_apply_error_.empty()) return;
        const auto& theme = anomaly::PlatformUiTheme();
        std::string status;
        ImVec4 status_ink = ThemeColor(theme.text_muted);
        if (!settings_apply_error_.empty()) {
            status = settings_apply_error_;
            status_ink = ErrorColor();
        } else if (!settings_validation_errors_.empty()) {
            const std::string error_count = std::to_string(settings_validation_errors_.size());
            const std::array<std::string_view, 1> error_arguments{error_count};
            status = Format(anomaly::MessageId::SettingsValidationErrors, error_arguments);
            status_ink = ErrorColor();
        } else {
            status = Text(settings_save_pending_
                ? anomaly::MessageId::SettingsSavingChanges
                : anomaly::MessageId::SettingsUnsavedChanges);
        }
        const float button_height = Scaled(36.0f);
        const float inset = Scaled(kTabBarInset + 2.0f);
        const float discard_width = Scaled(84.0f);
        const float save_width = Scaled(84.0f);
        const float gap = Scaled(8.0f);
        const float text_padding = Scaled(16.0f);
        status = Ellipsize(status, Scaled(320.0f));
        const float text_width = ImGui::CalcTextSize(status.c_str()).x;
        const float bar_width = text_padding + text_width + text_padding +
            discard_width + gap + save_width + inset;
        const float bar_height = button_height + inset * 2.0f;
        const ImVec2 window_position = ImGui::GetWindowPos();
        const ImVec2 window_size = ImGui::GetWindowSize();
        ImVec2 bar_min(
            std::round(window_position.x + window_size.x - Scaled(14.0f) - bar_width),
            std::round(tab_bar_rect_.GetCenter().y - bar_height * 0.5f));
        if (tab_bar_rect_.GetWidth() <= 0.0f || bar_min.x < tab_bar_rect_.Max.x + Scaled(12.0f)) {
            bar_min.y = std::round((tab_bar_rect_.GetWidth() > 0.0f ? tab_bar_rect_.Min.y
                : window_position.y + window_size.y) - Scaled(10.0f) - bar_height);
        }
        ImGui::SetCursorScreenPos(bar_min);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::BeginChild("PlatformSettingsDraftBar", ImVec2(bar_width, bar_height), false,
            ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar();
        ImDrawList* const list = ImGui::GetWindowDrawList();
        anomaly::glass::CaptureBackdrop(list);
        anomaly::glass::SurfaceOptions surface;
        surface.variant = anomaly::glass::Variant::Regular;
        surface.rounding = button_height * kTabBarRounding + inset;
        surface.scale = PlatformUiScale();
        surface.shadow = false;
        surface.tint_strength = anomaly::glass::DarkAppearance() ? 0.30f : 0.16f;
        anomaly::glass::DrawSurface(list, bar_min, Offset(bar_min, bar_width, bar_height), surface);
        list->AddText(Offset(bar_min, text_padding,
                (bar_height - ImGui::GetTextLineHeight()) * 0.5f),
            ImGui::GetColorU32(status_ink), status.c_str());

        ImGui::SetCursorScreenPos(Offset(bar_min,
            bar_width - inset - save_width - gap - discard_width, inset));
        ImGui::BeginDisabled(settings_save_pending_);
        const std::string discard = StableLabel(
            anomaly::MessageId::CommonDiscard, "settings-discard");
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, button_height * kTabBarRounding);
        ImGui::PushStyleColor(ImGuiCol_Button, InkColor(0.085f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, InkColor(0.085f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, InkColor(0.14f));
        const bool discard_pressed =
            ImGui::Button(discard.c_str(), ImVec2(discard_width, button_height));
        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar();
        if (discard_pressed) DiscardSettingsDraft();
        ImGui::EndDisabled();
        ImGui::SameLine(0.0f, gap);
        const bool stale = settings_base_revision_ != settings_snapshot_.revision;
        ImGui::BeginDisabled(
            settings_save_pending_ || !settings_validation_errors_.empty() || stale);
        const std::string save = StableLabel(settings_save_pending_
                ? anomaly::MessageId::CommonSaving
                : anomaly::MessageId::CommonSave,
            "settings-save");
        if (PrimaryButton(save.c_str(), ImVec2(save_width, button_height))) {
            QueueSettingsSave();
        }
        ImGui::EndDisabled();
        ImGui::EndChild();
    }

    void UpdateStatusToast() {
        if (status_.empty() || status_ == last_toast_status_) return;
        last_toast_status_ = status_;
        toast_status_ = status_;
        toast_failure_ = status_failure_;
        toast_expires_at_ = ImGui::GetTime() + 3.2;
    }

    void DrawStatusToast(const ImVec2 origin, const ImVec2 size) {
        if (toast_status_.empty() || ImGui::GetTime() >= toast_expires_at_) {
            toast_status_.clear();
            return;
        }
        const float text_width = ImGui::CalcTextSize(toast_status_.c_str()).x;
        const float minimum_width = Scaled(200.0f);
        const float width = std::min(std::max(minimum_width, text_width + Scaled(64.0f)),
            std::max(minimum_width, size.x - Scaled(28.0f)));
        const float height = Scaled(kPlatformToastHeight + 4.0f);
        const float margin = Scaled(kPlatformTabBarReserve + 2.0f);
        // The toast rises into place and fades out over its last quarter second.
        const double now = ImGui::GetTime();
        const float age = static_cast<float>(now - (toast_expires_at_ - 3.2));
        const float remaining = static_cast<float>(toast_expires_at_ - now);
        const bool motion = !anomaly::glass::ReduceMotion();
        const float enter = motion ? std::clamp(age / 0.22f, 0.0f, 1.0f) : 1.0f;
        const float eased = 1.0f - (1.0f - enter) * (1.0f - enter) * (1.0f - enter);
        const float fade = std::clamp(remaining / 0.25f, 0.0f, 1.0f) *
            (motion ? std::clamp(age / 0.12f, 0.0f, 1.0f) : 1.0f);
        const ImVec2 position = Offset(origin, (size.x - width) * 0.5f,
            size.y - height - margin + (1.0f - eased) * Scaled(16.0f));
        const ImVec4 color = toast_failure_ ? ErrorColor() : SuccessColor();
        const auto& theme = anomaly::PlatformUiTheme();
        ImDrawList* const draw_list = ImGui::GetForegroundDrawList();
        draw_list->PushClipRect(origin, Offset(origin, size.x, size.y), true);
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * fade);
        anomaly::glass::CaptureBackdrop(draw_list);
        DrawGlass(draw_list, position, Offset(position, width, height),
            anomaly::glass::Variant::Regular, (kPlatformToastHeight + 4.0f) * kTabBarRounding,
            true, false);
        const float text_y = (height - ImGui::GetTextLineHeight()) * 0.5f;
        draw_list->AddCircleFilled(Offset(position, Scaled(22.0f), height * 0.5f), Scaled(9.0f),
            ImGui::GetColorU32(ImVec4(color.x, color.y, color.z, 0.20f)));
        const char* const glyph =
            ShellGlyphText(toast_failure_ ? ShellGlyph::Warning : ShellGlyph::Check);
        const ImVec2 glyph_size = ImGui::CalcTextSize(glyph);
        draw_list->AddText(Offset(position, Scaled(22.0f) - glyph_size.x * 0.5f,
                height * 0.5f - glyph_size.y * 0.5f),
            ImGui::GetColorU32(color), glyph);
        draw_list->AddText(Offset(position, Scaled(42.0f), text_y),
            ImGui::GetColorU32(ThemeColor(theme.text)),
            Ellipsize(toast_status_, width - Scaled(56.0f)).c_str());
        ImGui::PopStyleVar();
        draw_list->PopClipRect();
    }

    void RequestOperationDetailsPopup() noexcept {
        operation_details_open_ = true;
        operation_details_popup_requested_ = true;
    }

    void DrawOperationDetailsPopup() {
        if (!operation_details_open_) return;
        const std::string popup_title = StableLabel(
            anomaly::MessageId::OperationDetails, "operation-details-popup");
        if (operation_details_popup_requested_) {
            ImGui::OpenPopup(popup_title.c_str());
            operation_details_popup_requested_ = false;
        }
        const ImVec2 host_size = ImGui::GetWindowSize();
        const float modal_width = std::min(640.0f, std::max(320.0f, host_size.x - 48.0f));
        const float modal_height = std::min(520.0f, std::max(220.0f, host_size.y - 48.0f));
        ImGui::SetNextWindowSize(ImVec2(modal_width, modal_height), ImGuiCond_Appearing);
        if (!ImGui::BeginPopupModal(popup_title.c_str(), &operation_details_open_,
                ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings)) {
            return;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            operation_details_open_ = false;
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            return;
        }
        const auto* operation = PresentedOperation();
        ImGui::SetWindowFontScale(1.12f);
        ImGui::TextUnformatted(Text(anomaly::MessageId::OperationDetails));
        ImGui::SetWindowFontScale(1.0f);
        ImGui::TextDisabled("%s", operation == nullptr
            ? Text(anomaly::MessageId::OperationNoneSelected)
            : OperationDisplayLabel(*operation).c_str());
        if (operation != nullptr && !operation->message.empty()) {
            ImGui::TextWrapped("%s", operation->message.c_str());
        }
        ImGui::Separator();
        if (operation != nullptr && ImGui::BeginTable("OperationDetails", 3,
                ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                    ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY |
                    ImGuiTableFlags_SizingStretchProp,
                ImVec2(0.0f, std::max(80.0f,
                    std::min(250.0f, ImGui::GetContentRegionAvail().y - 48.0f))))) {
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonPlugin),
                ImGuiTableColumnFlags_WidthStretch, 0.38f);
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonResult),
                ImGuiTableColumnFlags_WidthFixed, 92.0f);
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonReason),
                ImGuiTableColumnFlags_WidthStretch, 0.62f);
            ImGui::TableHeadersRow();
            for (const auto& plugin : operation->plugins) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn(); ImGui::TextUnformatted(plugin.plugin_id.c_str());
                ImGui::TableNextColumn();
                const bool failure = plugin.outcome == anomaly::PluginOperationOutcome::Failed;
                ImGui::TextColored(failure ? ErrorColor() : SuccessColor(), "%s",
                    Text(plugin.outcome == anomaly::PluginOperationOutcome::Succeeded
                        ? anomaly::MessageId::CommonSucceeded
                        : failure ? anomaly::MessageId::CommonFailed
                                  : anomaly::MessageId::CommonSkipped));
                ImGui::TableNextColumn();
                ImGui::TextWrapped("%s", plugin.message.empty()
                    ? anomaly::ToString(plugin.reason).data() : plugin.message.c_str());
            }
            ImGui::EndTable();
        }
        ImGui::Separator();
        const std::string close = StableLabel(
            anomaly::MessageId::CommonClose, "operation-details-close");
        const ImVec2 close_size = ImGui::CalcTextSize(close.c_str());
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(),
            ImGui::GetWindowContentRegionMax().x - close_size.x - ImGui::GetStyle().FramePadding.x * 2.0f));
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        if (ImGui::Button(close.c_str())) {
            operation_details_open_ = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    void DrawServices() {
        ImGui::TextUnformatted(Text(anomaly::MessageId::DeveloperServiceGraph));
        if (!diagnostics_.service_graph) {
            ImGui::TextDisabled("%s",
                Text(anomaly::MessageId::DeveloperServiceProviderUnavailable));
            return;
        }
        const auto graph = diagnostics_.service_graph();
        const std::array<std::string, 4> summary_values{
            graph.built ? "1" : "0",
            graph.blocking_startup_complete ? "1" : "0",
            graph.async_startup_complete ? "1" : "0",
            std::to_string(graph.error)};
        const std::array<std::string_view, 4> summary_arguments{
            summary_values[0], summary_values[1], summary_values[2], summary_values[3]};
        ImGui::TextDisabled("%s", Format(
            anomaly::MessageId::DeveloperServiceSummary, summary_arguments).c_str());
        if (ImGui::BeginTable("DeveloperServices", 7,
                ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY)) {
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonService));
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonState));
            ImGui::TableSetupColumn(Text(anomaly::MessageId::DeveloperServiceAffinity));
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonVersion));
            ImGui::TableSetupColumn(Text(anomaly::MessageId::DeveloperServiceStartMs));
            ImGui::TableSetupColumn(Text(anomaly::MessageId::DeveloperServiceStartThread));
            ImGui::TableSetupColumn(Text(anomaly::MessageId::DeveloperServiceStopThread));
            ImGui::TableHeadersRow();
            for (const auto& service : graph.services) {
                ImGui::TableNextRow(); ImGui::TableNextColumn(); ImGui::TextUnformatted(service.id.c_str());
                ImGui::TableNextColumn(); ImGui::TextUnformatted(ServiceStateName(service.state));
                ImGui::TableNextColumn(); ImGui::Text("%u", static_cast<unsigned>(service.affinity));
                ImGui::TableNextColumn(); ImGui::Text("%u", service.version);
                ImGui::TableNextColumn(); ImGui::Text("%.3f", service.startup_duration.count() / 1000.0);
                ImGui::TableNextColumn(); ImGui::Text("%llu", static_cast<unsigned long long>(service.start_thread_id));
                ImGui::TableNextColumn(); ImGui::Text("%llu", static_cast<unsigned long long>(service.stop_thread_id));
            }
            ImGui::EndTable();
        }
    }

    void DrawHooks() {
        ImGui::TextUnformatted(Text(anomaly::MessageId::DeveloperHooksTitle));
        const auto hooks = diagnostics_.hooks ? diagnostics_.hooks() : std::vector<anomaly::HookRecordView>{};
        if (hooks.empty()) {
            ImGui::TextDisabled("%s", Text(anomaly::MessageId::DeveloperHooksNone));
            return;
        }
        if (ImGui::BeginTable("DeveloperHooks", 5,
                ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY)) {
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonOwner));
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonLabel));
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonGeneration));
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonTarget));
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonState));
            ImGui::TableHeadersRow();
            for (const auto& hook : hooks) {
                ImGui::TableNextRow(); ImGui::TableNextColumn(); ImGui::TextUnformatted(hook.owner.c_str());
                ImGui::TableNextColumn(); ImGui::TextUnformatted(hook.label.c_str());
                ImGui::TableNextColumn(); ImGui::Text("%llu", static_cast<unsigned long long>(hook.generation));
                ImGui::TableNextColumn(); ImGui::Text("0x%llX", reinterpret_cast<unsigned long long>(hook.target));
                ImGui::TableNextColumn(); ImGui::TextUnformatted(Text(hook.enabled
                    ? anomaly::MessageId::CommonEnabled
                    : anomaly::MessageId::CommonDisabled));
            }
            ImGui::EndTable();
        }
    }

    void DrawMemory() {
        ImGui::TextUnformatted(Text(anomaly::MessageId::DeveloperMemoryTitle));
        ImGui::TextDisabled("%s", Text(anomaly::MessageId::DeveloperMemoryWarning));
        ImGui::Separator();
        ImGui::SetNextItemWidth(230.0f);
        ImGui::InputTextWithHint("##memory-address",
            Text(anomaly::MessageId::DeveloperMemoryAddressHint),
            address_.data(), address_.size());
        ImGui::SameLine();
        ImGui::SetNextItemWidth(110.0f);
        const std::string bytes_label = StableLabel(
            anomaly::MessageId::CommonBytes, "memory-read-bytes");
        ImGui::InputInt(bytes_label.c_str(), &read_size_, 16, 64);
        read_size_ = std::clamp(read_size_, 1, 4096);
        ImGui::SameLine();
        const std::string read = StableLabel(
            anomaly::MessageId::CommonRead, "memory-read");
        if (ImGui::Button(read.c_str())) read_requested_ = true;
        ImGui::SameLine();
        ImGui::TextDisabled("%s", memory_status_.c_str());
        ImGui::BeginChild("MemoryHex", ImVec2(0, 220), ImGuiChildFlags_Borders);
        for (std::size_t row = 0; row < bytes_.size(); row += 16) {
            ImGui::TextDisabled("%08llX", static_cast<unsigned long long>(last_address_ + row));
            ImGui::SameLine(100.0f);
            std::string hex;
            std::string ascii;
            for (std::size_t column = 0; column < 16; ++column) {
                if (row + column < bytes_.size()) {
                    char byte[4]{};
                    std::snprintf(byte, sizeof(byte), "%02X ", bytes_[row + column]);
                    hex += byte;
                    const auto value = bytes_[row + column];
                    ascii += value >= 32 && value < 127 ? static_cast<char>(value) : '.';
                } else {
                    hex += "   ";
                }
            }
            ImGui::TextUnformatted(hex.c_str());
            ImGui::SameLine(520.0f);
            ImGui::TextDisabled("%s", ascii.c_str());
        }
        ImGui::EndChild();
        ImGui::Spacing();
        ImGui::TextDisabled("%s", Text(anomaly::MessageId::DeveloperMemoryWrite));
        SetAvailableItemWidth(220.0f);
        ImGui::InputTextWithHint("##memory-write",
            Text(anomaly::MessageId::DeveloperMemoryHexHint),
            write_bytes_.data(), write_bytes_.size());
        ImGui::SameLine();
        const std::string patch_label = StableLabel(
            anomaly::MessageId::DeveloperMemoryPatchProtection, "memory-patch-protection");
        anomaly::glass::Switch(patch_label.c_str(), &patch_);
        ImGui::SameLine();
        const std::string apply = StableLabel(
            anomaly::MessageId::CommonApply, "memory-apply");
        if (ImGui::Button(apply.c_str())) RequestMemoryWrite();
    }

    void SetDeveloperMode(const bool enabled) noexcept {
        if (developer_mode_ == enabled) return;
        developer_mode_ = enabled;
        anomaly::SetHostUiDeveloperMode(enabled);
        anomaly::ReconcileUiStateSelection(
            model_.Snapshot(), model_.State(), developer_mode_);
    }

    bool HasPendingMutation(std::string_view subject, Mutation mutation) const {
        for (const auto& operation : model_.PendingOperations()) {
            if (!subject.empty() && operation.subject_id != subject &&
                std::none_of(operation.plugins.begin(), operation.plugins.end(),
                    [&](const auto& plugin) { return plugin.plugin_id == subject; })) {
                continue;
            }
            if (mutation != Mutation::None && operation.mutation != mutation) continue;
            if (subject.empty() && mutation == Mutation::None) continue;
            return true;
        }
        return false;
    }

    void Navigate(Route route) {
        if (model_.State().route == Route::Settings && route != Route::Settings &&
            SettingsDirty()) {
            settings_pending_route_ = route;
            settings_leave_popup_requested_ = true;
            return;
        }
        if (route == Route::NteCompatibility) {
            route = Route::Diagnostics;
            if (developer_mode_) {
                model_.State().diagnostics_tab = DiagnosticTab::Developer;
                developer_panel_ = DeveloperPanel::NteProfile;
            } else {
                model_.State().diagnostics_tab = DiagnosticTab::Overview;
            }
        }
        model_.State().route = route;
        if (diagnostics_.settings_record_route) {
            settings_route_to_record_ = std::string(anomaly::ToString(route));
        }
        if (route != Route::Plugins) compact_plugin_detail_pending_id_.clear();
        status_.clear();
        status_failure_ = false;
    }

    void RedirectHiddenNteCompatibilityRoute() {
        if (model_.State().route != Route::NteCompatibility) return;
        Navigate(Route::NteCompatibility);
    }

    void OpenPluginLogs(std::string_view plugin_id) {
        model_.State().route = Route::Diagnostics;
        model_.State().diagnostics_tab = DiagnosticTab::Logs;
        model_.State().diagnostics_plugin_id = std::string(plugin_id);
        status_ = Text(anomaly::MessageId::OperationLogsFiltered);
        status_failure_ = false;
    }

    void SubmitIntent(Intent intent, bool confirmed_submission = false) {
        const auto submission = model_.Submit(intent);
        if (!submission.accepted) {
            if (submission.code == anomaly::PlatformUiResultCode::PreflightRequired &&
                submission.preflight && !confirmed_submission) {
                confirmation_intent_ = std::move(intent);
                confirmation_plan_ = *submission.preflight;
                confirmation_popup_requested_ = true;
                return;
            }
            status_ = submission.reason.empty()
                ? std::string(anomaly::ToString(submission.code)) : submission.reason;
            status_failure_ = true;
            return;
        }
        status_ = Text(anomaly::MessageId::OperationSubmitted);
        status_failure_ = false;
        QueuedIntent queued{std::move(intent), submission.operation_id};
        if (submission.preflight) {
            queued.affected = submission.preflight->affected;
        }
        if (queued.affected.empty() && !queued.intent.subject_id.empty()) {
            queued.affected.push_back({queued.intent.subject_id, true, "requested object"});
        }
        for (const auto& affected : queued.affected) {
            const auto* plugin = model_.Snapshot().FindPlugin(affected.id);
            queued.generations.emplace(
                affected.id, plugin == nullptr ? 0 : plugin->generation);
        }
        queued.execution_state = std::make_shared<std::atomic<IntentExecutionState>>(
            IntentExecutionState::Pending);
        queued_intents_.push_back(std::move(queued));
    }

    void DismissConfirmation(const char* status) {
        confirmation_intent_.reset();
        confirmation_plan_ = {};
        confirmation_popup_requested_ = false;
        if (status != nullptr) {
            status_ = status;
            status_failure_ = false;
        }
    }

    void DrawConfirmationPopup() {
        const std::string popup_title = StableLabel(
            anomaly::MessageId::OperationConfirmTitle, "confirm-plugin-operation");
        if (confirmation_popup_requested_) {
            ImGui::OpenPopup(popup_title.c_str());
            confirmation_popup_requested_ = false;
        }
        if (!confirmation_intent_) return;
        const ImVec2 host_size = ImGui::GetWindowSize();
        const float modal_width = std::min(640.0f, std::max(320.0f, host_size.x - 48.0f));
        const float table_height = std::clamp(
            34.0f + static_cast<float>(confirmation_plan_.affected.size()) * 31.0f,
            66.0f, 252.0f);
        const float requested_height = std::min(
            520.0f, std::max(210.0f, 126.0f + table_height));
        const float modal_height = std::min(
            requested_height, std::max(220.0f, host_size.y - 48.0f));
        ImGui::SetNextWindowSize(ImVec2(modal_width, modal_height), ImGuiCond_Appearing);
        if (!ImGui::BeginPopupModal(popup_title.c_str(), nullptr,
                ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings)) return;

        const auto action_verb = [this](const Mutation mutation) -> const char* {
            switch (mutation) {
            case Mutation::Start: return Text(anomaly::MessageId::CommonStart);
            case Mutation::Stop: return Text(anomaly::MessageId::CommonStop);
            case Mutation::Reload:
            case Mutation::ReloadAll: return Text(anomaly::MessageId::CommonReload);
            case Mutation::Enable: return Text(anomaly::MessageId::CommonEnable);
            case Mutation::Disable: return Text(anomaly::MessageId::CommonDisable);
            case Mutation::SetVisible: return Text(anomaly::MessageId::CommonUpdate);
            case Mutation::None: return Text(anomaly::MessageId::CommonConfirm);
            }
            return Text(anomaly::MessageId::CommonConfirm);
        };
        const Mutation mutation = confirmation_plan_.mutation;
        const std::size_t affected_count = confirmation_plan_.affected.size();
        std::string title{Text(anomaly::MessageId::OperationConfirmTitle)};
        std::string consequence;
        if (mutation == Mutation::ReloadAll) {
            title = Text(anomaly::MessageId::OperationReloadAllTitle);
            consequence = Text(anomaly::MessageId::OperationReloadAllConsequence);
        } else if (!confirmation_plan_.reason.empty()) {
            consequence = confirmation_plan_.reason;
        } else {
            consequence = Text(anomaly::MessageId::OperationStateConsequence);
        }
        const std::string affected_count_text = std::to_string(affected_count);
        const std::array<std::string_view, 2> action_arguments{
            action_verb(mutation), affected_count_text};
        const std::array<std::string_view, 1> single_action_argument{
            action_verb(mutation)};
        const std::string action_label = affected_count == 1
            ? Format(anomaly::MessageId::OperationAffectedOne, single_action_argument)
            : Format(anomaly::MessageId::OperationAffectedMany, action_arguments);
        const std::string action_button_label = action_label + "###confirm-operation-action";

        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            DismissConfirmation(Text(anomaly::MessageId::OperationCancelled));
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            return;
        }
        ImGui::SetWindowFontScale(1.15f);
        ImGui::TextUnformatted(title.c_str());
        ImGui::SetWindowFontScale(1.0f);
        ImGui::TextDisabled("%s", consequence.c_str());
        ImGui::Separator();
        if (ImGui::BeginTable("ConfirmationImpact", 3,
                ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                    ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY |
                    ImGuiTableFlags_SizingStretchProp,
                ImVec2(0.0f, table_height))) {
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonPlugin),
                ImGuiTableColumnFlags_WidthStretch, 0.36f);
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonScope),
                ImGuiTableColumnFlags_WidthFixed, 96.0f);
            ImGui::TableSetupColumn(Text(anomaly::MessageId::CommonWhy),
                ImGuiTableColumnFlags_WidthStretch, 0.64f);
            ImGui::TableHeadersRow();
            for (const auto& plugin : confirmation_plan_.affected) {
                const char* scope = Text(plugin.directly_requested
                    ? anomaly::MessageId::CommonRequested
                    : anomaly::MessageId::CommonDependency);
                const char* fallback_reason = Text(plugin.directly_requested
                    ? anomaly::MessageId::OperationSelectedByAction
                    : anomaly::MessageId::OperationRequiredByPlugin);
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(plugin.id.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(scope);
                ImGui::TableNextColumn();
                ImGui::TextWrapped("%s", plugin.reason.empty()
                    ? fallback_reason : plugin.reason.c_str());
            }
            ImGui::EndTable();
        }

        ImGui::Separator();
        const std::string cancel_label = StableLabel(
            anomaly::MessageId::CommonCancel, "confirm-operation-cancel");
        const ImVec2 cancel_text_size = ImGui::CalcTextSize(cancel_label.c_str());
        const ImVec2 action_text_size = ImGui::CalcTextSize(action_button_label.c_str());
        const float cancel_width = cancel_text_size.x + ImGui::GetStyle().FramePadding.x * 2.0f;
        const float action_width = action_text_size.x + ImGui::GetStyle().FramePadding.x * 2.0f;
        const float footer_width = cancel_width + ImGui::GetStyle().ItemSpacing.x + action_width;
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(),
            ImGui::GetWindowContentRegionMax().x - footer_width));
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        const bool cancel = ImGui::Button(cancel_label.c_str(), ImVec2(cancel_width, 0.0f));
        ImGui::SameLine();
        const bool confirm = PrimaryButton(
            action_button_label.c_str(), ImVec2(action_width, 0.0f));
        if (confirm) {
            Intent intent = std::move(*confirmation_intent_);
            intent.expected_revision = model_.Snapshot().revision;
            intent.confirmed = true;
            DismissConfirmation(nullptr);
            ImGui::CloseCurrentPopup();
            SubmitIntent(std::move(intent), true);
        }
        if (cancel) {
            DismissConfirmation(Text(anomaly::MessageId::OperationCancelled));
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    void DrawRepositoryUninstallPopup() {
        const std::string popup_title = StableLabel(
            anomaly::MessageId::PluginsUninstallTitle, "repository-uninstall-popup");
        if (repository_uninstall_popup_requested_) {
            ImGui::OpenPopup(popup_title.c_str());
            repository_uninstall_popup_requested_ = false;
        }
        if (!ImGui::BeginPopupModal(popup_title.c_str(), nullptr,
                ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
            return;
        }
        if (repository_uninstall_plugin_id_.empty()) {
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            return;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            repository_uninstall_plugin_id_.clear();
            repository_uninstall_plugin_name_.clear();
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            return;
        }

        const std::array<std::string_view, 1> arguments{repository_uninstall_plugin_name_};
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 420.0f);
        ImGui::TextWrapped("%s", Format(
            anomaly::MessageId::PluginsUninstallBody, arguments).c_str());
        ImGui::TextDisabled("%s", Text(anomaly::MessageId::PluginsUninstallDataKept));
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        ImGui::Separator();

        const std::string cancel = StableLabel(
            anomaly::MessageId::CommonCancel, "repository-uninstall-cancel");
        const std::string uninstall = StableLabel(
            anomaly::MessageId::CommonUninstall, "repository-uninstall-confirm");
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        if (ImGui::Button(cancel.c_str())) {
            repository_uninstall_plugin_id_.clear();
            repository_uninstall_plugin_name_.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (DestructiveButton(uninstall.c_str())) {
            ImGui::CloseCurrentPopup();
            SubmitRepositoryUninstall();
        }
        ImGui::EndPopup();
    }

    void RequestMemoryWrite() {
        const auto address = ParseAddress(address_.data());
        const auto bytes = ParseBytes(write_bytes_.data());
        if (!address || !bytes) {
            memory_status_ = Text(anomaly::MessageId::DeveloperMemoryInvalidInput);
            return;
        }
        pending_memory_write_ = PendingMemoryWrite{*address, std::move(*bytes), patch_};
        memory_confirmation_popup_requested_ = true;
    }

    void DrawMemoryConfirmationPopup() {
        const std::string popup_title = StableLabel(
            anomaly::MessageId::DeveloperMemoryConfirmTitle, "confirm-memory-write");
        if (memory_confirmation_popup_requested_) {
            ImGui::OpenPopup(popup_title.c_str());
            memory_confirmation_popup_requested_ = false;
        }
        if (!ImGui::BeginPopupModal(popup_title.c_str(), nullptr,
                ImGuiWindowFlags_AlwaysAutoResize)) return;
        if (!pending_memory_write_) {
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            return;
        }
        const auto& write = *pending_memory_write_;
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            pending_memory_write_.reset();
            memory_status_ = Text(anomaly::MessageId::DeveloperMemoryWriteCancelled);
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            return;
        }
        const std::string byte_count = std::to_string(write.bytes.size());
        std::array<char, 32> address_text{};
        std::snprintf(address_text.data(), address_text.size(), "0x%llX",
            static_cast<unsigned long long>(write.address));
        const std::array<std::string_view, 2> write_arguments{
            byte_count, address_text.data()};
        ImGui::TextWrapped("%s", Format(
            anomaly::MessageId::DeveloperMemoryApplyBytes, write_arguments).c_str());
        const std::array<std::string_view, 1> mode_arguments{Text(write.patch
            ? anomaly::MessageId::DeveloperMemoryTrackedPatch
            : anomaly::MessageId::DeveloperMemoryRawWrite)};
        ImGui::Text("%s", Format(
            anomaly::MessageId::DeveloperMemoryMode, mode_arguments).c_str());
        ImGui::TextDisabled("%s", Text(anomaly::MessageId::DeveloperMemoryIrrecoverable));
        const std::string confirm_write = StableLabel(
            anomaly::MessageId::DeveloperMemoryConfirmWrite, "memory-confirm-write");
        if (ImGui::Button(confirm_write.c_str())) {
            memory_write_requested_ = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        const std::string cancel_write = StableLabel(
            anomaly::MessageId::DeveloperMemoryCancelWrite, "memory-cancel-write");
        if (ImGui::Button(cancel_write.c_str())) {
            pending_memory_write_.reset();
            memory_status_ = Text(anomaly::MessageId::DeveloperMemoryWriteCancelled);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    void FlushIntents() {
        std::vector<QueuedIntent> queued;
        {
            std::scoped_lock operation_lock(operation_mutex_);
            queued.swap(queued_intents_);
        }
        for (auto& item : queued) {
            auto pending = std::make_shared<QueuedIntent>(std::move(item));
            try {
                const auto invocation = BeginInvocation();
                if (invocation == nullptr) {
                    static_cast<void>(ApplyDispatcherFailure(*pending, ERROR_CANCELLED));
                    SetStatus(anomaly::MessageId::OperationLifecycleRejected, true);
                    continue;
                }
                const auto self = invocation->owner;
                invocation->on_abandon = [self, pending] {
                    static_cast<void>(self->ApplyIntentFailure(
                        *pending, IntentExecutionState::Pending,
                        anomaly::PlatformUiResultCode::ProviderUnavailable,
                        anomaly::PluginOperationReason::ProviderUnavailable,
                        "lifecycle dispatcher cancelled operation before callback start", true));
                };
                const auto submit = diagnostics_.lifecycle_post
                    ? diagnostics_.lifecycle_post
                    : diagnostics_.lifecycle_invoke;
                if (submit) {
                    const auto result = submit(
                        [self, pending, invocation]() mutable {
                            invocation->MarkCallbackStarted();
                            self->ExecuteIntentCallback(pending);
                        });
                    if (result != ERROR_SUCCESS) {
                        if (ApplyDispatcherFailure(*pending, result)) {
                            SetStatus(anomaly::MessageId::OperationLifecycleRejected, true);
                        } else {
                            SetStatus(anomaly::MessageId::OperationStillSettling, false);
                        }
                    }
                } else {
                    invocation->MarkCallbackStarted();
                    ExecuteIntentCallback(pending);
                }
            } catch (...) {
                if (ApplyIntentFailure(
                        *pending, IntentExecutionState::Pending,
                        anomaly::PlatformUiResultCode::BackendFailure,
                        anomaly::PluginOperationReason::BackendFailure,
                        "lifecycle invocation raised an exception", true)) {
                    SetStatus(anomaly::MessageId::OperationFailedDiagnostics, true);
                } else {
                    SetStatus(anomaly::MessageId::OperationStillSettling, false);
                }
            }
        }
    }

    bool ApplyIntentFailure(
        const QueuedIntent& queued,
        IntentExecutionState expected_state,
        anomaly::PlatformUiResultCode code,
        anomaly::PluginOperationReason reason,
        std::string message,
        bool retryable) {
        if (!TrySettleIntent(queued, expected_state)) return false;
        std::scoped_lock operation_lock(operation_mutex_);
        anomaly::PlatformUiOperationResult result;
        result.operation_id = queued.operation_id;
        result.intent_id = queued.intent.intent_id;
        result.expected_revision = queued.intent.expected_revision;
        result.observed_revision = model_.Snapshot().revision;
        result.mutation = anomaly::ResolvePlatformUiMutation(queued.intent);
        result.subject_id = queued.intent.subject_id;
        result.message = std::move(message);
        result.retryable = retryable;
        for (const auto& affected : queued.affected) {
            const auto generation = queued.generations.contains(affected.id)
                ? queued.generations.at(affected.id) : 0;
            result.plugins.push_back({affected.id,
                affected.directly_requested
                    ? anomaly::PluginOperationOutcome::Failed
                    : anomaly::PluginOperationOutcome::Skipped,
                reason, result.message, generation, generation,
                retryable});
        }
        if (result.plugins.empty()) {
            result.plugins.push_back({queued.intent.subject_id,
                anomaly::PluginOperationOutcome::Failed,
                reason, result.message, 0, 0, retryable});
        }
        result.state = anomaly::PlatformUiOperationState::Failed;
        result.code = code;
        model_.ApplyOperationResult(std::move(result));
        return true;
    }

    bool ApplyDispatcherFailure(
        const QueuedIntent& queued, std::uint32_t error) {
        const bool unavailable = error == ERROR_NOT_READY || error == ERROR_CANCELLED;
        return ApplyIntentFailure(
            queued, IntentExecutionState::Pending,
            unavailable ? anomaly::PlatformUiResultCode::ProviderUnavailable
                        : anomaly::PlatformUiResultCode::BackendFailure,
            unavailable ? anomaly::PluginOperationReason::ProviderUnavailable
                        : anomaly::PluginOperationReason::BackendFailure,
            "lifecycle dispatcher rejected operation: " + std::to_string(error), true);
    }

    void FlushSettingsActions() {
        std::optional<anomaly::PlatformSettingsApplyRequest> apply;
        std::optional<anomaly::PluginRepositoryConfig> repository_configure;
        std::optional<std::string> route;
        std::optional<std::string> external_url;
        std::optional<std::uint32_t> notice_version;
        {
            std::scoped_lock operation_lock(operation_mutex_);
            apply.swap(pending_settings_apply_);
            repository_configure.swap(pending_repository_configure_);
            route.swap(settings_route_to_record_);
            external_url.swap(pending_external_url_);
            notice_version.swap(notice_accept_pending_);
        }
        if (!external_url) external_url = anomaly::ConsumeHostUiExternalUrlRequest();
        const auto submit = diagnostics_.lifecycle_post
            ? diagnostics_.lifecycle_post
            : diagnostics_.lifecycle_invoke;
        if (apply) {
            const auto mailbox = settings_apply_mailbox_;
            const auto provider = diagnostics_.settings_apply;
            const auto operation = [mailbox, provider, request = *apply] {
                anomaly::PlatformSettingsApplyResult result;
                if (provider) {
                    result = provider(request);
                } else {
                    result.code = anomaly::PlatformSettingsApplyCode::ProviderUnavailable;
                    result.message = "settings apply provider is unavailable";
                }
                std::scoped_lock lock(mailbox->mutex);
                mailbox->result = std::move(result);
            };
            std::uint32_t error = ERROR_SUCCESS;
            if (submit) error = submit(operation);
            else operation();
            if (error != ERROR_SUCCESS) {
                anomaly::PlatformSettingsApplyResult result;
                result.code = anomaly::PlatformSettingsApplyCode::ProviderUnavailable;
                result.message = "lifecycle dispatcher rejected settings save: " +
                    std::to_string(error);
                std::scoped_lock lock(mailbox->mutex);
                mailbox->result = std::move(result);
            }
        }
        if (repository_configure) {
            const auto mailbox = repository_configure_mailbox_;
            const auto provider = diagnostics_.repository_configure;
            const auto operation = [mailbox, provider, config = *repository_configure] {
                anomaly::RepositoryOperationSubmission submission;
                if (provider) {
                    submission = provider(config);
                } else {
                    submission.message = "repository configuration provider is unavailable";
                }
                std::scoped_lock lock(mailbox->mutex);
                mailbox->result = RepositoryConfigureResult{config, std::move(submission)};
            };
            std::uint32_t error = ERROR_SUCCESS;
            if (submit) error = submit(operation);
            else operation();
            if (error != ERROR_SUCCESS) {
                anomaly::RepositoryOperationSubmission submission;
                submission.message = "lifecycle dispatcher rejected repository configuration: " +
                    std::to_string(error);
                std::scoped_lock lock(mailbox->mutex);
                mailbox->result = RepositoryConfigureResult{
                    *repository_configure, std::move(submission)};
            }
        }
        if (notice_version) {
            // File I/O goes through the lifecycle domain and reports via the mailbox.
            const auto mailbox = notice_accept_mailbox_;
            const auto provider = diagnostics_.settings_record_notice;
            const auto operation = [mailbox, provider, version = *notice_version] {
                const bool stored = provider ? provider(version) : false;
                std::scoped_lock lock(mailbox->mutex);
                mailbox->result = stored;
            };
            std::uint32_t error = ERROR_SUCCESS;
            if (submit) error = submit(operation);
            else operation();
            if (error != ERROR_SUCCESS) {
                std::scoped_lock lock(mailbox->mutex);
                mailbox->result = false;
            }
        }
        if (route && diagnostics_.settings_record_route) {
            const auto provider = diagnostics_.settings_record_route;
            const auto operation = [provider, route = *route] {
                static_cast<void>(provider(route));
            };
            if (submit) static_cast<void>(submit(operation));
            else operation();
        }
        if (external_url) {
            const auto operation = [url = std::move(*external_url)] {
                static_cast<void>(OpenExternalUrl(url));
            };
            if (submit) static_cast<void>(submit(operation));
            else operation();
        }
    }

    void FlushActions() {
        FlushIntents();
        FlushSettingsActions();
        bool memory_pending{};
        {
            std::scoped_lock operation_lock(operation_mutex_);
            memory_pending = (read_requested_ || memory_write_requested_) &&
                !memory_invocation_pending_;
            if (memory_pending) memory_invocation_pending_ = true;
        }
        if (!memory_pending) return;
        try {
            const auto invocation = BeginInvocation();
            if (invocation == nullptr) {
                CancelMemoryWork();
                return;
            }
            const auto self = invocation->owner;
            invocation->on_abandon = [self] { self->CancelMemoryWork(); };
            const bool asynchronous = static_cast<bool>(diagnostics_.lifecycle_post);
            const auto submit = diagnostics_.lifecycle_post
                ? diagnostics_.lifecycle_post
                : diagnostics_.lifecycle_invoke;
            if (submit) {
                const auto result = submit(
                    [self, invocation] {
                        invocation->MarkCallbackStarted();
                        self->FlushMemoryCallback();
                    });
                if (result != ERROR_SUCCESS) {
                    if (asynchronous) CancelMemoryWork();
                    SetMemoryStatus(anomaly::MessageId::DeveloperMemoryLifecycleRejected);
                }
            } else {
                invocation->MarkCallbackStarted();
                FlushMemoryCallback();
            }
        } catch (...) {
            CancelMemoryWork();
            SetMemoryStatus(anomaly::MessageId::DeveloperMemoryOperationFailed);
        }
    }

    void SetStatus(const anomaly::MessageId message, const bool failure) {
        std::scoped_lock operation_lock(operation_mutex_);
        status_ = Text(message);
        status_failure_ = failure;
    }

    void SetMemoryStatus(const anomaly::MessageId message) {
        std::scoped_lock operation_lock(operation_mutex_);
        memory_status_ = Text(message);
    }

    void CancelMemoryWork() {
        std::scoped_lock operation_lock(operation_mutex_);
        read_requested_ = false;
        memory_write_requested_ = false;
        memory_invocation_pending_ = false;
        pending_memory_write_.reset();
        memory_status_ = Text(anomaly::MessageId::DeveloperMemoryOwnerClosed);
    }

    void ExecuteIntent(QueuedIntent queued) {
        if (!TryClaimIntent(queued)) return;
        std::unique_lock operation_lock(operation_mutex_);
        try {
            const auto& intent = queued.intent;
            const auto run_backend = [&](auto&& callback) {
                operation_lock.unlock();
                try {
                    callback();
                } catch (...) {
                    operation_lock.lock();
                    throw;
                }
                operation_lock.lock();
            };
            const auto observed_revision = model_.Snapshot().revision;
            if (intent.expected_revision != observed_revision) {
                ApplyIntentFailure(
                    queued, IntentExecutionState::Running,
                    anomaly::PlatformUiResultCode::RevisionConflict,
                    anomaly::PluginOperationReason::RevisionConflict,
                    "the queued intent was based on an older Installed snapshot", false);
                return;
            }

            if (intent.kind == anomaly::PlatformUiIntentKind::ReloadAllInstalled) {
                AwaitingBatch batch;
                batch.generations = queued.generations;
                if (batch.generations.empty()) {
                    for (const auto& plugin : model_.Snapshot().installed_plugins) {
                        batch.generations.emplace(plugin.id, plugin.generation);
                    }
                }
                // ReloadAll is synchronous at the PluginManager boundary, but
                // snapshot publication can lag one render frame. Keep the
                // operation Running until the resulting generations are stable.
                run_backend([&] { plugins_.ReloadAll(); });
                batch.queued = queued;
                batch.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                awaiting_batches_.push_back(std::move(batch));
                status_ = Text(anomaly::MessageId::OperationReloadAllSubmitted);
                status_failure_ = false;
                return;
            }

            const bool target_exists = !intent.subject_id.empty() &&
                model_.Snapshot().FindPlugin(intent.subject_id) != nullptr;
            bool succeeded = false;
            bool has_backend = true;
            switch (intent.kind) {
            case anomaly::PlatformUiIntentKind::SetPluginEnabled:
                run_backend([&] {
                    succeeded = target_exists &&
                        plugins_.SetEnabled(intent.subject_id, intent.bool_value);
                });
                break;
            case anomaly::PlatformUiIntentKind::ReloadPlugin:
                run_backend([&] {
                    succeeded = target_exists && plugins_.Reload(intent.subject_id);
                });
                break;
            case anomaly::PlatformUiIntentKind::SetPluginVisible:
                succeeded = target_exists &&
                    plugins_.SetVisible(intent.subject_id, intent.bool_value);
                break;
            default:
                has_backend = false;
                break;
            }
            if (!has_backend) {
                ApplyIntentFailure(
                    queued, IntentExecutionState::Running,
                    anomaly::PlatformUiResultCode::InvalidIntent,
                    anomaly::PluginOperationReason::NotSupported,
                    "intent has no lifecycle backend", false);
                return;
            }

            anomaly::PlatformUiOperationResult result;
            result.operation_id = queued.operation_id;
            result.intent_id = intent.intent_id;
            result.expected_revision = intent.expected_revision;
            result.observed_revision = model_.Snapshot().revision;
            result.mutation = anomaly::ResolvePlatformUiMutation(intent);
            result.subject_id = intent.subject_id;
            result.message = succeeded
                ? "backend accepted operation" : "backend rejected operation";

            const auto after = plugins_.Plugins();
            auto affected = queued.affected;
            if (affected.empty() && !intent.subject_id.empty()) {
                affected.push_back({intent.subject_id, true, "requested object"});
            }
            for (const auto& item : affected) {
                const auto before = queued.generations.contains(item.id)
                    ? queued.generations.at(item.id) : 0;
                const auto found = std::find_if(after.begin(), after.end(), [&](const auto& plugin) {
                    return plugin.id == item.id;
                });
                const bool direct = item.directly_requested;
                const std::uint64_t generation = found == after.end() ? 0 : found->generation;
                const auto state = found == after.end()
                    ? anomaly::PlatformUiPluginState::Unknown
                    : anomaly::ClassifyPluginState(found->state);
                const auto state_reason = OperationReasonForState(state);
                anomaly::PluginOperationOutcome outcome;
                anomaly::PluginOperationReason reason;
                std::string message;
                bool retryable{};

                const auto mark_failure_or_skip = [&](anomaly::PluginOperationReason failure_reason,
                                                        std::string failure_message,
                                                        bool can_retry) {
                    outcome = direct ? anomaly::PluginOperationOutcome::Failed
                                     : anomaly::PluginOperationOutcome::Skipped;
                    reason = failure_reason;
                    message = std::move(failure_message);
                    retryable = can_retry;
                };
                const auto mark_success = [&](std::string success_message) {
                    outcome = anomaly::PluginOperationOutcome::Succeeded;
                    reason = anomaly::PluginOperationReason::None;
                    message = std::move(success_message);
                    retryable = false;
                };
                const auto backend_rejection_message = [&]() -> std::string {
                    if (found == after.end()) {
                        return "plugin was not present after backend operation";
                    }
                    std::string detail = "backend rejected operation";
                    detail += " (state=";
                    detail += anomaly::ToString(state);
                    detail += ")";
                    if (!found->status_reason.empty()) {
                        detail += ": ";
                        detail += found->status_reason;
                    }
                    return detail;
                };

                if (!succeeded) {
                    mark_failure_or_skip(
                        found == after.end() || state_reason == anomaly::PluginOperationReason::None
                            ? (found == after.end() ? anomaly::PluginOperationReason::NotFound
                                                    : anomaly::PluginOperationReason::BackendFailure)
                            : state_reason,
                        backend_rejection_message(),
                        true);
                } else {
                    switch (result.mutation) {
                    case Mutation::Reload:
                        if (found == after.end()) {
                            mark_failure_or_skip(anomaly::PluginOperationReason::NotFound,
                                "plugin was not present after reload", true);
                        } else if (state == anomaly::PlatformUiPluginState::Disabled) {
                            mark_success("disabled plugin package refreshed");
                        } else if (state_reason != anomaly::PluginOperationReason::None) {
                            mark_failure_or_skip(state_reason,
                                "plugin was not reloadable in the resulting snapshot", false);
                        } else if (before != 0 && generation != before) {
                            mark_success("new generation published");
                        } else {
                            mark_failure_or_skip(
                                anomaly::PluginOperationReason::BackendFailure,
                                "reload did not publish a replacement generation", true);
                        }
                        break;
                    case Mutation::Enable:
                        if (found == after.end() || !found->enabled ||
                            state == anomaly::PlatformUiPluginState::Disabled) {
                            mark_failure_or_skip(anomaly::PluginOperationReason::Disabled,
                                "plugin remained disabled after enable operation", false);
                        } else if (!IsHealthyPluginState(state)) {
                            mark_failure_or_skip(state_reason,
                                "plugin is not runnable after enable operation", false);
                        } else {
                            mark_success(item.reason.empty() ? "plugin is enabled" : item.reason);
                        }
                        break;
                    case Mutation::Disable:
                        if (found == after.end() && !direct) {
                            mark_success("dependent plugin is no longer installed");
                        } else if (found == after.end()) {
                            mark_failure_or_skip(anomaly::PluginOperationReason::NotFound,
                                "plugin was not present after disable operation", true);
                        } else if (state != anomaly::PlatformUiPluginState::Disabled &&
                                   state_reason != anomaly::PluginOperationReason::None) {
                            mark_failure_or_skip(state_reason,
                                "plugin entered a blocked state while disabling", false);
                        } else if (found->enabled) {
                            mark_failure_or_skip(anomaly::PluginOperationReason::BackendFailure,
                                "plugin remained enabled after disable operation", true);
                        } else if (state == anomaly::PlatformUiPluginState::Quarantined ||
                                   state == anomaly::PlatformUiPluginState::Faulted) {
                            mark_failure_or_skip(state_reason,
                                "plugin entered a failed state while disabling", true);
                        } else {
                            mark_success("plugin is disabled");
                        }
                        break;
                    case Mutation::SetVisible:
                        if (found == after.end()) {
                            mark_failure_or_skip(anomaly::PluginOperationReason::NotFound,
                                "plugin was not present after visibility operation", true);
                        } else if (!IsHealthyPluginState(state) || !found->visibility_control ||
                                   found->visible != intent.bool_value) {
                            mark_failure_or_skip(state_reason == anomaly::PluginOperationReason::None
                                    ? anomaly::PluginOperationReason::BackendFailure : state_reason,
                                "visibility state did not match the requested value", true);
                        } else {
                            mark_success("visibility state updated");
                        }
                        break;
                    default:
                        mark_success(result.message);
                        break;
                    }
                }
                result.plugins.push_back({item.id, outcome, reason, std::move(message),
                    before, generation, retryable});
            }
            if (result.plugins.empty()) {
                result.plugins.push_back({intent.subject_id,
                    succeeded ? anomaly::PluginOperationOutcome::Succeeded
                              : anomaly::PluginOperationOutcome::Failed,
                    succeeded ? anomaly::PluginOperationReason::None
                              : anomaly::PluginOperationReason::BackendFailure,
                    result.message, 0, 0, !succeeded});
            }
            if (!TrySettleIntent(queued, IntentExecutionState::Running)) return;
            anomaly::FinalizeOperation(result);
            model_.ApplyOperationResult(std::move(result));
            status_ = Text(succeeded
                ? anomaly::MessageId::OperationAccepted
                : anomaly::MessageId::OperationFailedDiagnostics);
            status_failure_ = !succeeded;
        } catch (...) {
            ApplyIntentFailure(
                queued, IntentExecutionState::Running,
                anomaly::PlatformUiResultCode::BackendFailure,
                anomaly::PluginOperationReason::BackendFailure,
                "backend operation raised an exception", true);
        }
    }

    void ResolveAwaitingBatch(anomaly::PlatformUiSnapshot& next_snapshot) {
        if (awaiting_batches_.empty()) return;
        for (auto iterator = awaiting_batches_.begin(); iterator != awaiting_batches_.end();) {
            std::map<std::string, AwaitingBatch::Observation, std::less<>> observations;
            bool explicit_outcome = true;
            for (const auto& [id, before_generation] : iterator->generations) {
                const auto* after = next_snapshot.FindPlugin(id);
                AwaitingBatch::Observation observation;
                observation.present = after != nullptr;
                observation.generation = after == nullptr ? 0 : after->generation;
                observation.state = after == nullptr
                    ? anomaly::PlatformUiPluginState::Unknown : after->UiState();
                observation.enabled = after != nullptr && after->enabled;
                observations.emplace(id, observation);
                if (after == nullptr ||
                    ((observation.state == anomaly::PlatformUiPluginState::Active ||
                      observation.state == anomaly::PlatformUiPluginState::Loaded) &&
                     observation.generation == before_generation) ||
                    observation.state == anomaly::PlatformUiPluginState::Stopping ||
                    observation.state == anomaly::PlatformUiPluginState::Unknown) {
                    explicit_outcome = false;
                }
            }
            const bool stable = iterator->observed_once &&
                observations == iterator->last_observations;
            const bool timed_out = iterator->deadline != std::chrono::steady_clock::time_point{} &&
                std::chrono::steady_clock::now() >= iterator->deadline;
            iterator->last_observations = observations;
            iterator->observed_once = true;
            if (!explicit_outcome && !stable && !timed_out) {
                status_ = Text(anomaly::MessageId::OperationReloadAllAwaiting);
                status_failure_ = false;
                ++iterator;
                continue;
            }

            anomaly::PlatformUiOperationResult result;
            result.operation_id = iterator->queued.operation_id;
            result.intent_id = iterator->queued.intent.intent_id;
            result.expected_revision = iterator->queued.intent.expected_revision;
            result.observed_revision = next_snapshot.revision;
            result.state = anomaly::PlatformUiOperationState::Running;
            result.code = anomaly::PlatformUiResultCode::Accepted;
            result.mutation = Mutation::ReloadAll;
            result.message = timed_out
                ? "Reload all snapshot did not stabilize before the deadline"
                : "Reload all snapshot is complete";
            for (const auto& [id, before_generation] : iterator->generations) {
                const auto* after = next_snapshot.FindPlugin(id);
                if (after == nullptr) {
                    const auto reason = before_generation == 0
                        ? anomaly::PluginOperationReason::NotFound
                        : anomaly::PluginOperationReason::BackendFailure;
                    result.plugins.push_back({id,
                        before_generation == 0
                            ? anomaly::PluginOperationOutcome::Skipped
                            : anomaly::PluginOperationOutcome::Failed,
                        reason, "plugin was not present after reload", before_generation, 0, true});
                } else if (after->UiState() != anomaly::PlatformUiPluginState::Active &&
                           after->UiState() != anomaly::PlatformUiPluginState::Loaded) {
                    const auto reason = OperationReasonForState(after->UiState());
                    result.plugins.push_back({id, anomaly::PluginOperationOutcome::Skipped,
                        reason, "plugin was not reloadable in the resulting snapshot",
                        before_generation, after->generation, reason ==
                            anomaly::PluginOperationReason::BackendFailure});
                } else if (after->generation != before_generation) {
                    result.plugins.push_back({id, anomaly::PluginOperationOutcome::Succeeded,
                        anomaly::PluginOperationReason::None, "new generation published",
                        before_generation, after->generation, false});
                } else {
                    result.plugins.push_back({id, anomaly::PluginOperationOutcome::Failed,
                        anomaly::PluginOperationReason::BackendFailure,
                        "ReloadAll did not publish a per-plugin result", before_generation,
                        after->generation, true});
                }
            }
            if (result.plugins.empty()) {
                result.plugins.push_back({{}, anomaly::PluginOperationOutcome::Skipped,
                    anomaly::PluginOperationReason::NotFound,
                    "no installed plugins were available for reload", 0, 0, false});
            }
            if (!TrySettleIntent(iterator->queued, IntentExecutionState::Running)) {
                iterator = awaiting_batches_.erase(iterator);
                continue;
            }
            anomaly::FinalizeOperation(result);
            next_snapshot.operation_results.push_back(std::move(result));
            status_ = Text(anomaly::MessageId::OperationReloadAllPublished);
            status_failure_ = false;
            iterator = awaiting_batches_.erase(iterator);
        }
    }

    void FlushDeferredMemory() {
        if (read_requested_) {
            read_requested_ = false;
            const auto address = ParseAddress(address_.data());
            const auto& memory = plugins_.MemoryServices().memory;
            if (!address || memory == nullptr) {
                memory_status_ = Text(anomaly::MessageId::DeveloperMemoryInvalidAddress);
            } else {
                const auto bytes = memory->ReadMemory(*address, static_cast<std::size_t>(read_size_));
                if (!bytes) {
                    memory_status_ = Text(anomaly::MessageId::DeveloperMemoryReadFailed);
                } else {
                    last_address_ = *address;
                    bytes_ = *bytes;
                    memory_status_ = Text(anomaly::MessageId::DeveloperMemoryReadComplete);
                }
            }
        }
        if (!memory_write_requested_) return;
        memory_write_requested_ = false;
        if (!pending_memory_write_) return;
        const auto write = std::move(*pending_memory_write_);
        pending_memory_write_.reset();
        const auto& memory = plugins_.MemoryServices().memory;
        if (memory == nullptr) {
            memory_status_ = Text(anomaly::MessageId::DeveloperMemoryProviderUnavailable);
            return;
        }
        const bool result = write.patch
            ? memory->PatchMemory(write.address, write.bytes.data(), write.bytes.size())
            : memory->WriteMemory(write.address, write.bytes.data(), write.bytes.size());
        memory_status_ = Text(result
            ? (write.patch ? anomaly::MessageId::DeveloperMemoryTrackedPatchApplied
                           : anomaly::MessageId::DeveloperMemoryRawWriteApplied)
            : anomaly::MessageId::DeveloperMemoryWriteFailed);
        if (result) {
            std::snprintf(address_.data(), address_.size(), "0x%llX",
                static_cast<unsigned long long>(write.address));
            read_requested_ = true;
        }
    }

    PluginManager& plugins_;
    // A quarantined UI callback may outlive the render worker. Keep the
    // composition-root PluginManager alive until that owner is retired.
    std::shared_ptr<PluginManager> plugin_owner_;
    std::shared_ptr<anomaly::PluginScope> management_window_scope_;
    anomaly::UiResourceHandle management_window_;
    anomaly::UiResourceHandle logo_texture_;
    std::shared_ptr<ThemeLayoutCache> theme_layout_published_;
    std::shared_ptr<ThemeLayoutState> theme_layout_applied_;
    // Palette the applied layout was gated for. A change here forces a reload,
    // which is what brings a themed layout back after a visit to another theme.
    std::optional<anomaly::PlatformUiPalette> theme_layout_palette_;
    // The settings page edits a background and hands it to the theme worker,
    // because the render thread must never touch a file. The worker writes it and
    // publishes what happened so the page can report the outcome.
    std::mutex theme_layout_write_mutex_;
    std::shared_ptr<std::string> theme_layout_write_result_;
    // The picked file travels from the UI thread to the worker through this
    // slot, and the outcome travels back the same way.
    // Set by the settings page, materialized by the worker: -1 means no request.
    int theme_background_mode_request_{-1};
    std::shared_ptr<ThemeBackgroundPick> theme_background_pick_request_;
    std::shared_ptr<ThemeBackgroundPick> theme_background_pick_result_;
    // Fill mode shown by the settings page, owned by the render thread.
    int theme_background_mode_{};
    bool theme_background_mode_dirty_{};
    // Background visibility: the veil drawn over the wallpaper. Set by the same
    // settings page and materialized by the same worker as the fill mode.
    float theme_surface_opacity_request_{-1.0f};
    float theme_surface_opacity_{1.0f};
    bool theme_surface_opacity_dirty_{};
    // A veil the user is still dragging. Held until the slider is released,
    // because every commit costs a layout write plus a theme reload.
    std::optional<float> theme_surface_opacity_edit_;
    // D3D11 views the standalone surface created for the current theme layout.
    // They live as long as the layout that produced them.
    std::vector<ID3D11ShaderResourceView*> standalone_theme_views_;
    std::uint64_t theme_layout_applied_version_{};
    // Frames to wait before asking for the theme textures again after a device that was not ready refused them.
    std::uint32_t theme_texture_retry_{};
    bool theme_style_dirty_{};
    std::atomic<bool> theme_layout_reload_{true};
    mutable std::mutex theme_layout_mutex_;
    // _any, and waited on with the mutex the intents above are posted under: the
    // predicate has to see those slots, and the wait takes the worker's stop token
    // so a stop wakes it without an extra event.
    std::condition_variable_any theme_wait_condition_;
    std::jthread theme_worker_;
    // Watches config/themes so an edit made outside the UI is noticed by a notification instead of a
    // timer: the wait blocks until the directory changes or the UI stops.
    std::jthread theme_watcher_;
    HANDLE theme_watch_stop_{};
    std::filesystem::path theme_watch_directory_;
    // The plugin directory is watched the same way: a package appearing or vanishing wakes the catalog
    // worker, and nothing wakes it in between.
    std::jthread catalog_watcher_;
    HANDLE catalog_watch_stop_{};
    std::mutex catalog_wait_mutex_;
    // _any: the wait takes the worker's stop token, so a stop wakes it without an extra event.
    std::condition_variable_any catalog_wait_condition_;
    bool catalog_reload_{true};
    // The picker thread services dialog requests so the render loop never waits.
    // Declared after the layout worker so it stops first at teardown.
    std::shared_ptr<ThemeBackgroundPick> theme_picker_dialog_request_;
    std::jthread theme_picker_worker_;
    PlatformDiagnostics diagnostics_;
    std::optional<ContactInformation> contact_;
    anomaly::PlatformUiModel model_;
    std::uint64_t revision_{};
    ULONGLONG last_snapshot_refresh_ms_{};
    bool last_snapshot_collapsed_{};
    bool last_snapshot_full_diagnostics_{};
    std::uint64_t last_snapshot_plugins_gen_{};
    std::uint64_t last_snapshot_window_vis_gen_{};
    ImVec2 last_reported_window_size_{};
    mutable std::mutex catalog_mutex_;
    mutable std::mutex submission_mutex_;
    mutable std::recursive_mutex operation_mutex_;
    mutable std::mutex lifetime_mutex_;
    std::condition_variable lifetime_condition_;
    std::size_t active_callbacks_{};
    std::size_t outstanding_invocations_{};
    bool closing_{};
    std::shared_ptr<const CatalogCache> catalog_cache_;
    std::jthread catalog_worker_;
    std::vector<QueuedIntent> queued_intents_;
    std::vector<AwaitingBatch> awaiting_batches_;
    std::vector<std::shared_ptr<QueuedIntent>> rejected_callbacks_;
    std::optional<Intent> confirmation_intent_;
    anomaly::PlatformUiAffectedSetPreflight confirmation_plan_;
    bool confirmation_popup_requested_{};
    std::string repository_uninstall_plugin_id_;
    std::string repository_uninstall_plugin_name_;
    bool repository_uninstall_popup_requested_{};
    LayoutMode layout_mode_{LayoutMode::Standard};
    DeveloperPanel developer_panel_{DeveloperPanel::Plugins};
    DeveloperPluginTab developer_plugin_tab_{DeveloperPluginTab::Overview};
    bool management_shell_collapsed_{};
    bool management_shell_locked_{};
    bool management_shell_apply_initial_size_{true};
    bool management_shell_was_collapsed_{};
    float management_shell_ui_scale_{1.0f};
    ImVec2 management_shell_expanded_size_{};
    // The current route publishes its title and its header actions while it is
    // drawn; the global header, drawn after the route, shows them.
    std::function<void(const ImVec2&, const ImVec2&)> page_header_actions_;
    bool tab_bar_held_{};
    bool plugin_search_active_{};
    float plugin_search_reveal_{};
    ImRect tab_bar_rect_;
    bool compact_plugin_detail_{};
    std::string compact_plugin_detail_pending_id_;
    double compact_plugin_detail_requested_at_{};
    bool focus_plugin_search_{};
    std::string keyboard_plugin_focus_id_;
    bool keyboard_plugin_navigation_consumed_{};
    bool logs_follow_live_{};
    bool operation_details_open_{};
    bool operation_details_popup_requested_{};
    float plugin_list_width_{};
    // The long-press peek: which card is enlarged, when the press began and the
    // card rectangle it started from (the expansion animates from that rect).
    std::string plugin_zoom_id_;
    std::string plugin_press_id_;
    ImVec2 plugin_press_rect_min_{};
    ImVec2 plugin_press_rect_max_{};
    double plugin_press_started_at_{};
    float plugin_press_scroll_{};
    bool plugin_press_in_strip_{};
    bool plugin_press_on_switch_{};
    // While the grid draws it accumulates the bounding box of every card; the
    // press handler reads the previous frame's box, so a press inside the card
    // block pages the reel and a press in the outer padding drags the shell.
    ImRect plugin_card_bounds_;
    ImRect plugin_card_bounds_next_;
    ImRect plugin_pager_rect_;
    bool plugin_grid_drag_{};
    ImVec2 plugin_grid_drag_origin_{};
    bool plugin_press_panned_{};
    bool plugin_switch_drag_active_{};
    std::string plugin_switch_drag_id_;
    float plugin_switch_drag_px_{};
    float plugin_switch_drag_velocity_{};
    bool plugin_topbar_drag_{};
    bool plugin_reel_armed_{};
    // Paging: the visible page, the reel position and the eased pager capsule.
    int plugin_page_{};
    float plugin_scroll_px_{};
    float plugin_scroll_velocity_{};
    float plugin_pager_anim_{-1.0f};
    float plugin_zoom_grow_{};
    std::string performance_selected_plugin_id_;
    std::size_t selected_log_index_{};
    std::uint64_t favorites_revision_{1};
    bool visible_plugins_cache_valid_{};
    std::uint64_t visible_plugins_cache_revision_{};
    std::string visible_plugins_cache_search_;
    anomaly::PlatformUiPluginFilter visible_plugins_cache_filter_{
        anomaly::PlatformUiPluginFilter::All};
    anomaly::PlatformUiPluginSort visible_plugins_cache_sort_{
        anomaly::PlatformUiPluginSort::Name};
    bool visible_plugins_cache_developer_mode_{};
    std::uint64_t visible_plugins_cache_favorites_revision_{};
    std::vector<anomaly::InstalledPluginView> visible_plugins_cache_;
    struct CachedPluginRowText {
        bool valid{};
        bool favorite{};
        float text_width{};
        float name_width{};
        std::string name;
        std::string metadata;
    };
    std::uint64_t row_text_cache_revision_{};
    float row_text_cache_font_size_{};
    std::unordered_map<std::string, CachedPluginRowText> row_text_cache_;
    struct CachedPluginTileText {
        bool valid{};
        float text_width{};
        std::string name;
        std::string metadata;
    };
    std::uint64_t tile_text_cache_revision_{};
    float tile_text_cache_name_size_{};
    float tile_text_cache_small_size_{};
    std::unordered_map<std::string, CachedPluginTileText> tile_text_cache_;
    bool logs_cache_valid_{};
    std::uint64_t logs_cache_revision_{};
    std::string logs_cache_text_filter_;
    std::string logs_cache_plugin_filter_;
    std::vector<std::string> cached_log_events_;
    std::vector<std::size_t> cached_log_filtered_;
    int performance_callback_filter_{};
    int performance_state_filter_{};
    int performance_sort_{};
    SettingsSection settings_section_{SettingsSection::Interface};
    SettingsSection settings_drawing_section_{SettingsSection::Interface};
    bool settings_section_heading_drawn_{};
    anomaly::PlatformSettingsSnapshot settings_snapshot_;
    std::optional<anomaly::PlatformSettingsValues> settings_draft_;
    std::optional<std::uint32_t> settings_scale_edit_percent_;
    std::uint64_t settings_base_revision_{};
    std::shared_ptr<SettingsApplyMailbox> settings_apply_mailbox_{
        std::make_shared<SettingsApplyMailbox>()};
    std::shared_ptr<RepositoryConfigureMailbox> repository_configure_mailbox_{
        std::make_shared<RepositoryConfigureMailbox>()};
    std::optional<anomaly::PlatformSettingsApplyRequest> pending_settings_apply_;
    std::optional<anomaly::PluginRepositoryConfig> pending_repository_configure_;
    std::optional<std::string> settings_route_to_record_;
    std::optional<Route> settings_pending_route_;
    std::optional<Route> settings_route_after_save_;
    std::vector<anomaly::PlatformSettingsValidationError> settings_validation_errors_;
    std::string settings_apply_error_;
    bool settings_save_pending_{};
    bool settings_route_restored_{};
    // Accepted is process-local; the persisted value decides the next launch.
    bool notice_accepted_{};
    bool notice_agreed_{};
    bool notice_popup_opened_{};
    bool notice_revealed_{};
    // Notice document; null when the installation is missing it.
    std::shared_ptr<const anomaly::NoticeDocument> notice_document_;
    std::optional<std::uint32_t> notice_accept_pending_;
    std::shared_ptr<NoticeAcceptMailbox> notice_accept_mailbox_{
        std::make_shared<NoticeAcceptMailbox>()};
    std::optional<std::string> pending_external_url_;
    bool settings_hotkey_capture_{};
    bool settings_hotkey_hide_all_{};
    std::array<bool, 256> settings_hotkey_down_{};
    bool settings_leave_popup_requested_{};
    bool repo_editor_loaded_{};
    bool repo_editor_master_enabled_{true};
    bool repo_editor_allow_insecure_{};
    std::vector<RepositoryChannelRow> repo_editor_rows_;
    anomaly::PluginRepositoryConfig repo_editor_baseline_;
    std::string repo_editor_status_;
    bool repo_editor_status_failure_{};
    bool repo_editor_save_pending_{};
    std::array<char, 256> search_{};
    std::array<char, 256> performance_search_{};
    std::array<char, 256> settings_search_{};
    std::array<char, 128> log_filter_{};
    std::array<char, 32> address_{};
    std::array<char, 1024> write_bytes_{};
    int read_size_{128};
    bool patch_{true};
    bool developer_mode_{};
    bool read_requested_{};
    bool memory_write_requested_{};
    bool memory_invocation_pending_{};
    bool memory_confirmation_popup_requested_{};
    std::optional<PendingMemoryWrite> pending_memory_write_;
    std::uintptr_t last_address_{};
    std::vector<std::uint8_t> bytes_;
    std::string status_;
    std::string last_toast_status_;
    std::string toast_status_;
    bool status_failure_{};
    bool toast_failure_{};
    double toast_expires_at_{};
    std::string memory_status_{"Ready"};
};

std::shared_ptr<PlatformUi> g_platform_ui;
std::vector<std::shared_ptr<PlatformUi>> g_platform_ui_quarantine;
std::optional<anomaly::PlatformUiState> g_platform_ui_state;
std::mutex g_platform_ui_lifecycle_mutex;
bool g_platform_ui_shutdown_in_progress{};
bool g_platform_ui_shutdown_pending{};

void ReapPlatformUiQuarantineLocked() {
    std::erase_if(g_platform_ui_quarantine, [](const auto& owner) {
        return owner == nullptr || owner->CanReap();
    });
}

}  // namespace

bool StandaloneHostQuarantined(const PluginManager* owner) noexcept {
    return IsStandaloneHostQuarantined(owner);
}

bool InitializePlatformUi(
    PluginManager& plugins,
    PlatformDiagnostics diagnostics,
    std::shared_ptr<PluginManager> plugin_owner) {
    if (plugin_owner == nullptr || plugin_owner.get() != &plugins) return false;
    // A failed teardown leaves the old owner in place as a quarantine fence.
    // Retry its finalization before creating a new owner; otherwise a device
    // rebuild could run an old lifecycle callback beside a new UI instance.
    {
        std::shared_ptr<PlatformUi> previous;
        {
            std::scoped_lock lock(g_platform_ui_lifecycle_mutex);
            ReapPlatformUiQuarantineLocked();
            for (const auto& quarantined : g_platform_ui_quarantine) {
                if (quarantined->BelongsTo(plugins)) return false;
            }
            if (g_platform_ui_shutdown_in_progress) return false;
            previous = g_platform_ui;
            if (previous == nullptr && g_platform_ui_shutdown_pending) return false;
            if (previous != nullptr && !g_platform_ui_shutdown_pending) {
                return previous->BelongsTo(plugins);
            }
            if (previous != nullptr) g_platform_ui_shutdown_in_progress = true;
        }
        if (previous != nullptr) {
            PlatformUi::ShutdownResult result;
            try {
                result = previous->BeginShutdown();
            } catch (...) {
                previous->Quarantine();
                result = {};
            }
            {
                std::scoped_lock lock(g_platform_ui_lifecycle_mutex);
                g_platform_ui_shutdown_in_progress = false;
                if (!result.callbacks_drained) {
                    if (result.state) g_platform_ui_state = *result.state;
                    if (g_platform_ui == previous) g_platform_ui.reset();
                    try {
                        g_platform_ui_quarantine.push_back(previous);
                    } catch (...) {
                        g_platform_ui = std::move(previous);
                        g_platform_ui_shutdown_pending = true;
                        return false;
                    }
                    g_platform_ui_shutdown_pending = false;
                    return false;
                }
                if (!result.state || g_platform_ui != previous) {
                    g_platform_ui_shutdown_pending = true;
                    return false;
                }
                g_platform_ui_state = *result.state;
                g_platform_ui.reset();
                g_platform_ui_shutdown_pending = false;
            }
        }
    }

    if (diagnostics.settings_snapshot) {
        const anomaly::PlatformSettingsSnapshot settings = diagnostics.settings_snapshot();
        if (settings.ready) {
            anomaly::SetPlatformUiCustomColors(settings.values.interface_custom_colors);
            anomaly::SetPlatformUiPalette(settings.values.interface_palette);
        }
    }
    ApplyPlatformUiStyle();
    anomaly::PlatformUiState state;
    {
        std::scoped_lock lock(g_platform_ui_lifecycle_mutex);
        if (g_platform_ui_shutdown_in_progress) return false;
        if (g_platform_ui != nullptr) return g_platform_ui->BelongsTo(plugins);
        if (g_platform_ui_state) state = std::move(*g_platform_ui_state);
        auto ui = std::make_shared<PlatformUi>(
            plugins, std::move(diagnostics), std::move(state), std::move(plugin_owner));
        if (!ui->Ready()) return false;
        g_platform_ui = std::move(ui);
    }
    return true;
}

bool RevealPlatformUi() noexcept {
    std::shared_ptr<PlatformUi> ui;
    {
        std::scoped_lock lock(g_platform_ui_lifecycle_mutex);
        if (g_platform_ui_shutdown_in_progress) return false;
        ui = g_platform_ui;
    }
    return ui != nullptr && ui->Reveal();
}

bool ApplyHostUiManagementExpansionRequest() noexcept {
    if (!anomaly::ConsumeHostUiManagementExpansionRequest()) return false;
    std::shared_ptr<PlatformUi> ui;
    {
        std::scoped_lock lock(g_platform_ui_lifecycle_mutex);
        if (!g_platform_ui_shutdown_in_progress) ui = g_platform_ui;
    }
    if (ui != nullptr) {
        static_cast<void>(ui->Reveal());
        ui->ExpandManagementShell();
    }
    anomaly::SetHostUiMenusCollapsed(false);
    return true;
}

void PreparePlatformUiResources() noexcept {
    std::shared_ptr<PlatformUi> ui;
    {
        std::scoped_lock lock(g_platform_ui_lifecycle_mutex);
        ui = g_platform_ui;
    }
    if (ui != nullptr) ui->PrepareResources();
}

void DrawPlatformUi() {
    g_platform_shell_root = nullptr;
    g_platform_shell_visible = false;
    // A frame that never ran the plugin sync (minimized host, suppressed route,
    // embedded loop skipped) must not keep occluding the shell with old rects.
    if (!g_plugin_window_rects.empty() && g_plugin_window_rects_stamp_ms != 0 &&
        GetTickCount64() - g_plugin_window_rects_stamp_ms > 2000ULL) {
        g_plugin_window_rects.clear();
    }
    if (anomaly::HostUiAllHidden()) return;
    std::shared_ptr<PlatformUi> ui;
    {
        std::scoped_lock lock(g_platform_ui_lifecycle_mutex);
        ui = g_platform_ui;
    }
    if (ui != nullptr) ui->Draw();
}

bool PlatformUiCapturingHotkey() noexcept {
    std::shared_ptr<PlatformUi> ui;
    {
        std::scoped_lock lock(g_platform_ui_lifecycle_mutex);
        ui = g_platform_ui;
    }
    try {
        return ui != nullptr && ui->CapturingSettingsHotkey();
    } catch (...) {
        return false;
    }
}

// Called from the embedded frame loop right after plugins.Draw(): the shell's
// occlusion rectangles must describe the plugin windows drawn this frame, and a
// suppressed draw or hidden/collapsed shell clears them without scanning windows.
void SyncPlatformPluginWindowRects(const bool plugins_drawn) {
    if (!plugins_drawn || !g_platform_shell_visible) {
        g_plugin_window_rects.clear();
        return;
    }
    RecordPluginWindowRects();
}

void FlushPlatformUiActions() {
    std::shared_ptr<PlatformUi> ui;
    {
        std::scoped_lock lock(g_platform_ui_lifecycle_mutex);
        ui = g_platform_ui;
    }
    if (ui != nullptr) ui->Flush();
}

bool ShutdownPlatformUi() {
    std::shared_ptr<PlatformUi> ui;
    {
        std::scoped_lock lock(g_platform_ui_lifecycle_mutex);
        ReapPlatformUiQuarantineLocked();
        if (g_platform_ui_shutdown_in_progress) return false;
        ui = g_platform_ui;
        // A quarantined owner still owns callbacks and the ImGui context's
        // lifetime fence. Treat it as an incomplete shutdown even though no
        // active owner is published, so callers cannot destroy a context that
        // late callbacks may still reference.
        if (ui == nullptr) {
            return g_platform_ui_quarantine.empty() && !g_platform_ui_shutdown_pending;
        }
        g_platform_ui_shutdown_in_progress = true;
    }

    PlatformUi::ShutdownResult result;
    try {
        result = ui->BeginShutdown();
    } catch (...) {
        ui->Quarantine();
        result = {};
    }

    {
        std::scoped_lock lock(g_platform_ui_lifecycle_mutex);
        g_platform_ui_shutdown_in_progress = false;
        if (!result.callbacks_drained) {
            if (result.state) g_platform_ui_state = *result.state;
            if (g_platform_ui == ui) g_platform_ui.reset();
            try {
                g_platform_ui_quarantine.push_back(ui);
            } catch (...) {
                g_platform_ui = std::move(ui);
                g_platform_ui_shutdown_pending = true;
                return false;
            }
            g_platform_ui_shutdown_pending = false;
            // The owner is now quarantined, not released. The caller must
            // retain the graphics generation until the quarantine is reaped.
            return false;
        }
        if (!result.state || g_platform_ui != ui) {
            g_platform_ui_shutdown_pending = true;
            return false;
        }
        g_platform_ui_state = *result.state;
        g_platform_ui.reset();
        g_platform_ui_shutdown_pending = false;
    }
    return true;
}

bool QuarantinePlatformUi(std::chrono::milliseconds wait_timeout) noexcept {
    const auto bounded_timeout = (std::max)(wait_timeout, std::chrono::milliseconds::zero());
    const auto deadline = bounded_timeout == std::chrono::milliseconds::max()
        ? std::chrono::steady_clock::time_point::max()
        : std::chrono::steady_clock::now() + bounded_timeout;
    for (;;) {
        {
            std::scoped_lock lock(g_platform_ui_lifecycle_mutex);
            if (!g_platform_ui_shutdown_in_progress) break;
        }
        if (deadline != std::chrono::steady_clock::time_point::max() &&
            std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::shared_ptr<PlatformUi> ui;
    {
        std::scoped_lock lock(g_platform_ui_lifecycle_mutex);
        if (g_platform_ui_shutdown_in_progress) return false;
        ReapPlatformUiQuarantineLocked();
        ui = std::move(g_platform_ui);
        g_platform_ui_shutdown_pending = false;
        if (ui == nullptr) return true;
        ui->Quarantine();
        try {
            g_platform_ui_quarantine.push_back(ui);
        } catch (...) {
            // Keep the closed owner published so a later bounded shutdown can
            // retry the handoff instead of destroying it on allocation failure.
            g_platform_ui = std::move(ui);
            g_platform_ui_shutdown_pending = true;
            return false;
        }
    }
    return true;
}

bool PlatformUiQuarantined(const PluginManager* owner) noexcept {
    std::scoped_lock lock(g_platform_ui_lifecycle_mutex);
    ReapPlatformUiQuarantineLocked();
    const bool active_closing = g_platform_ui != nullptr && g_platform_ui->Closing() &&
        (owner == nullptr || g_platform_ui->BelongsTo(*owner));
    if (active_closing) return true;
    if (owner == nullptr) return !g_platform_ui_quarantine.empty();
    return std::any_of(g_platform_ui_quarantine.begin(), g_platform_ui_quarantine.end(),
        [owner](const auto& quarantined) {
            return quarantined != nullptr && quarantined->BelongsTo(*owner);
        });
}

void RunPlatform(
    const std::filesystem::path& root,
    const AnalyzerConfig& config,
    std::stop_token stop_token,
    anomaly::CoreMemoryServices memory_services,
    std::shared_ptr<anomaly::Ue5NteAdapter> adapter,
    PlatformDiagnostics diagnostics,
    std::shared_ptr<PluginManager> plugin_owner,
    PlatformWindowAppearance appearance) {
    static_cast<void>(memory_services);
    if (plugin_owner == nullptr) return;
    PluginManager& plugins = *plugin_owner;
    // Keep the native host state heap-backed so a deferred quarantine can
    // retain the ImGui/D3D generation after this worker returns.
    auto host_owner = std::make_unique<HostWindow>();
    HostWindow& host = *host_owner;
    host.appearance = std::move(appearance);
    host.plugin_owner = plugin_owner;
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW window_class{
        sizeof(WNDCLASSEXW), CS_CLASSDC, WindowProc, 0, 0, instance, nullptr, nullptr, nullptr,
        nullptr, L"AnomalyPluginPlatformWindow", nullptr};
    bool class_registered{};
    bool imgui_context_created{};
    bool imgui_win32_initialized{};
    bool imgui_dx11_initialized{};
    bool plugin_context_published{};
    bool plugin_service_published{};
    bool tick_callback_installed{};
    bool ui_initialized{};
    bool cleanup_finished{};
    std::shared_ptr<std::mutex> plugin_mutex;
    auto retain_generation = [&]() noexcept {
        if (host.window != nullptr) ShowWindow(host.window, SW_HIDE);
        RetainStandaloneHostOwner(host.plugin_owner);
        // The heap owner keeps g_window, the ImGui context and D3D interfaces
        // valid until the process boundary if another transition still holds
        // the UI lifecycle lock.
        host_owner.release();
        cleanup_finished = true;
    };
    struct CleanupGuard final {
        std::function<void()> cleanup;
        ~CleanupGuard() noexcept {
            if (cleanup) cleanup();
        }
    } guard;
    guard.cleanup = [&]() noexcept {
        if (cleanup_finished) return;
        bool can_release = true;
        if (tick_callback_installed && adapter != nullptr) {
            const bool tick_drained = adapter->ClearTickCallback(std::chrono::seconds(5));
            tick_callback_installed = false;
            if (!tick_drained) {
                std::ofstream(root / L"anomaly-platform.log", std::ios::app)
                    << "standalone tick shutdown deadline exceeded; "
                       "retaining host generation\n";
                if (ui_initialized) {
                    try { static_cast<void>(QuarantinePlatformUi(std::chrono::milliseconds(100))); }
                    catch (...) { }
                }
                retain_generation();
                return;
            }
        }
        if (ui_initialized) {
            bool ui_released{};
            try {
                ui_released = ShutdownPlatformUi();
            } catch (...) {
                ui_released = false;
            }
            if (!ui_released) {
                try {
                    // Quarantine is a successful handoff, but it is not a
                    // release: callbacks may still hold the old ImGui
                    // context. Retain this host generation unconditionally.
                    static_cast<void>(QuarantinePlatformUi(std::chrono::milliseconds(100)));
                } catch (...) {
                }
                ui_released = false;
            }
            if (ui_released) {
                ui_initialized = false;
            } else {
                can_release = false;
            }
        }
        if (can_release && (plugin_context_published || plugin_service_published) &&
            plugin_mutex != nullptr) {
            std::unique_lock plugin_lock(*plugin_mutex, std::defer_lock);
            if (!plugin_lock.try_lock()) {
                can_release = false;
            } else {
                try {
                    if (plugin_service_published) {
                        plugins.SetNteEscMenuHostAction({});
                        plugins.SetUiService(nullptr);
                        plugin_service_published = false;
                    }
                    if (plugin_context_published) {
                        plugins.SetImGuiContext(nullptr);
                        plugin_context_published = false;
                    }
                } catch (...) {
                    can_release = false;
                }
            }
        }
        if (!can_release) {
            retain_generation();
            return;
        }
        anomaly::glass::ShutdownRenderer();
        if (imgui_dx11_initialized) {
            try { ImGui_ImplDX11_Shutdown(); } catch (...) { }
            imgui_dx11_initialized = false;
        }
        if (imgui_win32_initialized) {
            try { ImGui_ImplWin32_Shutdown(); } catch (...) { }
            imgui_win32_initialized = false;
        }
        if (imgui_context_created) {
            try {
                if (ImGui::GetCurrentContext() != nullptr) ImGui::DestroyContext();
            } catch (...) { }
            imgui_context_created = false;
        }
        try { DestroyDevice(host); } catch (...) { }
        if (host.window != nullptr) {
            try { DestroyWindow(host.window); } catch (...) { }
            host.window = nullptr;
        }
        if (class_registered) {
            try { UnregisterClassW(window_class.lpszClassName, instance); } catch (...) { }
            class_registered = false;
        }
        if (g_window == &host) g_window = nullptr;
        cleanup_finished = true;
    };
    host.visible = config.platform_visible;
    host.toggle_key = config.platform_toggle_key;
    host.hide_all_key = config.platform_hide_all_key;
    const auto settings_snapshot = diagnostics.settings_snapshot;
    if (settings_snapshot) {
        const auto settings = settings_snapshot();
        if (settings.ready) {
            host.toggle_key = settings.values.input_menu_toggle;
            host.hide_all_key = settings.values.input_hide_all_toggle;
        }
    }
    host.menu_hotkey.Configure(
        host.toggle_key, GetAsyncKeyState(static_cast<int>(host.toggle_key)));
    host.hide_all_hotkey.Configure(
        host.hide_all_key, GetAsyncKeyState(static_cast<int>(host.hide_all_key)));
    if (config.platform_attach_to_process_window) {
        for (int attempt = 0;
             attempt < 100 && host.target == nullptr && !stop_token.stop_requested();
             ++attempt) {
            host.target = FindProcessWindow();
            if (host.target == nullptr) Sleep(100);
        }
        if (stop_token.stop_requested()) {
            return;
        }
        host.attached = host.target != nullptr;
    }
    g_window = &host;

    class_registered = RegisterClassExW(&window_class) != 0;
    const DWORD extended_style =
        host.appearance.show_in_taskbar ? WS_EX_APPWINDOW : WS_EX_TOOLWINDOW;
    const DWORD window_style = host.attached ? WS_POPUP : WS_OVERLAPPEDWINDOW;
    // The attached window covers a game client area, so it is sized to that.
    // The standalone window is a fixed-size surface that has to be deliberately
    // larger than the shell: the shell keeps its own 1180x700 size and the
    // surrounding margin is what a theme sticker overhangs into, which is how
    // the pop-out effect is visible outside the game.
    constexpr int kStandaloneWindowWidth = 1480;
    constexpr int kStandaloneWindowHeight = 940;
    host.window = CreateWindowExW(
        extended_style, window_class.lpszClassName, L"Anomaly Plugin Platform", window_style,
        120, 100, kStandaloneWindowWidth, kStandaloneWindowHeight,
        host.attached ? host.target : nullptr, nullptr, instance, nullptr);
    if (host.window != nullptr && host.appearance.setup_window) {
        host.appearance.setup_window(host.window);
    }
    if (host.window == nullptr || !CreateDevice(host)) {
        std::ofstream(root / L"anomaly-platform.log", std::ios::app)
            << "platform window/device creation failed: " << GetLastError() << '\n';
        return;
    }
    // Makes the desktop compositor honour the swap chain's alpha, so the frame
    // stops being an opaque rectangle over the game. Failure only costs
    // transparency, so it is recorded rather than treated as fatal.
    host.alpha_composited = EnableHostWindowTransparency(host.window);
    const bool alpha_composited = host.alpha_composited;
    {
        std::ofstream log(root / L"anomaly-platform.log", std::ios::app);
        log << "pid=" << GetCurrentProcessId() << " window=" << host.window
            << " attached=" << (host.attached ? 1 : 0) << " target=" << host.target
            << " alphaComposited=" << (alpha_composited ? 1 : 0) << '\n';
    }

    IMGUI_CHECKVERSION();
    imgui_context_created = ImGui::CreateContext() != nullptr;
    if (!imgui_context_created) return;
    static_cast<void>(ConfigurePlatformUiFontAtlas(root));
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigNavCursorVisibleAuto = false;
    io.ConfigNavEscapeClearFocusWindow = true;
    host.imgui_ini_path = std::make_shared<std::string>((root / L"anomaly-imgui.ini").string());
    io.IniFilename = host.imgui_ini_path->c_str();
    imgui_win32_initialized = ImGui_ImplWin32_Init(host.window);
    if (!imgui_win32_initialized) return;
    imgui_dx11_initialized = ImGui_ImplDX11_Init(host.device, host.context);
    if (!imgui_dx11_initialized) return;
    // The standalone host owns its device, so it can give the shell real
    // backdrop glass. A failure only costs the effect: every surface has a
    // solid fallback.
    if (!anomaly::glass::InitializeRenderer(host.device, host.context)) {
        std::ofstream(root / L"anomaly-platform.log", std::ios::app)
            << "liquid glass renderer unavailable; using solid surfaces\n";
    }
    ApplyPlatformUiStyle();
    static_cast<void>(CreateStandaloneHeaderLogo(host));

    plugin_mutex = std::make_shared<std::mutex>();
    const auto lifecycle_invoke = diagnostics.lifecycle_invoke;
    auto* const plugin_manager = &plugins;
    diagnostics.lifecycle_invoke = [lifecycle_invoke, plugin_mutex, plugin_manager](
        std::function<void()> operation) -> std::uint32_t {
        auto guarded = [plugin_mutex, plugin_manager, operation = std::move(operation)]() mutable {
            plugin_manager->RunLifecycleOperation(*plugin_mutex, std::move(operation));
        };
        if (lifecycle_invoke) return lifecycle_invoke(std::move(guarded));
        try {
            guarded();
            return ERROR_SUCCESS;
        } catch (...) {
            return ERROR_UNHANDLED_EXCEPTION;
        }
    };
    const auto lifecycle_post = diagnostics.lifecycle_post;
    diagnostics.lifecycle_post = [
        lifecycle_post, lifecycle_invoke, plugin_mutex, plugin_manager](
        std::function<void()> operation) -> std::uint32_t {
        auto guarded = [plugin_mutex, plugin_manager, operation = std::move(operation)]() mutable {
            plugin_manager->RunLifecycleOperation(*plugin_mutex, std::move(operation));
        };
        if (lifecycle_post) return lifecycle_post(std::move(guarded));
        if (lifecycle_invoke) return lifecycle_invoke(std::move(guarded));
        try {
            guarded();
            return ERROR_SUCCESS;
        } catch (...) {
            return ERROR_UNHANDLED_EXCEPTION;
        }
    };
    if (adapter != nullptr) {
        tick_callback_installed = true;
        const auto game_pump = diagnostics.game_pump;
        adapter->SetTickCallback([plugin_mutex, &plugins, game_pump](double delta_seconds) {
            if (game_pump) static_cast<void>(game_pump());
            anomaly::TryGameUpdate(*plugin_mutex, [&] { plugins.GameUpdate(delta_seconds); });
        });
    }
    ui_initialized = InitializePlatformUi(plugins, std::move(diagnostics), plugin_owner);
    if (!ui_initialized) {
        // A pending owner is a teardown fence. Do not expose this new ImGui
        // context as a second management surface when the handoff is blocked.
        return;
    }
    {
        std::scoped_lock lock(*plugin_mutex);
        plugin_context_published = true;
        plugins.SetImGuiContext(ImGui::GetCurrentContext());
        plugin_service_published = true;
        plugins.SetNteEscMenuHostAction(anomaly::RequestHostUiManagementExpansion);
        plugins.SetUiService(anomaly::HostUiServiceTable());
    }
    // Match the embedded renderer: the native host remains available while
    // Insert collapses the management and plugin surfaces into their chrome.
    anomaly::SetHostUiMenusCollapsed(!host.visible);
    if (host.attached) PlaceAttachedWindow(host);
    ShowWindow(host.window, host.visible ? (host.attached ? SW_SHOWNOACTIVATE : SW_SHOWDEFAULT) : SW_HIDE);
    UpdateWindow(host.window);

    auto previous = std::chrono::steady_clock::now();
    bool running = true;
    while (running && !stop_token.stop_requested()) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
            if (message.message == WM_QUIT) running = false;
        }
        if (settings_snapshot) {
            const auto settings = settings_snapshot();
            if (settings.ready) {
                host.toggle_key = settings.values.input_menu_toggle;
                host.hide_all_key = settings.values.input_hide_all_toggle;
            }
        }
        // The menu hotkey must only react while the game (or, in attached mode,
        // the overlay host itself) owns focus, not while the user is typing in
        // an unrelated application.
        const HWND foreground_window = GetForegroundWindow();
        const bool host_window_focused =
            host.window != nullptr && foreground_window == host.window;
        const bool game_window_focused =
            host.attached && host.target != nullptr &&
            foreground_window == host.target;
        const bool menu_focus = host_window_focused || game_window_focused;
        const int toggle_state = GetAsyncKeyState(static_cast<int>(host.toggle_key));
        const int hide_all_state = GetAsyncKeyState(static_cast<int>(host.hide_all_key));
        const bool recording_hotkey = PlatformUiCapturingHotkey();
        host.menu_hotkey.Configure(host.toggle_key, toggle_state);
        host.hide_all_hotkey.Configure(host.hide_all_key, hide_all_state);
        const bool toggle_hide_all = host.hide_all_hotkey.Consume(
            recording_hotkey, menu_focus, hide_all_state, host_window_focused);
        if (toggle_hide_all && host.hide_all_key != host.toggle_key) {
            anomaly::SetHostUiAllHidden(!anomaly::HostUiAllHidden());
        }
        if (host.menu_hotkey.Consume(
                recording_hotkey, menu_focus, toggle_state, host_window_focused)) {
            const bool expanding = !host.visible || anomaly::HostUiMenusCollapsed();
            anomaly::SetHostUiMenusCollapsed(!expanding);
            if (!host.visible) {
                host.visible = true;
                if (host.attached) PlaceAttachedWindow(host);
                ShowWindow(host.window, host.attached ? SW_SHOWNOACTIVATE : SW_SHOW);
            }
            if (expanding) static_cast<void>(RevealPlatformUi());
        }
        if (ApplyHostUiManagementExpansionRequest() && !host.visible) {
            host.visible = true;
            if (host.attached) PlaceAttachedWindow(host);
            ShowWindow(host.window, host.attached ? SW_SHOWNOACTIVATE : SW_SHOW);
        }
        const auto now = std::chrono::steady_clock::now();
        const double delta = std::chrono::duration<double>(now - previous).count();
        previous = now;
        plugins.RunLifecycleOperation(*plugin_mutex, [&] {
            static_cast<void>(plugins.MaintenancePluginState());
            if (adapter == nullptr) plugins.GameUpdate(delta);
        });
        plugins.PersistUiWindowState();
        if (host.attached && !IsWindow(host.target)) running = false;
        if (host.visible && host.attached && !IsIconic(host.target)) PlaceAttachedWindow(host);
        if (anomaly::HostUiAllHidden()) {
            UpdateHostWindowRegion(host);
            Sleep(10);
            continue;
        }
        if (!host.visible || IsIconic(host.window) || (host.attached && IsIconic(host.target))) {
            Sleep(50);
            continue;
        }
        if (host.render_target == nullptr && !CreateRenderTarget(host)) {
            Sleep(10);
            continue;
        }

        ImGui_ImplDX11_NewFrame();
        if (io.Fonts->TexID != 0 && io.Fonts->TexPixelsRGBA32 != nullptr) {
            ReleasePlatformUiFontAtlas(PlatformUiFontRetention::Rebuildable);
        }
        ImGui_ImplWin32_NewFrame();
        {
            std::scoped_lock lock(*plugin_mutex);
            PreparePlatformUiResources();
        }
        ImGui::NewFrame();
        anomaly::PrepareHostUiFrame();
        {
            std::scoped_lock lock(*plugin_mutex);
            DrawPlatformUi();
            // No plugin draw before the notice is accepted.
            const bool plugin_draw_suppressed = anomaly::HostUiPluginDrawSuppressed();
            if (!plugin_draw_suppressed) {
                plugins.Draw(ImGui::GetCurrentContext());
            }
            SyncPlatformPluginWindowRects(!plugin_draw_suppressed);
            // Plugin windows always sit above the framework shell: clicking the
            // shell must not raise it over them, so the shell goes to the display
            // back every frame, children first after their root.
            if (g_platform_shell_root != nullptr && !plugin_draw_suppressed) {
                ImGui::BringWindowToDisplayBack(g_platform_shell_root);
            }
        }
        ImGui::Render();
        UpdateHostWindowRegion(host);
        host.context->OMSetRenderTargets(1, &host.render_target, nullptr);
        if (host.appearance.background_color) {
            host.appearance.clear_color = host.appearance.background_color();
        }
        host.context->ClearRenderTargetView(host.render_target, host.appearance.clear_color.data());
        anomaly::glass::PrepareDrawData(ImGui::GetDrawData());
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        host.swap_chain->Present(1, 0);
        FlushPlatformUiActions();
    }

    // Stop the external tick source before draining lifecycle UI callbacks so
    // it cannot reacquire the shared plugin gate during the handoff.
    if (adapter != nullptr) {
        const bool tick_drained = adapter->ClearTickCallback(std::chrono::seconds(5));
        tick_callback_installed = false;
        if (!tick_drained) {
            std::ofstream(root / L"anomaly-platform.log", std::ios::app)
                << "standalone tick shutdown deadline exceeded; retaining host generation\n";
            if (ui_initialized) {
                try { static_cast<void>(QuarantinePlatformUi(std::chrono::milliseconds(100))); }
                catch (...) { }
            }
            retain_generation();
            return;
        }
    }
    const auto shutdown_deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    bool ui_shutdown{};
    while (!ui_shutdown && std::chrono::steady_clock::now() < shutdown_deadline) {
        ui_shutdown = ShutdownPlatformUi();
        if (ui_shutdown) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!ui_shutdown) {
        std::ofstream(root / L"anomaly-platform.log", std::ios::app)
            << "standalone UI shutdown deadline exceeded; continuing host cleanup\n";
        // Quarantine never proves that callbacks have drained. Do not destroy
        // the ImGui context from this worker regardless of whether the bounded
        // handoff succeeds or another transition still owns the active UI.
        static_cast<void>(QuarantinePlatformUi(std::chrono::milliseconds(100)));
        std::ofstream(root / L"anomaly-platform.log", std::ios::app)
            << "standalone UI quarantine recorded; retaining graphics generation\n";
        retain_generation();
        return;
    }
    ui_initialized = false;
    guard.cleanup();
}

}  // namespace ue5mem
