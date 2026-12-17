#include "renderer_internal.hpp"
#include "dx11/renderer.hpp"
#include "dx12/renderer.hpp"
#include "anomaly/host_ui_service.hpp"
#include "anomaly/platform_ui_input_policy.hpp"
#include "anomaly/liquid_glass.hpp"
#include "anomaly/platform_ui_theme.hpp"
#include "anomaly/structured_logger.hpp"
#include "embedded_ui_resource_render_backend.hpp"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <backends/imgui_impl_dx11.h>
#include <backends/imgui_impl_dx12.h>
#include <backends/imgui_impl_win32.h>
#include <chrono>
#include <fstream>
#include <functional>
#include <imgui.h>
#include <mutex>
#include <set>
#include <sstream>
#include <optional>
#include <utility>

namespace ue5mem::embedded {

// Says why the overlay is not on screen.
//
// Embedded start-up used to be entirely silent: a dozen separate conditions
// could each abandon the frame with a bare `return`, so a user whose overlay
// never appeared had nothing to go on and neither did anyone reading a bug
// report. Every abandoned start-up now names its reason exactly once per
// reason, which keeps a per-frame path from turning into a log flood while
// still surfacing the first cause and any later change of cause.
void ReportEmbeddedGate(
    const EmbeddedState& state, const char* reason, const std::string& detail,
    const char* prefix) noexcept {
    try {
        static std::mutex mutex;
        static std::set<std::string> reported;
        const std::string key = std::string(reason) + '|' + detail;
        {
            std::scoped_lock lock(mutex);
            if (!reported.insert(key).second) return;
        }
        std::string message = std::string(prefix) + reason;
        if (!detail.empty()) message += " (" + detail + ")";
        std::ofstream(state.root / L"anomaly-platform.log", std::ios::app)
            << "pid=" << GetCurrentProcessId() << ' ' << message << std::endl;
        if (state.diagnostics.logger != nullptr) {
            anomaly::LogDetails details;
            details.thread_domain = anomaly::LogThreadDomain::Render;
            details.event_id = "embedded.gate";
            static_cast<void>(state.diagnostics.logger->Log(
                anomaly::LogLevel::Warning, "embedded-renderer", message, std::move(details)));
        }
    } catch (...) {
    }
}

void UpdateOutputArea(EmbeddedState& state) {
    RECT output_rect{};
    if (state.window != nullptr && GetClientRect(state.window, &output_rect)) {
        const LONG width = (std::max)(0L, output_rect.right - output_rect.left);
        const LONG height = (std::max)(0L, output_rect.bottom - output_rect.top);
        state.selected_area =
            static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
    }
}

void UpdateMenuCursor(EmbeddedState& state, bool active) {
    ImGuiIO& io = ImGui::GetIO();
    io.MouseDrawCursor = active;
    if (active) {
        io.ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
    } else {
        io.ConfigFlags |= ImGuiConfigFlags_NoMouse;
    }
    if (active) {
        if (!state.menu_cursor_active) {
            io.ClearEventsQueue();
            io.ClearInputMouse();
            state.previous_capture = GetCapture();
            state.cursor_clip_saved = GetClipCursor(&state.previous_cursor_clip) != FALSE;
            ReleaseCapture();
            state.menu_cursor_active = true;
        }
        ClipCursor(nullptr);
        return;
    }
    if (!state.menu_cursor_active) return;
    io.ClearEventsQueue();
    io.ClearInputKeys();
    io.ClearInputMouse();
    if (state.cursor_clip_saved) ClipCursor(&state.previous_cursor_clip);
    if (state.previous_capture != nullptr && IsWindow(state.previous_capture)) {
        SetCapture(state.previous_capture);
    }
    state.previous_capture = nullptr;
    state.cursor_clip_saved = false;
    state.menu_cursor_active = false;
    // The game owns the native cursor once menu capture ends. Synthesizing a
    // cursor message here races its WndProc and causes visible flicker.
}

void ReportRenderEvent(const EmbeddedState& state, const char* event, const char* message,
                       HRESULT result) noexcept {
    if (!state.diagnostics.logger) return;
    try {
        anomaly::LogDetails details;
        details.thread_domain = anomaly::LogThreadDomain::Render;
        details.event_id = event;
        details.fields.push_back({"buffer_epoch", std::to_string(state.dx12.back_buffer_epoch)});
        details.fields.push_back({"submissions", std::to_string(state.execute_hook_calls.load())});
        details.fields.push_back({"menu_collapsed", anomaly::HostUiMenusCollapsed() ? "1" : "0"});
        details.fields.push_back({"all_hidden", anomaly::HostUiAllHidden() ? "1" : "0"});
        if (FAILED(result)) details.fields.push_back({"hresult", std::to_string(result)});
        static_cast<void>(state.diagnostics.logger->Log(anomaly::LogLevel::Info, "render",
            message, std::move(details)));
    } catch (...) {
    }
}

// DXGI presents both APIs. Report the device behind a rejected swap chain.
std::string DescribeSwapChainApi(IDXGISwapChain* swap_chain) {
    if (swap_chain == nullptr) return "swapChain=null";
    std::string description = "api=";
    void* probe{};
    const auto query = [&](const IID& id) {
        probe = nullptr;
        return SUCCEEDED(swap_chain->GetDevice(id, &probe)) && probe != nullptr;
    };
    if (query(__uuidof(ID3D12Device))) {
        description += "d3d12";
    } else if (query(__uuidof(ID3D11Device))) {
        description += "d3d11";
    } else if (query(IID{0x9b7e4c0f, 0x342c, 0x4106, {0xa1, 0x9f, 0x4f, 0x27, 0x04, 0xf6, 0x89, 0xf0}})) {
        // ID3D10Device1.
        description += "d3d10";
    } else {
        description += "unknown";
    }
    if (probe != nullptr) static_cast<IUnknown*>(probe)->Release();
    DXGI_SWAP_CHAIN_DESC layout{};
    if (SUCCEEDED(swap_chain->GetDesc(&layout))) {
        description += " buffers=" + std::to_string(layout.BufferCount) +
            " format=" + std::to_string(static_cast<int>(layout.BufferDesc.Format)) +
            " windowed=" + std::to_string(layout.Windowed ? 1 : 0);
    }
    return description;
}

std::uint64_t ValidateOutputWindow(const EmbeddedState& state, HWND window) {
    DWORD output_process{};
    GetWindowThreadProcessId(window, &output_process);
    RECT output_rect{};
    GetClientRect(window, &output_rect);
    const LONG width = output_rect.right - output_rect.left;
    const LONG height = output_rect.bottom - output_rect.top;
    if (output_process != GetCurrentProcessId() || !IsWindowVisible(window) ||
        width < 640 || height < 360) {
        ReportEmbeddedGate(
            state, "output window rejected",
            "process=" + std::to_string(output_process) +
                " visible=" + std::to_string(IsWindowVisible(window) ? 1 : 0) +
                " size=" + std::to_string(width) + "x" + std::to_string(height));
        return 0;
    }
    return static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
}

bool InitializeHostImGui(EmbeddedState& state) {
    IMGUI_CHECKVERSION();
    state.imgui_context = ImGui::CreateContext();
    if (state.imgui_context == nullptr) return false;
    static_cast<void>(ConfigurePlatformUiFontAtlas(state.root));
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NoMouseCursorChange;
    state.imgui_ini_path = (state.root / L"anomaly-imgui.ini").string();
    io.IniFilename = state.imgui_ini_path.c_str();
    state.win32_initialized = ImGui_ImplWin32_Init(state.window);
    return state.win32_initialized;
}

namespace {

// Drives the overlay from polled device state.
//
// Used only when the game window's procedure could not be exchanged. ImGui
// normally learns about input from window messages, so without that hook the
// overlay would draw but ignore the mouse entirely, which is barely better than
// not drawing at all. Polling is coarser -- no character input, no scroll
// accumulation between frames -- but it restores pointing and clicking, which is
// what the panels actually need.
void FeedPolledInput(const EmbeddedState& state) noexcept {
    if (state.window == nullptr) return;
    ImGuiIO& io = ImGui::GetIO();
    POINT cursor{};
    if (GetCursorPos(&cursor) && ScreenToClient(state.window, &cursor)) {
        io.AddMousePosEvent(static_cast<float>(cursor.x), static_cast<float>(cursor.y));
    }
    const bool foreground = GetForegroundWindow() == state.window;
    io.AddFocusEvent(foreground);
    if (!foreground) return;
    struct PolledButton {
        int virtual_key;
        int imgui_button;
    };
    static constexpr std::array<PolledButton, 3> buttons{{
        {VK_LBUTTON, 0}, {VK_RBUTTON, 1}, {VK_MBUTTON, 2}}};
    for (const PolledButton& button : buttons) {
        const bool down = (GetAsyncKeyState(button.virtual_key) & 0x8000) != 0;
        io.AddMouseButtonEvent(button.imgui_button, down);
    }
}

std::uint64_t SwapChainArea(IDXGISwapChain* swap_chain) {
    DXGI_SWAP_CHAIN_DESC description{};
    if (swap_chain == nullptr || FAILED(swap_chain->GetDesc(&description))) return 0;
    RECT rectangle{};
    if (description.OutputWindow == nullptr ||
        !GetClientRect(description.OutputWindow, &rectangle)) return 0;
    const auto width = (std::max)(0L, rectangle.right - rectangle.left);
    const auto height = (std::max)(0L, rectangle.bottom - rectangle.top);
    return static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
}

bool PreferSwapChain(const EmbeddedState& state, IDXGISwapChain* candidate) {
    if (state.source_swap_chain == candidate) return false;
    if (state.window == nullptr || !IsWindow(state.window) || !IsWindowVisible(state.window)) return true;
    const std::uint64_t candidate_area = SwapChainArea(candidate);
    return candidate_area > state.selected_area + state.selected_area / 4;
}

std::string LastErrorDetail(const char* label, unsigned long error) {
    return std::string(label) + "=" + std::to_string(error);
}

float HostDpiScale(const HWND window) noexcept {
    if (window == nullptr || !IsWindow(window)) return 0.0F;
    const UINT dpi = GetDpiForWindow(window);
    return dpi == 0 ? 0.0F : static_cast<float>(dpi) / 96.0F;
}

void SynchronizeHostFontScale(EmbeddedState& state) noexcept {
    if (state.plugins == nullptr) return;
    const float scale = HostDpiScale(state.window);
    if (scale > 0.0F) {
        static_cast<void>(state.plugins->UiResources().SetHostFontScale(scale));
    }
}

void NotifyRenderThread(
    const EmbeddedState& state, std::uint64_t capture_generation) noexcept {
    if (!state.diagnostics.render) return;
    try {
        state.diagnostics.render(capture_generation, GetCurrentThreadId());
    } catch (...) {
    }
}

// Everything after the device objects exist, which is identical whichever
// Direct3D version owns the back buffer. The resource backend serves both, so
// plugin fonts and icons work the same way on each.
bool CompleteGraphicsInitialization(EmbeddedState& state) {
    if (!InstallEmbeddedInput(state)) {
        // Losing the window procedure costs interactivity, not the overlay.
        // Tearing the renderer down here is what turned a recoverable input
        // problem into a completely dead platform: no UI service reaches the
        // plugins, so nothing renders and the hotkey never runs either.
        ReportEmbeddedGate(
            state, "window procedure could not be hooked; overlay stays visible but "
            "will not accept mouse or keyboard",
            LastErrorDetail("error", state.input_install_error));
    }
    {
        std::scoped_lock plugin_lock(*state.plugin_mutex);
        if (!state.lifecycle_invoker_bound) {
            const auto lifecycle_invoke = state.diagnostics.lifecycle_invoke;
            const auto lifecycle_post = state.diagnostics.lifecycle_post;
            const auto plugin_mutex = state.plugin_mutex;
            auto* const plugins = state.plugins;
            state.diagnostics.lifecycle_invoke = [lifecycle_invoke, plugin_mutex, plugins](
                std::function<void()> operation) -> std::uint32_t {
                auto guarded = [plugin_mutex, plugins, operation = std::move(operation)]() mutable {
                    plugins->RunLifecycleOperation(*plugin_mutex, std::move(operation));
                };
                if (lifecycle_invoke) return lifecycle_invoke(std::move(guarded));
                try {
                    guarded();
                    return ERROR_SUCCESS;
                } catch (...) {
                    return ERROR_UNHANDLED_EXCEPTION;
                }
            };
            state.diagnostics.lifecycle_post = [
                lifecycle_post, lifecycle_invoke, plugin_mutex, plugins](
                std::function<void()> operation) -> std::uint32_t {
                auto guarded = [plugin_mutex, plugins, operation = std::move(operation)]() mutable {
                    plugins->RunLifecycleOperation(*plugin_mutex, std::move(operation));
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
            state.lifecycle_invoker_bound = true;
        }
    }
    const auto plugin_owner = state.plugin_owner.lock();
    if (plugin_owner == nullptr ||
        !InitializePlatformUi(*state.plugins, state.diagnostics, plugin_owner)) {
        // A quarantined owner still references the previous generation. Do
        // not mark this context as initialized or publish a second UI owner.
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    {
        std::scoped_lock plugin_lock(*state.plugin_mutex);
        state.plugins->SetImGuiContext(ImGui::GetCurrentContext());
    }
    state.platform_ui_initialized = true;
    if (!state.ui_services.Publish(EmbeddedUiServiceTable())) {
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    const auto resource_backend = CreateEmbeddedUiResourceRenderBackend(state);
    if (resource_backend == nullptr) {
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    bool ui_device_rebuilt{};
    {
        std::scoped_lock plugin_lock(*state.plugin_mutex);
        SynchronizeHostFontScale(state);
        state.plugins->SetUiResourceRenderBackend(resource_backend);
        state.plugins->SetNteEscMenuHostAction(anomaly::RequestHostUiManagementExpansion);
        state.plugins->SetUiService(EmbeddedUiServiceTable());
        // The PluginManager owns logical font/texture generations. Do not
        // expose a fresh renderer generation until it has acknowledged the
        // current device generation.
        state.plugin_ui_device_active = true;
        ui_device_rebuilt = state.plugins->OnUiDeviceRebuilt();
    }
    if (!ui_device_rebuilt) {
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    state.renderer = RendererLifecycle::Ready;
    std::ostringstream message;
    message << "embedded=1 hwnd=" << state.window
            << " buffers=" << state.dx12.frames.size() << " ui_generation="
            << state.ui_services.Query().generation;
    if (state.diagnostics.logger != nullptr) {
        anomaly::LogDetails details;
        details.thread_domain = anomaly::LogThreadDomain::Render;
        details.event_id = "render.embedded_ready";
        static_cast<void>(state.diagnostics.logger->Log(
            anomaly::LogLevel::Info, "render", message.str(), std::move(details)));
    }
    // Also written to the plain platform log, which is where every abandoned
    // start-up above reports, so a successful one is visible in the same place.
    {
        std::ostringstream ready;
        ready << "api=" << (state.render_api == EmbeddedRenderApi::D3D11 ? "d3d11" : "d3d12")
              << " hwnd=0x" << std::hex << reinterpret_cast<std::uintptr_t>(state.window)
              << std::dec << " toggleKey=" << state.config.platform_toggle_key
              << " inputHooked=" << (state.input_installed ? 1 : 0);
        ReportEmbeddedGate(state, "ready", ready.str(), "embedded overlay: ");
    }
    return true;
}

bool InitializeGraphics(EmbeddedState& state, IDXGISwapChain* swap_chain, dx11::RenderTarget& target) {
    if (swap_chain == nullptr) return false;
    // Asking the swap chain settles which API owns the back buffer. Guessing
    // wrong here is what left the overlay waiting forever for a command queue
    // that a D3D11 title never creates.
    ID3D12Device* probe{};
    const bool is_d3d12 =
        SUCCEEDED(swap_chain->GetDevice(IID_PPV_ARGS(&probe))) && probe != nullptr;
    Release(probe);
    if (state.plugins == nullptr || state.quarantined_plugin_owner != nullptr ||
        PlatformUiQuarantined(state.plugins)) {
        // A retained owner is a generation fence. Do not allocate another
        // ImGui/device generation until the prior UI callbacks have drained.
        ReportEmbeddedGate(state, "plugin host unavailable or quarantined");
        return false;
    }
    // A previous device generation may have stopped accepting UI work but
    // still be waiting for an untracked callback. Finish that owner handoff
    // before allocating a new device/context generation.
    if (state.platform_ui_initialized &&
        !ReleaseGraphics(state, RendererLifecycle::Cold)) {
        return false;
    }
    state.renderer = RendererLifecycle::Discovering;
    const bool initialized = is_d3d12 ? dx12::Initialize(state, swap_chain)
                                      : dx11::Initialize(state, swap_chain, target);
    return initialized && CompleteGraphicsInitialization(state);
}

void DrawUiFrame(EmbeddedState* state, std::uint64_t capture_generation, bool probing, bool sampled) {
    if(state->diagnostics.render_pump) static_cast<void>(state->diagnostics.render_pump());
    const bool immediate_mode = state->render_api == EmbeddedRenderApi::D3D11;
    unsigned toggle_key = state->config.platform_toggle_key;
    unsigned hide_all_key = state->config.platform_hide_all_key;
    if (state->diagnostics.settings_snapshot) {
        const auto settings = state->diagnostics.settings_snapshot();
        if (settings.ready) {
            toggle_key = settings.values.input_menu_toggle;
            hide_all_key = settings.values.input_hide_all_toggle;
        }
    }
    const auto hotkeys = ConsumeEmbeddedMenuHotkeys(
        *state, toggle_key, hide_all_key, PlatformUiCapturingHotkey());
    if (hotkeys.toggle_hide_all) {
        anomaly::SetHostUiAllHidden(!anomaly::HostUiAllHidden());
        if (state->input_installed) state->ime.RequestApply();
    }
    if (hotkeys.toggle_menu) {
        const bool expanding = anomaly::HostUiMenusCollapsed();
        anomaly::SetHostUiMenusCollapsed(!expanding);
        // The shell's own close button marks the management window closed, and
        // that state is persisted. Collapsing is not the same as closing, so a
        // hotkey that only flipped the collapse flag could never bring a closed
        // shell back -- not in that session and not in any later one, because
        // start-up reads the persisted state and collapses again. Reopening here
        // is what makes the hotkey a way back in.
        if (expanding) static_cast<void>(RevealPlatformUi());
    }
    const bool expanded = ApplyHostUiManagementExpansionRequest();
    if (hotkeys.toggle_menu || hotkeys.toggle_hide_all || expanded) {
        ReportRenderEvent(*state, "render.visibility", expanded ? "Management window requested" :
            hotkeys.toggle_menu ? "Menu toggled" : "All overlays toggled");
    }

    PerformanceTimer ui_timer(
        state->performance, EmbeddedPerformanceStage::RenderUi, sampled);
    const auto prepare_lock_started = sampled ? std::chrono::steady_clock::now()
                                              : std::chrono::steady_clock::time_point{};
    {
        std::unique_lock plugin_lock(*state->plugin_mutex);
        const auto prepare_started = sampled ? std::chrono::steady_clock::now()
                                             : std::chrono::steady_clock::time_point{};
        if (sampled) {
            state->performance.Record(
                EmbeddedPerformanceStage::RenderPrepareLockWait,
                prepare_started - prepare_lock_started);
        }
        SynchronizeHostFontScale(*state);
        state->plugins->PrepareUiResources();
        PreparePlatformUiResources();
        if (sampled) {
            state->performance.Record(
                EmbeddedPerformanceStage::RenderPrepareLocked,
                std::chrono::steady_clock::now() - prepare_started);
        }
    }
    const auto frame_begin_started = sampled ? std::chrono::steady_clock::now()
                                             : std::chrono::steady_clock::time_point{};
    // Include staged plugin fonts before the first upload. DX12 reserves its
    // font descriptor during backend initialization, before any texture requests.
    if (immediate_mode) {
        ImGui_ImplDX11_NewFrame();
    } else {
        ImGui_ImplDX12_NewFrame();
    }
    const ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    if (atlas->TexID != 0 && atlas->TexPixelsRGBA32 != nullptr) {
        ReleasePlatformUiFontAtlas(PlatformUiFontRetention::Rebuildable);
    }
    UpdateMenuCursor(*state, anomaly::HostUiMenusCaptureMouse());
    ImGui_ImplWin32_NewFrame();
    if (!state->input_installed) FeedPolledInput(*state);
    ImGui::NewFrame();
    anomaly::PrepareHostUiFrame();
    if (sampled) {
        state->performance.Record(
            EmbeddedPerformanceStage::RenderFrameBegin,
            std::chrono::steady_clock::now() - frame_begin_started);
    }
    bool input_frame_published{};
    const auto draw_lock_started = sampled ? std::chrono::steady_clock::now()
                                           : std::chrono::steady_clock::time_point{};
    {
        std::unique_lock plugin_lock(*state->plugin_mutex);
        auto phase_started = sampled ? std::chrono::steady_clock::now()
                                     : std::chrono::steady_clock::time_point{};
        if (sampled) {
            state->performance.Record(
                EmbeddedPerformanceStage::RenderDrawLockWait,
                phase_started - draw_lock_started);
        }
        input_frame_published = PublishEmbeddedInputFrame(*state);
        if (sampled) {
            const auto phase_completed = std::chrono::steady_clock::now();
            state->performance.Record(
                EmbeddedPerformanceStage::RenderInput,
                phase_completed - phase_started);
            phase_started = phase_completed;
        }
        DrawPlatformUi();
        if (sampled) {
            const auto phase_completed = std::chrono::steady_clock::now();
            state->performance.Record(
                EmbeddedPerformanceStage::RenderPlatformUi,
                phase_completed - phase_started);
            phase_started = phase_completed;
        }
        // No plugin draw while the first-launch notice is unanswered.
        if (!anomaly::HostUiPluginDrawSuppressed()) {
            state->plugins->Draw(ImGui::GetCurrentContext());
        }
        if (sampled) {
            const auto phase_completed = std::chrono::steady_clock::now();
            state->performance.Record(
                EmbeddedPerformanceStage::RenderPluginDraw,
                phase_completed - phase_started);
            phase_started = phase_completed;
        }
        if (input_frame_published) PublishEmbeddedUiCapture(*state);
        if (sampled) {
            state->performance.Record(
                EmbeddedPerformanceStage::RenderCapture,
                std::chrono::steady_clock::now() - phase_started);
        }
    }
    const auto finalize_started = sampled ? std::chrono::steady_clock::now()
                                          : std::chrono::steady_clock::time_point{};
    if (probing) {
        const ImVec2 origin = ImGui::GetMainViewport()->Pos;
        auto* marker = ImGui::GetForegroundDrawList();
        marker->AddRectFilled(
            ImVec2(origin.x + 2.0F, origin.y + 2.0F),
            ImVec2(origin.x + 30.0F, origin.y + 30.0F),
            IM_COL32(255, 0, 255, 255));
        marker->AddRectFilled(
            ImVec2(origin.x + 16.0F, origin.y + 2.0F),
            ImVec2(origin.x + 30.0F, origin.y + 30.0F),
            IM_COL32(0, 255, 255, 255));
    }
    ImGui::Render();
    // Window surfaces are inserted before the draw data is submitted, so they
    // land under each window's own content.
    anomaly::glass::PrepareDrawData(ImGui::GetDrawData());
    NotifyRenderThread(*state, capture_generation);
    if (sampled) {
        state->performance.Record(
            EmbeddedPerformanceStage::RenderFinalize,
            std::chrono::steady_clock::now() - finalize_started);
    }
    ui_timer.Stop();
}

}  // namespace

bool ReleaseGraphics(
    EmbeddedState& state, RendererLifecycle final_state, bool force_release) {
    state.renderer = final_state;
    if (!state.dx12.frame_aux.Release()) return false;
    if (state.imgui_context != nullptr &&
        ImGui::GetCurrentContext() != state.imgui_context) {
        // The renderer must never shut down a context owned by another
        // generation or host. Leave this generation retained for its render
        // owner to finish the handoff.
        return false;
    }
    if (!dx12::ResolvePendingSubmission(state)) return false;
    if (state.imgui_context != nullptr) UpdateMenuCursor(state, false);
    if (!dx12::DrainForShutdown(state)) return false;

    state.ui_services.Withdraw(EmbeddedUiServiceTable());
    if (state.platform_ui_initialized) {
        // Teardown may need to drain a lifecycle callback which itself takes
        // the plugin mutex. Do this before taking that mutex here.
        if (force_release) {
            // The bounded stop path must establish quarantine before the
            // ImGui context is destroyed. If another owner transition is in
            // progress, leave this generation intact for its completion.
            if (!QuarantinePlatformUi(std::chrono::milliseconds(100))) return false;
        } else if (!ShutdownPlatformUi()) {
            return false;
        }
        state.platform_ui_initialized = false;
    }
    if (state.plugins != nullptr && PlatformUiQuarantined(state.plugins)) {
        return false;
    }
    {
        std::unique_lock plugin_lock(*state.plugin_mutex, std::try_to_lock);
        if (!plugin_lock.owns_lock()) return false;
        if (state.plugin_ui_device_active) {
            if (state.plugins != nullptr) state.plugins->OnUiDeviceLost();
            state.plugin_ui_device_active = false;
        }
        if (state.plugins != nullptr) {
            state.plugins->SetUiResourceRenderBackend({});
            state.plugins->SetNteEscMenuHostAction({});
            state.plugins->SetUiService(nullptr);
            state.plugins->SetImGuiContext(nullptr);
        }
    }
    if (!RestoreEmbeddedInput(state)) return false;
    anomaly::glass::ShutdownRenderer();
    if (state.dx12.initialized) {
        state.dx12.shader_descriptors.ReleaseReserved();
        ImGui_ImplDX12_Shutdown();
        state.dx12.initialized = false;
    }
    if (state.dx11.initialized) {
        ImGui_ImplDX11_Shutdown();
        state.dx11.initialized = false;
    }
    state.dx12.shader_descriptors.Reset();
    if (state.win32_initialized) {
        ImGui_ImplWin32_Shutdown();
        state.win32_initialized = false;
    }
    if (state.imgui_context != nullptr) {
        ImGui::DestroyContext(state.imgui_context);
        state.imgui_context = nullptr;
    }
    dx12::ReleaseDevice(state.dx12);
    Release(state.dx11.context);
    Release(state.dx11.device);
    state.render_api = EmbeddedRenderApi::None;
    dx12::ReleaseSwapChain(state);
    Release(state.source_swap_chain);
    state.window = nullptr;
    state.render_target_format = DXGI_FORMAT_UNKNOWN;
    state.selected_area = 0;
    return true;
}

void RenderEmbedded(IDXGISwapChain* swap_chain, UINT flags,
                    ID3D12CommandQueue* submission, std::uintptr_t presented_buffer) {
    auto* state = g_state.load(std::memory_order_acquire);
    if (state == nullptr || (flags & DXGI_PRESENT_TEST) != 0) return;
    if (!submission) state->present_calls.fetch_add(1, std::memory_order_relaxed);
    const bool sampled = state->performance.SampleRender();
    PerformanceTimer total_timer(
        state->performance, EmbeddedPerformanceStage::RenderTotal, sampled);
    {
        const auto lock_started = sampled ? std::chrono::steady_clock::now()
                                          : std::chrono::steady_clock::time_point{};
        std::unique_lock render_lock(state->render_mutex, std::defer_lock);
        std::optional<UINT> submission_present;
        if (submission) {
            submission_present = dx12::TryLockSubmission(*state, render_lock, presented_buffer);
            if (!submission_present) return;
            swap_chain = state->source_swap_chain;
        } else {
            render_lock.lock();
        }
        if (sampled) {
            state->performance.Record(
                EmbeddedPerformanceStage::RenderLockWait,
                std::chrono::steady_clock::now() - lock_started);
        }
        PerformanceTimer setup_timer(
            state->performance, EmbeddedPerformanceStage::RenderSetup, sampled);
        const RendererLifecycle lifecycle = state->renderer.load();
        if (lifecycle == RendererLifecycle::ResizePending ||
            lifecycle == RendererLifecycle::Stopping || lifecycle == RendererLifecycle::Stopped) return;
        // Present and Present1 can arrive through different forwarding
        // interfaces of the same chain. Retain the selected buffer provider.
        if (HasRenderer(lifecycle) && !SameComObject(state->source_swap_chain, swap_chain)) {
            if (!PreferSwapChain(*state, swap_chain)) return;
            // A failed release means the previous UI/device generation is still
            // owned by an in-flight callback. Do not initialize a second
            // generation against the same PluginManager or ImGui context.
            if (!ReleaseGraphics(*state, RendererLifecycle::Cold)) return;
        }
        dx11::RenderTarget target11;
        if (!HasRenderer(state->renderer.load()) &&
            !InitializeGraphics(*state, swap_chain, target11)) return;
        swap_chain = state->source_swap_chain;
        if (!submission) {
            state->selected_presents.fetch_add(1, std::memory_order_relaxed);
        }

        const bool immediate_mode = state->render_api == EmbeddedRenderApi::D3D11;
        dx12::Frame frame12;
        if (immediate_mode) {
            // Unlike a D3D12 descriptor, the view itself keeps buffer zero alive.
            if (!target11 && !dx11::AcquireTarget(swap_chain, state->dx11.device, target11)) {
                static_cast<void>(ReleaseGraphics(*state, RendererLifecycle::DeviceLost));
                return;
            }
            setup_timer.Stop();
        } else if (!dx12::BeginFrame(*state, swap_chain, submission, presented_buffer,
                       frame12, setup_timer, sampled)) {
            return;
        }

        DrawUiFrame(state, frame12.capture_generation, frame12.probing, sampled);
        if (immediate_mode) {
            PerformanceTimer command_timer(
                state->performance, EmbeddedPerformanceStage::RenderCommands, sampled);
            dx11::Submit(state->dx11.context, target11);
        } else if (!dx12::Submit(*state, frame12, submission_present, sampled)) {
            return;
        }
        state->last_ui_vertices.store(ImGui::GetDrawData()->TotalVtxCount, std::memory_order_relaxed);
        state->submitted_frames.fetch_add(1, std::memory_order_relaxed);
    }
    // Lifecycle mutations are submitted only after the render mutex and the
    // plugin draw lock have been released, so a slow reload cannot block
    // Resize/Present teardown.
    FlushPlatformUiActions();
}

bool BeforeResize(
    IDXGISwapChain* swap_chain,
    UINT present_queue_count,
    IUnknown* const* present_queues,
    bool validate_present_queues) {
    auto* state = g_state.load(std::memory_order_acquire);
    if (state == nullptr) return false;
    std::scoped_lock lock(state->render_mutex);
    // An overlay may forward ResizeBuffers1 on another interface of the
    // same chain. Preserve its queue handoff even when the pointers differ.
    const auto lifecycle = state->renderer.load();
    if (!HasRenderer(lifecycle) || !SameComObject(state->source_swap_chain, swap_chain)) return false;
    dx12::SelectPendingResizeQueue(
        *state, present_queue_count, present_queues, validate_present_queues);
    state->renderer_before_resize = lifecycle;
    state->renderer = RendererLifecycle::ResizePending;
    // Keep the old auxiliary channel usable if the main fence times out
    // and DXGI refuses the resize because another overlay still holds a view.
    if (!dx12::DrainFramesForResize(*state) || !state->dx12.frame_aux.Release(100)) {
        dx12::ClearPendingResizeQueue(*state);
        state->renderer = lifecycle;
        return false;
    }
    return true;
}

bool AfterResize(bool affected, HRESULT result) {
    if (!affected) return false;
    auto* state = g_state.load(std::memory_order_acquire);
    if (state == nullptr) return false;
    std::scoped_lock lock(state->render_mutex);
    if (state->render_api == EmbeddedRenderApi::D3D12) {
        dx12::CompleteResize(*state, result);
    }
    dx12::ClearPendingResizeQueue(*state);
    if (SUCCEEDED(result)) UpdateOutputArea(*state);
    // Keep a successful Resize gated until the bridge has published its
    // callback. That establishes the coordinator's Resize epoch before a
    // post-Resize Present is allowed to complete the next pixel probe.
    if (FAILED(result)) state->renderer = state->renderer_before_resize;
    return SUCCEEDED(result);
}

void FinishResizeEvidenceHandoff(bool successful) noexcept {
    if (!successful) return;
    auto* state = g_state.load(std::memory_order_acquire);
    if (state == nullptr) return;
    try {
        std::scoped_lock lock(state->render_mutex);
        if (state->renderer.load() != RendererLifecycle::ResizePending) return;
        // A successful Resize starts a new pixel-evidence epoch. The next
        // Present must perform another before/after overlay readback even
        // when this capture generation had already reported pixels.
        RearmSmokeProbeAfterResize(state->dx12.pixel_probe.policy);
        // A suspended renderer can return input to the UI only once the
        // render owner has actually confirmed the replacement queue.
        state->renderer = state->renderer_before_resize;
    } catch (...) {
        state->renderer = RendererLifecycle::DeviceLost;
    }
}

void HandlePresentResult(IDXGISwapChain* swap_chain, HRESULT result) {
    if (result != DXGI_ERROR_DEVICE_REMOVED && result != DXGI_ERROR_DEVICE_RESET) return;
    auto* state = g_state.load(std::memory_order_acquire);
    if (state == nullptr) return;
    std::scoped_lock lock(state->render_mutex);
    if (SameComObject(state->source_swap_chain, swap_chain)) {
        static_cast<void>(ReleaseGraphics(*state, RendererLifecycle::DeviceLost));
    }
}

}  // namespace ue5mem::embedded
