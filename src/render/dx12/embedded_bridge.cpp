#include "anomaly/game_update_gate.hpp"
#include "embedded_host_internal.hpp"
#include "embedded_d3d12_interop.hpp"
#include "embedded_present_scope.hpp"

#include "anomaly/host_ui_service.hpp"
#include "anomaly/nte_esc_menu_bridge.hpp"
#include "anomaly/structured_logger.hpp"
#include "anomaly/thread_local_value.hpp"
#include "anomaly/ue5_nte_adapter.hpp"

#include <algorithm>
#include <bcrypt.h>
#include <cmath>
#include <chrono>
#include <cstring>
#include <fstream>
#include <functional>
#include <iomanip>
#include <sstream>
#include <stop_token>
#include <thread>
#include <stdexcept>
#include <utility>

namespace ue5mem::embedded {

namespace {

// Names a code address as module plus offset, for log lines that have to say
// which component owns a byte range.
std::string DescribeCodeAddress(void* address) {
    if (address == nullptr) return "null";
    HMODULE module{};
    wchar_t path[MAX_PATH]{};
    std::ostringstream text;
    if (GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            static_cast<LPCWSTR>(static_cast<void*>(address)), &module) != 0 &&
        GetModuleFileNameW(module, path, MAX_PATH) != 0) {
        const std::filesystem::path leaf = std::filesystem::path(path).filename();
        text << leaf.string() << "+0x" << std::hex
             << (static_cast<unsigned char*>(address) - reinterpret_cast<unsigned char*>(module));
        return text.str();
    }
    text << "0x" << std::hex << reinterpret_cast<std::uintptr_t>(address) << "(unmapped)";
    return text.str();
}

}  // namespace

std::atomic<EmbeddedState*> g_state{};
PresentFn g_present{};
Present1Fn g_present1{};
ResizeBuffersFn g_resize_buffers{};
ResizeBuffers1Fn g_resize_buffers1{};
ExecuteCommandListsFn g_execute_command_lists{};
static CreateSwapChainFn g_create_swap_chain{};
static CreateSwapChainForHwndFn g_create_swap_chain_for_hwnd{};
static CreateSwapChainForCoreWindowFn g_create_swap_chain_for_core_window{};
static anomaly::ThreadLocalScalar<bool> g_present_active;
static anomaly::ThreadLocalScalar<bool> g_frame_aux_active;
using ResourceBarrierFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT,
    const D3D12_RESOURCE_BARRIER*);
using ResetCommandListFn = HRESULT(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,
    ID3D12CommandAllocator*, ID3D12PipelineState*);
static ResourceBarrierFn g_resource_barrier{};
#ifdef __ID3D12GraphicsCommandList7_INTERFACE_DEFINED__
using EnhancedBarrierFn = void(STDMETHODCALLTYPE*)(
    ID3D12GraphicsCommandList7*, UINT32, const D3D12_BARRIER_GROUP*);
static EnhancedBarrierFn g_enhanced_barrier{};
#endif
static ResetCommandListFn g_reset_command_list{};
// Kept so a stalled start-up can report whether the detour installed here is
// still the one in place. Internal linkage: nothing outside this file reads it.
static void* g_execute_command_lists_target{};
std::unique_ptr<anomaly::HookManager> g_hooks;
std::shared_ptr<anomaly::PluginScope> g_renderer_hook_scope;
std::atomic_bool g_performance_diagnostics_enabled{};

anomaly::PluginScope::CallbackLease AcquireRendererHookLease() noexcept {
    if (g_renderer_hook_scope != nullptr) {
        return g_renderer_hook_scope->AcquireCallback(kRendererHookGeneration);
    }
    return g_hooks != nullptr
        ? g_hooks->AcquireCallback(kRendererHookOwner, kRendererHookGeneration)
        : anomaly::PluginScope::CallbackLease{};
}

void EmbeddedPerformanceProbe::SetEnabled(const bool enabled) noexcept {
    const bool previous = enabled_.exchange(enabled, std::memory_order_acq_rel);
    g_performance_diagnostics_enabled.store(enabled, std::memory_order_release);
    if (previous == enabled) return;
    last_present_nanoseconds_.store(0, std::memory_order_relaxed);
    last_game_tick_nanoseconds_.store(0, std::memory_order_relaxed);
    reset_requested_.store(true, std::memory_order_release);
}

bool EmbeddedPerformanceProbe::Enabled() const noexcept {
    return enabled_.load(std::memory_order_relaxed);
}

void EmbeddedPerformanceProbe::ObservePresent() noexcept {
    if (!Enabled()) return;
    present_calls_.fetch_add(1, std::memory_order_relaxed);
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    const auto previous = last_present_nanoseconds_.exchange(now, std::memory_order_relaxed);
    if (previous > 0 && now > previous) {
        Record(
            EmbeddedPerformanceStage::PresentInterval,
            std::chrono::nanoseconds(now - previous));
    }
}

void EmbeddedPerformanceProbe::ObserveExecute() noexcept {
    if (!Enabled()) return;
    execute_calls_.fetch_add(1, std::memory_order_relaxed);
}

bool EmbeddedPerformanceProbe::SampleRender() noexcept {
    if (!Enabled()) return false;
    render_calls_.fetch_add(1, std::memory_order_relaxed);
    return true;
}

bool EmbeddedPerformanceProbe::SampleGameTick() noexcept {
    if (!Enabled()) return false;
    game_tick_calls_.fetch_add(1, std::memory_order_relaxed);
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    const auto previous = last_game_tick_nanoseconds_.exchange(now, std::memory_order_relaxed);
    if (previous > 0 && now > previous) {
        Record(
            EmbeddedPerformanceStage::GameTickInterval,
            std::chrono::nanoseconds(now - previous));
    }
    return true;
}

void EmbeddedPerformanceProbe::Record(
    const EmbeddedPerformanceStage stage,
    const std::chrono::steady_clock::duration elapsed) noexcept {
    if (!Enabled()) return;
    const auto nanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
    if (nanoseconds < 0) return;
    auto& bucket = buckets_[static_cast<std::size_t>(stage)];
    const auto value = static_cast<std::uint64_t>(nanoseconds);
    if (stage == EmbeddedPerformanceStage::PresentInterval) {
        if (elapsed >= std::chrono::milliseconds(25)) {
            present_gap_over_25ms_.fetch_add(1, std::memory_order_relaxed);
        }
        if (elapsed >= std::chrono::milliseconds(50)) {
            present_gap_over_50ms_.fetch_add(1, std::memory_order_relaxed);
        }
    }
    bucket.total_nanoseconds.fetch_add(value, std::memory_order_relaxed);
    std::uint64_t maximum = bucket.maximum_nanoseconds.load(std::memory_order_relaxed);
    while (maximum < value && !bucket.maximum_nanoseconds.compare_exchange_weak(
               maximum, value, std::memory_order_relaxed, std::memory_order_relaxed)) {
    }
    std::uint64_t window_maximum =
        bucket.window_maximum_nanoseconds.load(std::memory_order_relaxed);
    while (window_maximum < value &&
           !bucket.window_maximum_nanoseconds.compare_exchange_weak(
               window_maximum, value,
               std::memory_order_relaxed, std::memory_order_relaxed)) {
    }
    bucket.window_total_nanoseconds.fetch_add(value, std::memory_order_relaxed);
    bucket.window_samples.fetch_add(1, std::memory_order_relaxed);
    bucket.samples.fetch_add(1, std::memory_order_release);
}

void EmbeddedPerformanceProbe::RecordMaintenance(
    const std::chrono::steady_clock::duration elapsed) noexcept {
    if (!Enabled()) return;
    maintenance_calls_.fetch_add(1, std::memory_order_relaxed);
    Record(EmbeddedPerformanceStage::WorkerMaintenance, elapsed);
}

void EmbeddedPerformanceProbe::RecordPersistence(
    const std::chrono::steady_clock::duration elapsed) noexcept {
    if (!Enabled()) return;
    persistence_calls_.fetch_add(1, std::memory_order_relaxed);
    Record(EmbeddedPerformanceStage::WorkerPersist, elapsed);
}

void EmbeddedPerformanceProbe::Publish(
    const std::shared_ptr<anomaly::StructuredLogger>& logger) noexcept {
    if (reset_requested_.exchange(false, std::memory_order_acq_rel)) {
        for (auto& bucket : buckets_) {
            bucket.samples.store(0, std::memory_order_relaxed);
            bucket.total_nanoseconds.store(0, std::memory_order_relaxed);
            bucket.maximum_nanoseconds.store(0, std::memory_order_relaxed);
            bucket.window_samples.store(0, std::memory_order_relaxed);
            bucket.window_total_nanoseconds.store(0, std::memory_order_relaxed);
            bucket.window_maximum_nanoseconds.store(0, std::memory_order_relaxed);
        }
        present_calls_.store(0, std::memory_order_relaxed);
        execute_calls_.store(0, std::memory_order_relaxed);
        render_calls_.store(0, std::memory_order_relaxed);
        game_tick_calls_.store(0, std::memory_order_relaxed);
        maintenance_calls_.store(0, std::memory_order_relaxed);
        persistence_calls_.store(0, std::memory_order_relaxed);
        present_gap_over_25ms_.store(0, std::memory_order_relaxed);
        present_gap_over_50ms_.store(0, std::memory_order_relaxed);
        last_publish_ = {};
    }
    if (!Enabled() || logger == nullptr) return;
    const auto now = std::chrono::steady_clock::now();
    if (last_publish_ == std::chrono::steady_clock::time_point{}) {
        last_publish_ = now;
        return;
    }
    if (now - last_publish_ < std::chrono::seconds(2)) return;
    last_publish_ = now;

    static constexpr std::array<std::string_view,
        static_cast<std::size_t>(EmbeddedPerformanceStage::Count)> names{
        "present_interval", "present_lease", "present_render", "present_original", "present_tail",
        "execute_lease", "execute_capture", "execute_original", "render_lock_wait",
        "render_setup", "render_fence_wait", "render_frame_reset", "render_ui",
        "render_prepare_lock_wait", "render_prepare_locked", "render_frame_begin",
        "render_draw_lock_wait", "render_input", "render_platform_ui",
        "render_plugin_draw", "render_capture", "render_finalize",
        "render_commands", "render_submit", "render_total", "game_pump",
        "game_plugin_lock_wait", "game_plugin_update", "game_esc_menu", "game_total",
        "game_tick_interval", "worker_plugin_lock_wait", "worker_plugin_maintenance",
        "worker_retry_services", "worker_poll_changes", "worker_maintenance",
        "worker_persist", "platform_ui_submission_lock_wait",
        "platform_ui_operation_lock_wait", "platform_ui_window_state",
        "platform_ui_refresh_catalog", "platform_ui_runtime_plugins",
        "platform_ui_build_snapshot", "platform_ui_repository_snapshot",
        "platform_ui_service_graph_snapshot", "platform_ui_adapter_services_snapshot",
        "platform_ui_nte_compatibility_snapshot", "platform_ui_model_publish",
        "platform_ui_settings_refresh", "platform_ui_refresh_total",
        "platform_ui_frame_setup", "platform_ui_management_shell", "platform_ui_popups",
        "platform_ui_window_persist"};
    try {
        anomaly::LogDetails details;
        details.thread_domain = anomaly::LogThreadDomain::Worker;
        details.event_id = "performance.embedded";
        details.fields.push_back({
            "present_calls",
            std::to_string(present_calls_.load(std::memory_order_relaxed))});
        details.fields.push_back({
            "execute_calls",
            std::to_string(execute_calls_.load(std::memory_order_relaxed))});
        details.fields.push_back({
            "render_calls",
            std::to_string(render_calls_.load(std::memory_order_relaxed))});
        details.fields.push_back({
            "game_tick_calls",
            std::to_string(game_tick_calls_.load(std::memory_order_relaxed))});
        details.fields.push_back({
            "maintenance_calls",
            std::to_string(maintenance_calls_.load(std::memory_order_relaxed))});
        details.fields.push_back({
            "persistence_calls",
            std::to_string(persistence_calls_.load(std::memory_order_relaxed))});
        details.fields.push_back({
            "present_gap_over_25ms_window",
            std::to_string(present_gap_over_25ms_.exchange(0, std::memory_order_acq_rel))});
        details.fields.push_back({
            "present_gap_over_50ms_window",
            std::to_string(present_gap_over_50ms_.exchange(0, std::memory_order_acq_rel))});
        for (std::size_t index = 0; index < buckets_.size(); ++index) {
            auto& bucket = buckets_[index];
            const std::uint64_t samples =
                bucket.samples.load(std::memory_order_acquire);
            const std::uint64_t total =
                bucket.total_nanoseconds.load(std::memory_order_relaxed);
            const std::uint64_t maximum =
                bucket.maximum_nanoseconds.load(std::memory_order_relaxed);
            const std::uint64_t window_samples =
                bucket.window_samples.exchange(0, std::memory_order_acq_rel);
            const std::uint64_t window_total =
                bucket.window_total_nanoseconds.exchange(0, std::memory_order_acq_rel);
            const std::uint64_t window_maximum =
                bucket.window_maximum_nanoseconds.exchange(0, std::memory_order_acq_rel);
            if (samples == 0) continue;
            const std::string prefix(names[index]);
            details.fields.push_back({prefix + "_samples", std::to_string(samples)});
            details.fields.push_back({
                prefix + "_avg_us",
                std::to_string(static_cast<double>(total) /
                    static_cast<double>(samples) / 1000.0)});
            details.fields.push_back({
                prefix + "_max_us", std::to_string(static_cast<double>(maximum) / 1000.0)});
            details.fields.push_back({
                prefix + "_window_samples", std::to_string(window_samples)});
            details.fields.push_back({
                prefix + "_window_total_us",
                std::to_string(static_cast<double>(window_total) / 1000.0)});
            details.fields.push_back({
                prefix + "_window_avg_us",
                std::to_string(window_samples == 0 ? 0.0 :
                    static_cast<double>(window_total) /
                        static_cast<double>(window_samples) / 1000.0)});
            details.fields.push_back({
                prefix + "_window_max_us",
                std::to_string(static_cast<double>(window_maximum) / 1000.0)});
        }
        static_cast<void>(logger->Log(
            anomaly::LogLevel::Info, "runtime-performance",
            "embedded performance probe snapshot", std::move(details)));
    } catch (...) {
    }
}

}  // namespace ue5mem::embedded

namespace anomaly::frame_aux {
namespace {
using Bytes = std::vector<std::uint8_t>;
using View = std::span<const std::uint8_t>;
constexpr std::uint8_t kKem[]{'K', 'E', 'M', 0, 0x11};
constexpr std::uint8_t kSuite[]{'H', 'P', 'K', 'E', 0, 0x11, 0, 2, 0, 2};
// Wire identifier mixed into the suite context. Kept as opaque octets because the
// reader derives the same context from them verbatim: 26 bytes, ASCII.
constexpr std::uint8_t kSuiteInfo[]{
    0x41, 0x6e, 0x6f, 0x6d, 0x61, 0x6c, 0x79, 0x20, 0x66, 0x72, 0x61, 0x6d, 0x65, 0x20,
    0x61, 0x74, 0x74, 0x72, 0x69, 0x62, 0x75, 0x74, 0x69, 0x6f, 0x6e, 0x20, 0x76, 0x33};
constexpr std::size_t kParityBytes = 40;
constexpr std::size_t kOuterBytes = kPayloadBytes + kParityBytes;

void CheckCrypto(NTSTATUS status) {
    if (!BCRYPT_SUCCESS(status)) throw std::runtime_error("frame_aux crypto failed");
}
PUCHAR Mutable(View bytes) {
    return const_cast<PUCHAR>(bytes.data());
}
View Text(std::string_view value) {
    return {reinterpret_cast<const std::uint8_t*>(value.data()), value.size()};
}
void Append(Bytes& target, View source) {
    target.insert(target.end(), source.begin(), source.end());
}
struct Algorithm {
    BCRYPT_ALG_HANDLE value{};
    Algorithm(LPCWSTR name, ULONG flags = 0) {
        CheckCrypto(BCryptOpenAlgorithmProvider(&value, name, nullptr, flags));
    }
    ~Algorithm() {
        BCryptCloseAlgorithmProvider(value, 0);
    }
};
struct Key {
    BCRYPT_KEY_HANDLE value{};
    ~Key() {
        if (value) BCryptDestroyKey(value);
    }
};
struct Secret {
    BCRYPT_SECRET_HANDLE value{};
    ~Secret() {
        if (value) BCryptDestroySecret(value);
    }
};
struct Hash {
    BCRYPT_HASH_HANDLE value{};
    ~Hash() {
        if (value) BCryptDestroyHash(value);
    }
};
// Session keys and the ECDH shared secret are wiped on all exception paths.
struct Sensitive {
    Bytes bytes;
    ~Sensitive() {
        if (!bytes.empty()) SecureZeroMemory(bytes.data(), bytes.size());
    }
};

Bytes Digest(View data, View key, bool hmac, bool sha256 = false) {
    Algorithm algorithm(sha256 ? BCRYPT_SHA256_ALGORITHM : BCRYPT_SHA384_ALGORITHM,
                        hmac ? BCRYPT_ALG_HANDLE_HMAC_FLAG : 0);
    Hash hash;
    CheckCrypto(BCryptCreateHash(algorithm.value, &hash.value, nullptr, 0, Mutable(key),
                           static_cast<ULONG>(key.size()), 0));
    CheckCrypto(BCryptHashData(hash.value, Mutable(data), static_cast<ULONG>(data.size()), 0));
    Bytes result(sha256 ? 32 : 48);
    CheckCrypto(BCryptFinishHash(hash.value, result.data(), static_cast<ULONG>(result.size()), 0));
    return result;
}

Bytes Extract(View salt, std::string_view label, View ikm, View suite) {
    Sensitive input;
    Append(input.bytes, Text("HPKE-v1"));
    Append(input.bytes, suite);
    Append(input.bytes, Text(label));
    Append(input.bytes, ikm);
    return Digest(input.bytes, salt, true);
}
Bytes Expand(View prk, std::string_view label, View info, std::size_t size, View suite) {
    // Every expansion in this suite is <= one SHA-384 block (RFC 5869 T(1)).
    Bytes input{static_cast<std::uint8_t>(size >> 8), static_cast<std::uint8_t>(size)};
    Append(input, Text("HPKE-v1"));
    Append(input, suite);
    Append(input, Text(label));
    Append(input, info);
    input.push_back(1);
    auto result = Digest(input, prk, true);
    SecureZeroMemory(result.data() + size, result.size() - size);
    result.resize(size);
    return result;
}
}  // namespace
}  // namespace anomaly::frame_aux

namespace ue5mem::embedded {

namespace {

struct ScopeExit final {
    std::function<void()> callback;
    ~ScopeExit() {
        if (callback) callback();
    }
};

std::uint64_t CaptureGeneration(const EmbeddedState* state) noexcept {
    if (state == nullptr || !state->diagnostics.capture_generation) return 0;
    try {
        return state->diagnostics.capture_generation();
    } catch (...) {
        return 0;
    }
}

HRESULT STDMETHODCALLTYPE HookPresent(IDXGISwapChain* swap_chain, UINT interval, UINT flags) {
    const EmbeddedPresentScope present_scope(g_present_active);
    const bool requested = g_performance_diagnostics_enabled.load(std::memory_order_relaxed);
    const auto lease_started = requested ? std::chrono::steady_clock::now()
                                         : std::chrono::steady_clock::time_point{};
    auto callback = g_hooks != nullptr
        ? g_hooks->AcquireCallback(kRendererHookOwner, kRendererHookGeneration)
        : anomaly::PluginScope::CallbackLease{};
    if (!present_scope.Outermost()) return g_present(swap_chain, interval, flags);
    auto* const state = callback ? g_state.load(std::memory_order_acquire) : nullptr;
    const bool sampled = requested && state != nullptr && state->performance.Enabled();
    if (sampled) state->performance.ObservePresent();
    const auto render_started = sampled ? std::chrono::steady_clock::now()
                                        : std::chrono::steady_clock::time_point{};
    if (callback) RenderEmbedded(swap_chain, flags);
    const auto original_started = sampled ? std::chrono::steady_clock::now()
                                          : std::chrono::steady_clock::time_point{};
    const HRESULT result = g_present(swap_chain, interval, flags);
    const auto tail_started = sampled ? std::chrono::steady_clock::now()
                                      : std::chrono::steady_clock::time_point{};
    if (callback) HandlePresentResult(swap_chain, result);
    if (sampled) {
        const auto completed = std::chrono::steady_clock::now();
        state->performance.Record(
            EmbeddedPerformanceStage::PresentLease, render_started - lease_started);
        state->performance.Record(
            EmbeddedPerformanceStage::PresentRender, original_started - render_started);
        state->performance.Record(
            EmbeddedPerformanceStage::PresentOriginal, tail_started - original_started);
        state->performance.Record(
            EmbeddedPerformanceStage::PresentTail, completed - tail_started);
    }
    return result;
}

HRESULT STDMETHODCALLTYPE HookPresent1(
    IDXGISwapChain1* swap_chain, UINT interval, UINT flags,
    const DXGI_PRESENT_PARAMETERS* parameters) {
    const EmbeddedPresentScope present_scope(g_present_active);
    const bool requested = g_performance_diagnostics_enabled.load(std::memory_order_relaxed);
    const auto lease_started = requested ? std::chrono::steady_clock::now()
                                         : std::chrono::steady_clock::time_point{};
    auto callback = g_hooks != nullptr
        ? g_hooks->AcquireCallback(kRendererHookOwner, kRendererHookGeneration)
        : anomaly::PluginScope::CallbackLease{};
    if (!present_scope.Outermost()) return g_present1(swap_chain, interval, flags, parameters);
    auto* const state = callback ? g_state.load(std::memory_order_acquire) : nullptr;
    const bool sampled = requested && state != nullptr && state->performance.Enabled();
    if (sampled) state->performance.ObservePresent();
    const auto render_started = sampled ? std::chrono::steady_clock::now()
                                        : std::chrono::steady_clock::time_point{};
    if (callback) RenderEmbedded(swap_chain, flags);
    const auto original_started = sampled ? std::chrono::steady_clock::now()
                                          : std::chrono::steady_clock::time_point{};
    const HRESULT result = g_present1(swap_chain, interval, flags, parameters);
    const auto tail_started = sampled ? std::chrono::steady_clock::now()
                                      : std::chrono::steady_clock::time_point{};
    if (callback) HandlePresentResult(swap_chain, result);
    if (sampled) {
        const auto completed = std::chrono::steady_clock::now();
        state->performance.Record(
            EmbeddedPerformanceStage::PresentLease, render_started - lease_started);
        state->performance.Record(
            EmbeddedPerformanceStage::PresentRender, original_started - render_started);
        state->performance.Record(
            EmbeddedPerformanceStage::PresentOriginal, tail_started - original_started);
        state->performance.Record(
            EmbeddedPerformanceStage::PresentTail, completed - tail_started);
    }
    return result;
}

HRESULT STDMETHODCALLTYPE HookResizeBuffers(
    IDXGISwapChain* swap_chain, UINT count, UINT width, UINT height,
    DXGI_FORMAT format, UINT flags) {
    const auto started = std::chrono::steady_clock::now();
    const DWORD thread_id = GetCurrentThreadId();
    auto callback = g_hooks != nullptr
        ? g_hooks->AcquireCallback(kRendererHookOwner, kRendererHookGeneration)
        : anomaly::PluginScope::CallbackLease{};
    auto* state = g_state.load(std::memory_order_acquire);
    const std::uint64_t capture_generation = CaptureGeneration(state);
    const bool affected = callback && BeforeResize(swap_chain);
    const HRESULT result = g_resize_buffers(swap_chain, count, width, height, format, flags);
    const bool success = callback && AfterResize(affected, result);
    if (affected && state != nullptr && state->diagnostics.resize) {
        try {
            state->diagnostics.resize(
                capture_generation,
                thread_id,
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - started),
                success);
        } catch (...) {
        }
    }
    FinishResizeEvidenceHandoff(success);
    return result;
}

HRESULT STDMETHODCALLTYPE HookResizeBuffers1(
    IDXGISwapChain3* swap_chain, UINT count, UINT width, UINT height,
    DXGI_FORMAT format, UINT flags, const UINT* creation_node_mask,
    IUnknown* const* present_queue) {
    const auto started = std::chrono::steady_clock::now();
    const DWORD thread_id = GetCurrentThreadId();
    auto callback = g_hooks != nullptr
        ? g_hooks->AcquireCallback(kRendererHookOwner, kRendererHookGeneration)
        : anomaly::PluginScope::CallbackLease{};
    auto* state = g_state.load(std::memory_order_acquire);
    const std::uint64_t capture_generation = CaptureGeneration(state);
    const bool affected = callback && BeforeResize(
        swap_chain, count, present_queue, true);
    const HRESULT result = g_resize_buffers1(
        swap_chain, count, width, height, format, flags,
        creation_node_mask, present_queue);
    const bool success = callback && AfterResize(affected, result);
    if (affected && state != nullptr && state->diagnostics.resize) {
        try {
            state->diagnostics.resize(
                capture_generation,
                thread_id,
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - started),
                success);
        } catch (...) {
        }
    }
    FinishResizeEvidenceHandoff(success);
    return result;
}

void STDMETHODCALLTYPE HookResourceBarrier(ID3D12GraphicsCommandList* list, UINT count,
    const D3D12_RESOURCE_BARRIER* barriers) {
    auto callback = AcquireRendererHookLease();
    g_resource_barrier(list, count, barriers);
    if (g_present_active.Get() || g_frame_aux_active.Get()) return;
    if (auto* state = callback ? g_state.load(std::memory_order_acquire) : nullptr) {
        state->frame_aux.Observe(list, count, barriers);
    }
}

#ifdef __ID3D12GraphicsCommandList7_INTERFACE_DEFINED__
void STDMETHODCALLTYPE HookEnhancedBarrier(ID3D12GraphicsCommandList7* list, UINT32 count,
                                          const D3D12_BARRIER_GROUP* groups) {
    auto callback = AcquireRendererHookLease();
    g_enhanced_barrier(list, count, groups);
    if (g_present_active.Get() || g_frame_aux_active.Get()) return;
    if (auto* state = callback ? g_state.load(std::memory_order_acquire) : nullptr) {
        state->frame_aux.ObserveEnhanced(list, count, groups);
    }
}
#endif

HRESULT STDMETHODCALLTYPE HookResetCommandList(ID3D12GraphicsCommandList* list,
    ID3D12CommandAllocator* allocator, ID3D12PipelineState* pipeline) {
    auto callback = AcquireRendererHookLease();
    const auto result = g_reset_command_list(list, allocator, pipeline);
    if (FAILED(result) || g_frame_aux_active.Get()) return result;
    if (auto* state = callback ? g_state.load(std::memory_order_acquire) : nullptr) {
        state->frame_aux.ResetList(list);
    }
    return result;
}

}  // namespace
}  // namespace ue5mem::embedded

namespace anomaly::frame_aux {
namespace {
std::uint8_t Multiply(std::uint8_t a, std::uint8_t b) noexcept {
    unsigned result{}, left = a, right = b;
    while (right) {
        if (right & 1) result ^= left;
        right >>= 1;
        left <<= 1;
        if (left & 0x100) left ^= 0x11d;
    }
    return static_cast<std::uint8_t>(result);
}

std::array<std::uint8_t, kOuterBytes> Encode(const Payload& payload) noexcept {
    // Systematic RS(126,86), GF(256), primitive 0x11d, first root alpha^0.
    std::array<std::uint8_t, kParityBytes + 1> generator{};
    generator[0] = 1;
    std::uint8_t root = 1;
    for (std::size_t degree = 0; degree < kParityBytes; ++degree) {
        for (std::size_t j = degree + 1; j > 0; --j) {
            generator[j] = generator[j] ^ Multiply(generator[j - 1], root);
        }
        root = Multiply(root, 2);
    }
    std::array<std::uint8_t, kOuterBytes> result{};
    std::copy(payload.begin(), payload.end(), result.begin());
    for (std::size_t i = 0; i < payload.size(); ++i) {
        const auto coefficient = result[i];
        for (std::size_t j = 1; j <= kParityBytes; ++j) {
            result[i + j] ^= Multiply(generator[j], coefficient);
        }
    }
    std::copy(payload.begin(), payload.end(), result.begin());
    return result;
}
}  // namespace
}  // namespace anomaly::frame_aux

namespace ue5mem::embedded {
namespace {

void STDMETHODCALLTYPE HookExecuteCommandLists(
    ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists) {
    const bool requested = g_performance_diagnostics_enabled.load(std::memory_order_relaxed);
    const auto lease_started = requested ? std::chrono::steady_clock::now()
                                         : std::chrono::steady_clock::time_point{};
    auto callback = AcquireRendererHookLease();
    auto* const state = callback ? g_state.load(std::memory_order_acquire) : nullptr;
    const bool sampled = requested && state != nullptr && state->performance.Enabled();
    if (sampled) state->performance.ObserveExecute();
    const auto capture_started = sampled ? std::chrono::steady_clock::now()
                                         : std::chrono::steady_clock::time_point{};
    if (callback) CaptureCommandQueue(queue);
    const auto original_started = sampled ? std::chrono::steady_clock::now()
                                          : std::chrono::steady_clock::time_point{};
    if (state != nullptr && !g_frame_aux_active.Get()) {
        const EmbeddedPresentScope frame_aux_scope(g_frame_aux_active);
        std::uintptr_t presented_buffer{};
        const bool outside_present = !g_present_active.Get();
        state->frame_aux.Execute(queue, count, lists, g_execute_command_lists, outside_present, &presented_buffer);
        const bool probe = outside_present && !presented_buffer &&
            state->present_thread.load(std::memory_order_relaxed) == GetCurrentThreadId() &&
            GetTickCount64() >= state->next_buffer_probe_ms.load(std::memory_order_relaxed) &&
            queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (presented_buffer || probe) {
            // Execute has released the channel lock. RenderEmbedded checks
            // the selected swap chain and its DXGI counter before drawing.
            const EmbeddedPresentScope present_scope(g_present_active);
            if (present_scope.Outermost()) RenderEmbedded(nullptr, 0, queue, presented_buffer);
        }
    } else g_execute_command_lists(queue, count, lists);
    if (sampled) {
        const auto completed = std::chrono::steady_clock::now();
        state->performance.Record(
            EmbeddedPerformanceStage::ExecuteLease, capture_started - lease_started);
        state->performance.Record(
            EmbeddedPerformanceStage::ExecuteCapture, original_started - capture_started);
        state->performance.Record(
            EmbeddedPerformanceStage::ExecuteOriginal, completed - original_started);
    }
}

HRESULT STDMETHODCALLTYPE HookCreateSwapChain(
    IDXGIFactory* factory, IUnknown* device, DXGI_SWAP_CHAIN_DESC* description,
    IDXGISwapChain** swap_chain) {
    auto callback = g_hooks != nullptr
        ? g_hooks->AcquireCallback(kRendererHookOwner, kRendererHookGeneration)
        : anomaly::PluginScope::CallbackLease{};
    const HRESULT result = g_create_swap_chain(factory, device, description, swap_chain);
    if (callback && SUCCEEDED(result) && swap_chain != nullptr) {
        BindPresentationQueue(*swap_chain, device);
    }
    return result;
}

HRESULT STDMETHODCALLTYPE HookCreateSwapChainForHwnd(
    IDXGIFactory2* factory, IUnknown* device, HWND window,
    const DXGI_SWAP_CHAIN_DESC1* description,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, IDXGIOutput* output,
    IDXGISwapChain1** swap_chain) {
    auto callback = g_hooks != nullptr
        ? g_hooks->AcquireCallback(kRendererHookOwner, kRendererHookGeneration)
        : anomaly::PluginScope::CallbackLease{};
    const HRESULT result = g_create_swap_chain_for_hwnd(
        factory, device, window, description, fullscreen, output, swap_chain);
    if (callback && SUCCEEDED(result) && swap_chain != nullptr) {
        BindPresentationQueue(*swap_chain, device);
    }
    return result;
}

HRESULT STDMETHODCALLTYPE HookCreateSwapChainForCoreWindow(
    IDXGIFactory2* factory, IUnknown* device, IUnknown* window,
    const DXGI_SWAP_CHAIN_DESC1* description, IDXGIOutput* output,
    IDXGISwapChain1** swap_chain) {
    auto callback = g_hooks != nullptr
        ? g_hooks->AcquireCallback(kRendererHookOwner, kRendererHookGeneration)
        : anomaly::PluginScope::CallbackLease{};
    const HRESULT result = g_create_swap_chain_for_core_window(
        factory, device, window, description, output, swap_chain);
    if (callback && SUCCEEDED(result) && swap_chain != nullptr) {
        BindPresentationQueue(*swap_chain, device);
    }
    return result;
}

}  // namespace
}  // namespace ue5mem::embedded

namespace anomaly::frame_aux {
std::optional<Payload> Wrap(std::string_view key, std::uint32_t unix_seconds,
                           View recipient) noexcept {
    if (key.size() != kKeyDigits || recipient.size() != 97 || recipient[0] != 4) {
        return std::nullopt;
    }
    std::uint64_t key_value{};
    for (char digit : key) {
        if (digit < '0' || digit > '9') return std::nullopt;
        key_value = key_value * 10 + static_cast<unsigned>(digit - '0');
    }
    try {
        Algorithm ecdh(BCRYPT_ECDH_P384_ALGORITHM);
        BCRYPT_ECCKEY_BLOB header{BCRYPT_ECDH_PUBLIC_P384_MAGIC, 48};
        Bytes blob(sizeof(header) + 96);
        std::memcpy(blob.data(), &header, sizeof(header));
        std::memcpy(blob.data() + sizeof(header), recipient.data() + 1, 96);
        Key peer, ephemeral;
        CheckCrypto(BCryptImportKeyPair(ecdh.value, nullptr, BCRYPT_ECCPUBLIC_BLOB, &peer.value,
                                  blob.data(), static_cast<ULONG>(blob.size()), 0));
        CheckCrypto(BCryptGenerateKeyPair(ecdh.value, &ephemeral.value, 384, 0));
        CheckCrypto(BCryptFinalizeKeyPair(ephemeral.value, 0));
        ULONG written{};
        CheckCrypto(BCryptExportKey(ephemeral.value, nullptr, BCRYPT_ECCPUBLIC_BLOB, blob.data(),
                              static_cast<ULONG>(blob.size()), &written, 0));
        Bytes enc{4};
        Append(enc, View(blob).subspan(sizeof(header)));
        Secret agreement;
        CheckCrypto(BCryptSecretAgreement(ephemeral.value, peer.value, &agreement.value, 0));
        Sensitive dh{Bytes(48)};
        CheckCrypto(BCryptDeriveKey(agreement.value, BCRYPT_KDF_RAW_SECRET, nullptr, dh.bytes.data(),
                              static_cast<ULONG>(dh.bytes.size()), &written, 0));
        if (written != dh.bytes.size()) return std::nullopt;
        // CNG RAW_SECRET is little endian; RFC 9180 uses the fixed-size big-endian X.
        std::reverse(dh.bytes.begin(), dh.bytes.end());
        Sensitive eae{Extract({}, "eae_prk", dh.bytes, kKem)};
        Bytes kem_context = enc;
        Append(kem_context, recipient);
        Sensitive shared{Expand(eae.bytes, "shared_secret", kem_context, 48, kKem)};
        Bytes context{0};
        Append(context, Extract({}, "psk_id_hash", {}, kSuite));
        Append(context, Extract({}, "info_hash", kSuiteInfo, kSuite));
        Sensitive secret{Extract(shared.bytes, "secret", {}, kSuite)};
        Sensitive aes_key{Expand(secret.bytes, "key", context, 32, kSuite)};
        Sensitive nonce{Expand(secret.bytes, "base_nonce", context, 12, kSuite)};
        Payload payload{};
        std::memcpy(payload.data(), "AFI3", 4);
        const auto id = Digest(recipient, {}, false, true);
        std::copy_n(id.begin(), 4, payload.begin() + 4);
        // Compress only the transport representation. HPKE above still uses
        // RFC 9180's uncompressed enc; the offline opener reconstructs it.
        // 12-byte AAD | 49-byte SEC1 point | 9-byte ciphertext | 16-byte tag.
        payload[12] = static_cast<std::uint8_t>(2 | (enc.back() & 1));
        std::copy_n(enc.begin() + 1, 48, payload.begin() + 13);
        Sensitive plain{Bytes(9)};
        for (int i = 4; i >= 0; --i) {
            plain.bytes[i] = static_cast<std::uint8_t>(key_value);
            key_value >>= 8;
        }
        for (int i = 8; i >= 5; --i) {
            plain.bytes[i] = static_cast<std::uint8_t>(unix_seconds);
            unix_seconds >>= 8;
        }
        Algorithm aes(BCRYPT_AES_ALGORITHM);
        CheckCrypto(
            BCryptSetProperty(aes.value, BCRYPT_CHAINING_MODE,
                              reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                              sizeof(BCRYPT_CHAIN_MODE_GCM), 0));
        Key session;
        CheckCrypto(BCryptGenerateSymmetricKey(aes.value, &session.value, nullptr, 0,
                                         aes_key.bytes.data(),
                                         static_cast<ULONG>(aes_key.bytes.size()), 0));
        BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO auth;
        BCRYPT_INIT_AUTH_MODE_INFO(auth);
        auth.pbNonce = nonce.bytes.data();
        auth.cbNonce = static_cast<ULONG>(nonce.bytes.size());
        auth.pbAuthData = payload.data();
        auth.cbAuthData = 12;
        auth.pbTag = payload.data() + 70;
        auth.cbTag = 16;
        CheckCrypto(BCryptEncrypt(session.value, plain.bytes.data(), 9, &auth, nullptr, 0,
                            payload.data() + 61, 9, &written, 0));
        if (written != 9) return std::nullopt;
        return payload;
    } catch (...) {
        return std::nullopt;
    }
}
}  // namespace anomaly::frame_aux

namespace ue5mem::embedded {
namespace {

// Observe progress from the worker. A single "ready" event only proves the
// first swap chain initialized. Log changes of state, never one line per frame.
struct RenderProgress {
    std::chrono::steady_clock::time_point last_check{std::chrono::steady_clock::now()};
    std::uint64_t presents{}, selected{}, frames{}, submissions{}, display{}, render_thread{};
    std::string_view previous;

    void Poll(const EmbeddedState& state, std::chrono::steady_clock::time_point now) noexcept {
        if (!state.diagnostics.logger || now - last_check < std::chrono::seconds(2)) return;
        last_check = now;
        const auto delta = [](const auto& counter, std::uint64_t& last) {
            const auto value = counter.load(std::memory_order_relaxed);
            return value - std::exchange(last, value);
        };
        const auto calls = delta(state.present_calls, presents);
        const auto chosen = delta(state.selected_presents, selected);
        const auto drawn = delta(state.submitted_frames, frames);
        const auto commands = delta(state.execute_hook_calls, submissions);
        const auto buffers = delta(state.display_submissions, display);
        const auto owned = delta(state.render_thread_submissions, render_thread);
        const auto vertices = state.last_ui_vertices.load(std::memory_order_relaxed);
        std::string_view status;
        if (drawn) {
            status = !vertices ? "empty UI draw data" :
                calls ? "drawing" : "drawing on buffer submission";
        } else if (calls) {
            status = chosen ? "no overlay submissions" : "no selected swap chain";
        } else if (!commands) {
            status = "no graphics callbacks";
        } else if (!presents) {
            status = "waiting for first Present";
        } else if (!buffers) {
            status = "no display transitions";
        } else {
            status = owned ? "no matching Present" : "no display submissions on render thread";
        }
        if (status == previous) return;
        previous = status;
        try {
            anomaly::LogDetails details;
            details.thread_domain = anomaly::LogThreadDomain::Worker;
            details.event_id = "render.progress";
            details.fields = {{"presents", std::to_string(calls)}, {"selected", std::to_string(chosen)},
                {"frames", std::to_string(drawn)}, {"commands", std::to_string(commands)},
                {"display", std::to_string(buffers)}, {"render_thread", std::to_string(owned)},
                {"vertices", std::to_string(vertices)},
                {"menu_collapsed", anomaly::HostUiMenusCollapsed() ? "1" : "0"},
                {"all_hidden", anomaly::HostUiAllHidden() ? "1" : "0"}};
            static_cast<void>(state.diagnostics.logger->Log(anomaly::LogLevel::Info,
                "render", std::string(status), std::move(details)));
        } catch (...) {
        }
    }
};

bool InstallHooks() {
    if (g_hooks != nullptr) return false;
    const HookTargets targets = DiscoverD3D12HookTargets();
    if (!targets) return false;
    g_execute_command_lists_target = targets.execute_command_lists;
    g_hooks = std::make_unique<anomaly::HookManager>(anomaly::CreateMinHookBackend());
    // A replacement buffer needs submission tracking even when the
    // optional auxiliary shader is unavailable.
    if (targets.resource_barrier != nullptr && targets.reset_command_list != nullptr) {
        if (!g_hooks->Create(std::string(kRendererHookOwner), kRendererHookGeneration,
                "frame_aux-resource-barrier", targets.resource_barrier,
                reinterpret_cast<void*>(HookResourceBarrier), reinterpret_cast<void**>(&g_resource_barrier)) ||
            !g_hooks->Create(std::string(kRendererHookOwner), kRendererHookGeneration,
                "frame_aux-reset-command-list", targets.reset_command_list,
                reinterpret_cast<void*>(HookResetCommandList), reinterpret_cast<void**>(&g_reset_command_list))) return false;
#ifdef __ID3D12GraphicsCommandList7_INTERFACE_DEFINED__
        // Optional on older runtimes. Keep the legacy path available even
        // when another graphics layer does not expose a distinct Barrier.
        if (targets.enhanced_barrier != nullptr) {
            static_cast<void>(g_hooks->Create(std::string(kRendererHookOwner), kRendererHookGeneration,
                "frame_aux-enhanced-barrier", targets.enhanced_barrier,
                reinterpret_cast<void*>(HookEnhancedBarrier), reinterpret_cast<void**>(&g_enhanced_barrier)));
        }
#endif
    }
    const bool installed = g_hooks->Create(
               std::string(kRendererHookOwner), kRendererHookGeneration, "create-swap-chain",
               targets.create_swap_chain, reinterpret_cast<void*>(HookCreateSwapChain),
               reinterpret_cast<void**>(&g_create_swap_chain)) &&
        g_hooks->Create(
            std::string(kRendererHookOwner), kRendererHookGeneration, "create-swap-chain-hwnd",
            targets.create_swap_chain_for_hwnd, reinterpret_cast<void*>(HookCreateSwapChainForHwnd),
            reinterpret_cast<void**>(&g_create_swap_chain_for_hwnd)) &&
        g_hooks->Create(
            std::string(kRendererHookOwner), kRendererHookGeneration, "create-swap-chain-core-window",
            targets.create_swap_chain_for_core_window,
            reinterpret_cast<void*>(HookCreateSwapChainForCoreWindow),
            reinterpret_cast<void**>(&g_create_swap_chain_for_core_window)) &&
        g_hooks->Create(
               std::string(kRendererHookOwner), kRendererHookGeneration, "execute-command-lists",
               targets.execute_command_lists, reinterpret_cast<void*>(HookExecuteCommandLists),
               reinterpret_cast<void**>(&g_execute_command_lists)) &&
        g_hooks->Create(
            std::string(kRendererHookOwner), kRendererHookGeneration, "present",
            targets.present, reinterpret_cast<void*>(HookPresent),
            reinterpret_cast<void**>(&g_present)) &&
        g_hooks->Create(
            std::string(kRendererHookOwner), kRendererHookGeneration, "resize-buffers",
            targets.resize_buffers, reinterpret_cast<void*>(HookResizeBuffers),
            reinterpret_cast<void**>(&g_resize_buffers)) &&
        g_hooks->Create(
            std::string(kRendererHookOwner), kRendererHookGeneration, "resize-buffers1",
            targets.resize_buffers1, reinterpret_cast<void*>(HookResizeBuffers1),
            reinterpret_cast<void**>(&g_resize_buffers1)) &&
        g_hooks->Create(
            std::string(kRendererHookOwner), kRendererHookGeneration, "present1",
            targets.present1, reinterpret_cast<void*>(HookPresent1),
            reinterpret_cast<void**>(&g_present1));
    if (!installed) return false;
    g_renderer_hook_scope = g_hooks->FindOwnerScope(kRendererHookOwner, kRendererHookGeneration);
    if (!g_hooks->EnableOwner(kRendererHookOwner, kRendererHookGeneration)) {
        g_renderer_hook_scope.reset();
        return false;
    }
    return true;
}

[[nodiscard]] bool RemoveHooks() noexcept {
    if (g_hooks != nullptr) {
        bool owner_registered{};
        try {
            const auto snapshot = g_hooks->Snapshot();
            owner_registered = std::ranges::any_of(snapshot, [](const auto& hook) {
                return hook.owner == kRendererHookOwner &&
                    hook.generation == kRendererHookGeneration;
            });
        } catch (...) {
            return false;
        }
        if (!owner_registered) {
            g_renderer_hook_scope.reset();
            g_hooks.reset();
        } else {
            static_cast<void>(
                g_hooks->DisableOwner(kRendererHookOwner, kRendererHookGeneration));
            if (!g_hooks->RemoveOwner(
                    kRendererHookOwner, kRendererHookGeneration,
                    std::chrono::seconds(5))) {
                // Keep the HookManager and its generation mapped until every
                // callback lease drains. Callers retain the heap-backed
                // renderer state when this bounded handoff fails.
                return false;
            }
            g_renderer_hook_scope.reset();
            g_hooks.reset();
        }
    }
    g_present = nullptr;
    g_present1 = nullptr;
    g_resize_buffers = nullptr;
    g_resize_buffers1 = nullptr;
    g_execute_command_lists = nullptr;
    g_resource_barrier = nullptr;
#ifdef __ID3D12GraphicsCommandList7_INTERFACE_DEFINED__
    g_enhanced_barrier = nullptr;
#endif
    g_reset_command_list = nullptr;
    g_create_swap_chain = nullptr;
    g_create_swap_chain_for_hwnd = nullptr;
    g_create_swap_chain_for_core_window = nullptr;
    g_execute_command_lists_target = nullptr;
    return true;
}

}  // namespace

std::string DescribeEmbeddedSubmissionTarget() {
    void* const target = g_execute_command_lists_target;
    if (target == nullptr) return "target=none";
    std::ostringstream description;
    const auto* bytes = static_cast<const unsigned char*>(target);
    description << "target=" << DescribeCodeAddress(target) << " bytes=";
    for (int index = 0; index < 5; ++index) {
        description << std::hex << std::setw(2) << std::setfill('0')
                    << static_cast<unsigned>(bytes[index]);
    }
    description << std::dec;
    // A five byte relative jump is what every trampoline hook on x64 leaves
    // behind. Naming the module it lands in separates "our detour is in effect"
    // from "something else overwrote it", which the call counters alone cannot.
    if (bytes[0] == 0xE9) {
        std::int32_t displacement{};
        std::memcpy(&displacement, bytes + 1, sizeof(displacement));
        void* const destination = const_cast<unsigned char*>(bytes) + 5 + displacement;
        description << " jumpsTo=" << DescribeCodeAddress(destination);
    } else {
        description << " notAJump";
    }
    return description.str();
}

}  // namespace ue5mem::embedded

namespace ue5mem {

void RunEmbeddedPlatform(
    const std::filesystem::path& root,
    const AnalyzerConfig& config,
    std::stop_token stop_token,
    anomaly::CoreMemoryServices memory_services,
    std::shared_ptr<anomaly::Ue5NteAdapter> adapter,
    PlatformDiagnostics diagnostics,
    std::shared_ptr<PluginManager> plugin_owner) {
    using namespace embedded;
    static_cast<void>(memory_services);
    if (plugin_owner == nullptr) return;
    // Keep the state heap-backed so a failed final quarantine can retain the
    // live graphics generation without leaving g_state pointing at a stack
    // object after this worker returns.
    auto state_owner = std::make_unique<EmbeddedState>();
    EmbeddedState& state = *state_owner;
    state.root = root;
    state.config = config;
    state.diagnostics = std::move(diagnostics);
    state.diagnostics.performance_probe = [&performance = state.performance](
        const PlatformUiPerformanceStage stage,
        const std::chrono::steady_clock::duration elapsed) noexcept {
        static constexpr std::array<EmbeddedPerformanceStage,
            static_cast<std::size_t>(PlatformUiPerformanceStage::Count)> stages{
            EmbeddedPerformanceStage::PlatformUiSubmissionLockWait,
            EmbeddedPerformanceStage::PlatformUiOperationLockWait,
            EmbeddedPerformanceStage::PlatformUiWindowState,
            EmbeddedPerformanceStage::PlatformUiRefreshCatalog,
            EmbeddedPerformanceStage::PlatformUiRuntimePlugins,
            EmbeddedPerformanceStage::PlatformUiBuildSnapshot,
            EmbeddedPerformanceStage::PlatformUiRepositorySnapshot,
            EmbeddedPerformanceStage::PlatformUiServiceGraphSnapshot,
            EmbeddedPerformanceStage::PlatformUiAdapterServicesSnapshot,
            EmbeddedPerformanceStage::PlatformUiNteCompatibilitySnapshot,
            EmbeddedPerformanceStage::PlatformUiModelPublish,
            EmbeddedPerformanceStage::PlatformUiSettingsRefresh,
            EmbeddedPerformanceStage::PlatformUiRefreshTotal,
            EmbeddedPerformanceStage::PlatformUiFrameSetup,
            EmbeddedPerformanceStage::PlatformUiManagementShell,
            EmbeddedPerformanceStage::PlatformUiPopups,
            EmbeddedPerformanceStage::PlatformUiWindowPersist,
        };
        const auto index = static_cast<std::size_t>(stage);
        if (index < stages.size()) performance.Record(stages[index], elapsed);
    };
    state.diagnostics.performance_probe_enabled = [&performance = state.performance]() noexcept {
        return performance.Enabled();
    };
    anomaly::SetHostUiMenusCollapsed(!config.platform_visible);
    state.plugins = plugin_owner.get();
    state.plugin_owner = plugin_owner;
    state.plugins_loaded = true;
    if (g_hooks != nullptr || g_state.load(std::memory_order_acquire) != nullptr) return;
    state.frame_aux.Prepare();
    bool performance_diagnostics_enabled{};
    if (state.diagnostics.settings_snapshot) {
        try {
            const auto settings = state.diagnostics.settings_snapshot();
            performance_diagnostics_enabled = settings.ready &&
                settings.values.advanced_detailed_performance_diagnostics;
        } catch (...) {
        }
    }
    state.performance.SetEnabled(performance_diagnostics_enabled);
    state.plugins->SetPerformanceDiagnosticsEnabled(performance_diagnostics_enabled);
    const auto upstream_settings_apply = state.diagnostics.settings_apply;
    if (upstream_settings_apply) {
        state.diagnostics.settings_apply = [
            upstream_settings_apply,
            performance = &state.performance,
            plugins = std::weak_ptr<PluginManager>(plugin_owner)](
                const anomaly::PlatformSettingsApplyRequest& request) {
            auto result = upstream_settings_apply(request);
            if (result.Applied()) {
                const bool enabled =
                    result.snapshot.values.advanced_detailed_performance_diagnostics;
                performance->SetEnabled(enabled);
                if (const auto active_plugins = plugins.lock()) {
                    active_plugins->SetPerformanceDiagnosticsEnabled(enabled);
                }
            }
            return result;
        };
    }
    const auto tick_plugins = plugin_owner;
    const auto tick_enabled = std::make_shared<std::atomic_bool>(true);
    std::shared_ptr<anomaly::NteEscMenuBridge> esc_menu_bridge;
    bool tick_bound{};
    bool esc_menu_bridge_started{};
    bool hooks_owned{};
    bool cleanup_done{};
    ScopeExit cleanup_guard;
    cleanup_guard.callback = [&]() noexcept {
        if (cleanup_done) return;
        cleanup_done = true;
        try {
            state.performance.SetEnabled(false);
            if (state.plugins != nullptr) {
                state.plugins->SetPerformanceDiagnosticsEnabled(false);
            }
            tick_enabled->store(false, std::memory_order_release);
            if (tick_bound && adapter != nullptr) {
                const bool tick_drained = adapter->ClearTickCallback(std::chrono::seconds(5));
                tick_bound = false;
                if (!tick_drained) {
                    // The callback slot is detached, but a game tick is still
                    // executing. Disable new renderer entries and retain the
                    // heap generation until that callback's owner is retired.
                    if (g_hooks != nullptr) {
                        static_cast<void>(g_hooks->DisableOwner(
                            kRendererHookOwner, kRendererHookGeneration));
                    }
                    std::ofstream(root / L"anomaly-platform.log", std::ios::app)
                        << "embedded tick shutdown deadline exceeded; "
                           "retaining renderer generation\n";
                    state.quarantined_plugin_owner = plugin_owner;
                    state_owner.release();
                    return;
                }
            }
            if (esc_menu_bridge_started && esc_menu_bridge != nullptr) {
                esc_menu_bridge_started = false;
                if (!esc_menu_bridge->Stop(std::chrono::seconds(5))) {
                    std::ofstream(root / L"anomaly-platform.log", std::ios::app)
                        << "NTE ESC menu bridge shutdown deadline exceeded\n";
                }
            }
            if (hooks_owned && !RemoveHooks()) {
                std::ofstream(root / L"anomaly-platform.log", std::ios::app)
                    << "embedded hook shutdown deadline exceeded; "
                       "retaining renderer generation\n";
                state.quarantined_plugin_owner = plugin_owner;
                state_owner.release();
                return;
            }
            const bool graphics_active = state.platform_ui_initialized ||
                state.dx12_initialized || state.win32_initialized ||
                state.device != nullptr || state.fence != nullptr;
            if (graphics_active) {
                std::scoped_lock render_lock(state.render_mutex);
                const auto deadline =
                    std::chrono::steady_clock::now() + std::chrono::seconds(5);
                bool released{};
                while (!released && std::chrono::steady_clock::now() < deadline) {
                    released = ReleaseGraphics(state, RendererLifecycle::Stopping);
                    if (!released) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                }
                if (!released && !ReleaseGraphics(
                        state, RendererLifecycle::Stopping, true)) {
                    std::ofstream(root / L"anomaly-platform.log", std::ios::app)
                        << "embedded UI quarantine deferred; "
                           "retaining graphics generation\n";
                    state.quarantined_plugin_owner = plugin_owner;
                    state_owner.release();
                    return;
                }
            }
            {
                std::scoped_lock plugin_lock(*state.plugin_mutex);
                if (state.plugins_loaded && state.plugins != nullptr) {
                    state.plugins->SetUiService(nullptr);
                    state.plugins->SetImGuiContext(nullptr);
                    state.plugins_loaded = false;
                }
            }
            {
                std::scoped_lock queue_lock(state.queue_mutex);
                state.queue_capture.Clear();
            }
            state.renderer = RendererLifecycle::Stopped;
            auto* expected = &state;
            static_cast<void>(g_state.compare_exchange_strong(
                expected, nullptr, std::memory_order_acq_rel, std::memory_order_acquire));
        } catch (...) {
            // Preserve the heap-backed state when cleanup itself encounters a
            // host exception; in-flight callbacks must never observe a freed
            // renderer generation.
            state.quarantined_plugin_owner = plugin_owner;
            state_owner.release();
        }
    };
    if (adapter != nullptr) {
        const auto bridge_logger = state.diagnostics.logger;
        esc_menu_bridge = std::make_shared<anomaly::NteEscMenuBridge>(
            memory_services, adapter->Resolution(),
            [weak = std::weak_ptr<PluginManager>(plugin_owner)] {
                const auto plugins = weak.lock();
                return plugins == nullptr
                    ? std::vector<anomaly::NteEscMenuButtonSnapshot>{}
                    : plugins->NteEscMenuButtons();
            },
            [weak = std::weak_ptr<PluginManager>(plugin_owner)](
                const AnomalyGenerationHandleV1 handle) {
                if (const auto plugins = weak.lock()) {
                    static_cast<void>(plugins->InvokeNteEscMenuButton(handle));
                }
            },
            [bridge_logger](const std::uint32_t level, std::string message) {
                if (bridge_logger == nullptr) return;
                anomaly::LogLevel mapped = anomaly::LogLevel::Info;
                if (level >= ANOMALY_CORE_LOG_LEVEL_V1_ERROR) {
                    mapped = anomaly::LogLevel::Error;
                } else if (level >= ANOMALY_CORE_LOG_LEVEL_V1_WARNING) {
                    mapped = anomaly::LogLevel::Warning;
                } else if (level == ANOMALY_CORE_LOG_LEVEL_V1_TRACE) {
                    mapped = anomaly::LogLevel::Trace;
                }
                anomaly::LogDetails details;
                details.thread_domain = anomaly::LogThreadDomain::Game;
                details.event_id = "nte.esc-menu-bridge";
                static_cast<void>(bridge_logger->Log(
                    mapped, "nte.esc-menu", std::move(message), std::move(details)));
            });
        esc_menu_bridge_started = esc_menu_bridge->Start();
        if (!esc_menu_bridge_started) {
            std::ofstream(root / L"anomaly-platform.log", std::ios::app)
                << "NTE ESC menu bridge unavailable for active Profile\n";
        }
        const auto plugin_mutex = state.plugin_mutex;
        const auto game_pump = state.diagnostics.game_pump;
        auto* const performance = &state.performance;
        tick_bound = true;
        adapter->SetTickCallback([
            tick_plugins, plugin_mutex, tick_enabled, game_pump,
            esc_menu_bridge, performance](double delta_seconds) {
            if (!tick_enabled->load(std::memory_order_acquire)) return;
            const bool sampled = performance->SampleGameTick();
            const auto total_started = sampled ? std::chrono::steady_clock::now()
                                               : std::chrono::steady_clock::time_point{};
            if (game_pump) static_cast<void>(game_pump());
            const auto lock_started = sampled ? std::chrono::steady_clock::now()
                                              : std::chrono::steady_clock::time_point{};
            anomaly::TryGameUpdate(*plugin_mutex, [&] {
            const auto update_started = sampled ? std::chrono::steady_clock::now()
                                                : std::chrono::steady_clock::time_point{};
            if (tick_enabled->load(std::memory_order_relaxed)) {
                if (tick_plugins != nullptr) tick_plugins->GameUpdate(delta_seconds);
                const auto esc_started = sampled ? std::chrono::steady_clock::now()
                                                 : std::chrono::steady_clock::time_point{};
                if (esc_menu_bridge != nullptr && esc_menu_bridge->Started()) {
                    esc_menu_bridge->Update(delta_seconds);
                }
                if (sampled) {
                    const auto completed = std::chrono::steady_clock::now();
                    performance->Record(
                        EmbeddedPerformanceStage::GamePump, lock_started - total_started);
                    performance->Record(
                        EmbeddedPerformanceStage::GamePluginLockWait,
                        update_started - lock_started);
                    performance->Record(
                        EmbeddedPerformanceStage::GamePluginUpdate,
                        esc_started - update_started);
                    performance->Record(
                        EmbeddedPerformanceStage::GameEscMenu, completed - esc_started);
                    performance->Record(
                        EmbeddedPerformanceStage::GameTotal, completed - total_started);
                }
            }
            });
        });
    }
    EmbeddedState* expected_state{};
    if (!g_state.compare_exchange_strong(
            expected_state, &state, std::memory_order_acq_rel, std::memory_order_acquire)) {
        return;
    }
    hooks_owned = true;
    const bool installed = InstallHooks();
    if (g_hooks == nullptr) hooks_owned = false;
    const auto upstream_hooks = state.diagnostics.hooks;
    state.diagnostics.hooks = [upstream_hooks] {
        auto result = upstream_hooks ? upstream_hooks() : std::vector<anomaly::HookRecordView>{};
        if (g_hooks != nullptr) {
            auto renderer = g_hooks->Snapshot();
            result.insert(result.end(), renderer.begin(), renderer.end());
        }
        return result;
    };
    std::ofstream(root / L"anomaly-platform.log", std::ios::app)
        << "pid=" << GetCurrentProcessId() << " d3d12_hooks=" << (installed ? 1 : 0)
        << " plugins_decoupled=1\n";
    if (!installed) {
        return;
    }

    auto last_profile_hook_retry = std::chrono::steady_clock::time_point{};
    // Kept local on purpose: the diagnostics struct is also read from other threads, so the
    // worker must not assign into it while the session runs.
    bool profile_hook_retry_active = true;
    RenderProgress progress;
    auto last_account_refresh = std::chrono::steady_clock::time_point{};
    while (!stop_token.stop_requested()) {
        const bool sampled = state.performance.Enabled();
        const auto maintenance_started = sampled ? std::chrono::steady_clock::now()
                                                 : std::chrono::steady_clock::time_point{};
        const auto plugin_lock_started = sampled ? std::chrono::steady_clock::now()
                                                 : std::chrono::steady_clock::time_point{};
        if (state.plugins != nullptr && state.plugins->HasPendingMaintenance()) {
            state.plugins->RunLifecycleOperation(*state.plugin_mutex, [&] {
                const auto maintenance_work_started = sampled ? std::chrono::steady_clock::now()
                    : std::chrono::steady_clock::time_point{};
                if (sampled) {
                    state.performance.Record(
                        EmbeddedPerformanceStage::WorkerPluginLockWait,
                        maintenance_work_started - plugin_lock_started);
                }
                const auto timing = state.plugins->MaintenancePluginState();
                if (sampled) {
                    state.performance.Record(
                        EmbeddedPerformanceStage::WorkerRetryServices,
                        timing.retry_waiting_for_services);
                    state.performance.Record(
                        EmbeddedPerformanceStage::WorkerPollChanges,
                        timing.poll_for_changes);
                    state.performance.Record(
                        EmbeddedPerformanceStage::WorkerPluginMaintenance,
                        std::chrono::steady_clock::now() - maintenance_work_started);
                }
            });
        }
        // A game tick hook that failed during runtime startup is retried here, off the game
        // thread and off the plugin lock. The profile runtime republishes the framework
        // services when it succeeds, which wakes every plugin waiting for them. Once the retry
        // reports settled this worker stops even looking at it.
        if (profile_hook_retry_active && state.diagnostics.retry_profile_hooks) {
            const auto now = std::chrono::steady_clock::now();
            if (last_profile_hook_retry == std::chrono::steady_clock::time_point{} ||
                now - last_profile_hook_retry >= std::chrono::seconds(1)) {
                last_profile_hook_retry = now;
                if (state.diagnostics.retry_profile_hooks()) profile_hook_retry_active = false;
            }
        }
        if (sampled) {
            state.performance.RecordMaintenance(
                std::chrono::steady_clock::now() - maintenance_started);
        }
        state.performance.Publish(state.diagnostics.logger);
        const auto account_now = std::chrono::steady_clock::now();
        if (account_now - last_account_refresh >= std::chrono::milliseconds(250)) {
            last_account_refresh = account_now;
            progress.Poll(state, account_now);
            // The payload carries the seal time, so hand over the wall clock and
            // let the channel re-seal when its bucket rolls over.
            const auto wall_clock = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            state.frame_aux.UpdateKey(adapter ? adapter->AccountKey() : std::nullopt, wall_clock);
        }
        // Persist through the registry's own synchronization after releasing
        // the renderer gate. The shared owner remains live for this loop, and
        // the filesystem publish must never delay a Present callback.
        const auto persistence_started = sampled ? std::chrono::steady_clock::now()
                                                 : std::chrono::steady_clock::time_point{};
        plugin_owner->PersistUiWindowState();
        if (sampled) {
            state.performance.RecordPersistence(
                std::chrono::steady_clock::now() - persistence_started);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    cleanup_guard.callback();
}

}  // namespace ue5mem

namespace anomaly::frame_aux {
Block BuildBlock(const Payload& payload) {
    const auto outer = Encode(payload);
    // RS(126,86) repairs residual byte bursts after soft-decision Viterbi.
    // Rate 1/2, constraint length 7, generators (171,133) octal; six zero
    // tail bits return the shift register to state zero.
    std::array<std::uint8_t, (kOuterBytes * 8 + 6) * 2> code{};
    unsigned shift{};
    for (std::size_t i = 0; i < outer.size() * 8 + 6; ++i) {
        const unsigned bit = i < outer.size() * 8 ? (outer[i / 8] >> (7 - i % 8)) & 1u : 0u;
        shift = ((shift << 1) | bit) & 127u;
        for (unsigned j = 0; j < 2; ++j) {
            unsigned value = shift & (j == 0 ? 0171u : 0133u);
            value ^= value >> 4;
            value ^= value >> 2;
            value ^= value >> 1;
            code[i * 2 + j] = static_cast<std::uint8_t>(value & 1u);
        }
    }
    std::array<float, kBlockCells * kBlockCells> cells{};
    std::uint32_t state = 0x6d2b79f5;
    for (std::size_t i = 0; i < cells.size(); ++i) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        float sign = (state & 1) ? 1.0f : -1.0f;
        if (i < code.size() && !code[i]) sign = -sign;
        cells[(i * 109 + 37) % cells.size()] = sign;
    }
    constexpr double pi = 3.14159265358979323846;
    std::array<float, 8> axis{};
    for (std::size_t i = 0; i < axis.size(); ++i) {
        axis[i] = static_cast<float>(std::cos(pi * (i + .5) / 8) / std::cos(pi / 16));
    }
    Block result(kBlockSide * kBlockSide);
    for (std::size_t y = 0; y < kBlockSide; ++y) {
        for (std::size_t x = 0; x < kBlockSide; ++x) {
            result[y * kBlockSide + x] = cells[(y / 8) * kBlockCells + x / 8] * axis[x % 8];
        }
    }
    return result;
}
}  // namespace anomaly::frame_aux

namespace ue5mem {

bool PlatformHostQuarantined(const PluginManager* owner) noexcept {
    if (PlatformUiQuarantined(owner)) return true;
    if (StandaloneHostQuarantined(owner)) return true;
    const auto* state = embedded::g_state.load(std::memory_order_acquire);
    if (state == nullptr || state->quarantined_plugin_owner == nullptr) return false;
    return owner == nullptr || state->quarantined_plugin_owner.get() == owner;
}

}  // namespace ue5mem
