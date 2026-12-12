#include "embedded_host_internal.hpp"
#include "embedded_d3d12_interop.hpp"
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
#include <cmath>
#include <cstring>
#include <d3dcompiler.h>
#include <fstream>
#include <functional>
#include <imgui.h>
#include <limits>
#include <mutex>
#include <set>
#include <sstream>
#include <string_view>
#include <utility>

namespace ue5mem::embedded {
namespace {

// Another overlay may resize through a different DXGI entry point. A new
// buffer can have the same address, dimensions and format as the old one.
// Tag the resource itself without keeping a reference across Present.
std::optional<UINT64> BackBufferEpoch(ID3D12Resource* buffer) noexcept {
    UINT64 observed{};
    UINT size = sizeof(observed);
    if (FAILED(buffer->GetPrivateData(kBackBufferEpoch, &size, &observed))) return std::nullopt;
    return observed;
}

// Says why the overlay is not on screen.
//
// Embedded start-up used to be entirely silent: a dozen separate conditions
// could each abandon the frame with a bare `return`, so a user whose overlay
// never appeared had nothing to go on and neither did anyone reading a bug
// report. Every abandoned start-up now names its reason exactly once per
// reason, which keeps a per-frame path from turning into a log flood while
// still surfacing the first cause and any later change of cause.
void ReportEmbeddedGate(
        const EmbeddedState& state, const char* reason, const std::string& detail = {},
        const char* prefix = "embedded overlay not started: ") noexcept {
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

std::string LastErrorDetail(const char* label, unsigned long error) {
    return std::string(label) + "=" + std::to_string(error);
}


class PerformanceTimer final {
public:
    PerformanceTimer(
        EmbeddedPerformanceProbe& probe,
        const EmbeddedPerformanceStage stage,
        const bool active) noexcept
        : probe_(active ? &probe : nullptr), stage_(stage),
          started_(active ? std::chrono::steady_clock::now()
                          : std::chrono::steady_clock::time_point{}) {}

    ~PerformanceTimer() { Stop(); }

    PerformanceTimer(const PerformanceTimer&) = delete;
    PerformanceTimer& operator=(const PerformanceTimer&) = delete;

    void Stop() noexcept {
        if (probe_ == nullptr) return;
        probe_->Record(stage_, std::chrono::steady_clock::now() - started_);
        probe_ = nullptr;
    }

private:
    EmbeddedPerformanceProbe* probe_{};
    EmbeddedPerformanceStage stage_{};
    std::chrono::steady_clock::time_point started_{};
};

}  // namespace
}  // namespace ue5mem::embedded

namespace anomaly::frame_aux {
namespace {
constexpr GUID kTraceTag{
    0x6cc5c02b, 0x6e47, 0x4a08, {0xae, 0xa0, 0x35, 0xe2, 0x73, 0x18, 0x44, 0xc1}};
using ue5mem::embedded::kBoundWriter;
using ue5mem::embedded::kWriterRecording;
struct TraceState {
    UINT64 epoch{};
    UINT mask{}, touched{};
    UINT64 recording{};
    std::uintptr_t display_buffer{}; // Identity only, never dereferenced.
    bool presentable{};
};

constexpr UINT kCells = static_cast<UINT>(kBlockCells * kBlockCells);
// Quantize a block's lowest horizontal AC projection to the even/odd lattice.
// Its longer spatial wavelength survives more resampling. Distribute the
// correction as at most two eight-bit code steps; each block can be decoded from one
// image. Ten-bit SDR preserves its original precision outside changed pixels.
constexpr char kShader[] = R"(
Texture2D<float4> source : register(t0);
StructuredBuffer<float> aux : register(t1);
RWByteAddressBuffer output : register(u0);
cbuffer Layout : register(b0) { uint width; uint height; uint pitch; uint pixelFormat; };
groupshared float luminances[64];
groupshared float3 sums[64];
groupshared float correction;
static const float strength = 2;
float axis(uint p) {
    uint i = p < 4 ? p : 7-p;
    float magnitude = i == 0 ? 1 : i == 1 ? .8477590650 : i == 2 ? .5664544974 : .1989123674;
    return p >= 4 ? -magnitude : magnitude;
}
[numthreads(8,8,1)]
void CS(uint3 pixel : SV_DispatchThreadID, uint3 group : SV_GroupID,
        uint3 local : SV_GroupThreadID, uint index : SV_GroupIndex) {
    uint2 p = min(pixel.xy, uint2(width-1,height-1));
    float4 original = source.Load(int3(p,0));
    // Quantize the analysis to the eight-bit capture domain. The write below
    // retains the original ten-bit values, including every untouched low bit.
    float3 codes = floor(original.rgb * 255 + .5);
    float gray = dot(codes,float3(.2126,.7152,.0722));
    float basis = axis(local.x);
    luminances[index] = gray;
    GroupMemoryBarrierWithGroupSync();
    float neighbor = (luminances[local.y*8 + max(int(local.x)-1,0)]
        + luminances[local.y*8 + min(local.x+1,7)]
        + luminances[max(int(local.y)-1,0)*8 + local.x]
        + luminances[min(local.y+1,7)*8 + local.x]) * .25;
    bool invalid = pixel.x >= width || pixel.y >= height ||
        min(codes.r,min(codes.g,codes.b)) < 2 || max(codes.r,max(codes.g,codes.b)) > 253;
    // Eight-bit rounding can map a ten-bit value of 7 to code 2. Require
    // enough native headroom for both steps so clipping never loses low bits.
    if (pixelFormat == 2) invalid = invalid ||
        min(original.r,min(original.g,original.b))*1023 < 8 ||
        max(original.r,max(original.g,original.b))*1023 > 1015;
    sums[index] = float3(gray*basis,abs(gray-neighbor),invalid ? 1 : 0);
    GroupMemoryBarrierWithGroupSync();
    for (uint stride=32; stride>0; stride>>=1) {
        if (index < stride) sums[index] += sums[index+stride];
        GroupMemoryBarrierWithGroupSync();
    }
    if (index == 0) {
        float bit = aux[(group.y%46)*46 + group.x%46] > 0 ? 1 : 0;
        float projection = sums[0].x / 41.8100148760;
        float target = (floor((projection/strength-bit)*.5+.5)*2+bit)*strength;
        correction = sums[0].y >= 64 && sums[0].z == 0 ? target-projection : 0;
    }
    GroupMemoryBarrierWithGroupSync();
    if (pixel.x < width && pixel.y < height) {
        float threshold = aux[2116+index];
        float magnitude = (abs(correction) > threshold ? 1 : 0)
            + (abs(correction) > 1+threshold ? 1 : 0);
        float change = magnitude*sign(correction)*sign(basis);
        uint packed;
        if (pixelFormat == 2) {
            uint3 rgb = uint3(clamp(floor(original.rgb*1023+.5) + change*4,0,1023));
            uint alpha = uint(floor(original.a*3+.5));
            packed = rgb.r | (rgb.g<<10) | (rgb.b<<20) | (alpha<<30);
        } else {
            uint3 rgb = uint3(clamp(codes+change,0,255));
            uint alpha = uint(floor(original.a*255+.5));
            packed = pixelFormat == 1 ? (rgb.b | (rgb.g<<8) | (rgb.r<<16)) : (rgb.r | (rgb.g<<8) | (rgb.b<<16));
            packed |= alpha<<24;
        }
        output.Store(pixel.y*pitch+pixel.x*4, packed);
    }
}
)";
}  // namespace
}  // namespace anomaly::frame_aux

namespace ue5mem::embedded {
namespace {

void AllocateSrv(
    ImGui_ImplDX12_InitInfo* info,
    D3D12_CPU_DESCRIPTOR_HANDLE* cpu,
    D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
    if (cpu != nullptr) *cpu = {};
    if (gpu != nullptr) *gpu = {};
    if (info == nullptr || cpu == nullptr || gpu == nullptr) return;
    auto* state = static_cast<EmbeddedState*>(info->UserData);
    if (state == nullptr) return;
    static_cast<void>(state->shader_descriptors.AllocateReserved(cpu, gpu));
}

void FreeSrv(
    ImGui_ImplDX12_InitInfo* info,
    D3D12_CPU_DESCRIPTOR_HANDLE cpu,
    D3D12_GPU_DESCRIPTOR_HANDLE gpu) {
    if (info == nullptr) return;
    auto* state = static_cast<EmbeddedState*>(info->UserData);
    if (state == nullptr) return;
    static_cast<void>(state->shader_descriptors.Free(cpu, gpu));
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

bool WaitForFrame(
    EmbeddedState& state,
    FrameContext& frame,
    std::chrono::milliseconds timeout = std::chrono::seconds(5)) {
    if (frame.fence_value == 0 || state.fence == nullptr ||
        state.fence->GetCompletedValue() >= frame.fence_value) return true;
    if (state.fence_event == nullptr ||
        FAILED(state.fence->SetEventOnCompletion(frame.fence_value, state.fence_event))) {
        return false;
    }
    const auto bounded = (std::max)(timeout, std::chrono::milliseconds::zero());
    const auto maximum = static_cast<std::int64_t>(INFINITE - 1);
    const DWORD wait_milliseconds = static_cast<DWORD>(
        (std::min)(bounded.count(), maximum));
    if (WaitForSingleObject(state.fence_event, wait_milliseconds) != WAIT_OBJECT_0) {
        return false;
    }
    return state.fence->GetCompletedValue() >= frame.fence_value;
}

constexpr UINT kPixelProbeWidth = 32;
constexpr UINT kPixelProbeHeight = 32;
constexpr UINT64 kMaximumPixelProbeBytes = 1024ULL * 1024ULL;
constexpr std::uint32_t kPixelProbeRetryFrames = 30;

std::uint64_t CaptureGeneration(const EmbeddedState& state) noexcept {
    if (!state.diagnostics.capture_generation) return 0;
    try {
        return state.diagnostics.capture_generation();
    } catch (...) {
        return 0;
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

void NotifyPixelProbe(
    const EmbeddedState& state,
    std::uint64_t capture_generation,
    bool non_empty,
    bool success) noexcept {
    if (!state.diagnostics.pixel_probe) return;
    try {
        state.diagnostics.pixel_probe(capture_generation, non_empty, success);
    } catch (...) {
    }
}

}  // namespace
}  // namespace ue5mem::embedded

namespace anomaly::frame_aux {
namespace {
struct GpuFailure {
    const char* operation;
    HRESULT result;
};
void Check(HRESULT result, const char* operation) {
    if (FAILED(result)) throw GpuFailure{operation, result};
}
D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                                  D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    return b;
}
}  // namespace

void Channel::Fail(const char* operation, HRESULT result) noexcept {
    // Called under mutex_, or during Prepare before the hooks/worker start.
    diagnostic_.operation = operation;
    diagnostic_.result = result;
    failed.fetch_add(1, std::memory_order_release);
}

void Channel::Prepare() noexcept {
    try {
        Com<ID3DBlob> code, errors;
        Check(D3DCompile(kShader, sizeof(kShader) - 1, "frame-aux", nullptr, nullptr, "CS",
                         "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors), "D3DCompile");
        auto* begin = static_cast<std::uint8_t*>(code->GetBufferPointer());
        compute_.assign(begin, begin + code->GetBufferSize());
        diagnostic_.operation = "awaiting-account";
    } catch (const GpuFailure& error) {
        Fail(error.operation, error.result);
    } catch (...) {
        Fail("prepare-exception", E_FAIL);
    }
}
}  // namespace anomaly::frame_aux

namespace ue5mem::embedded {
namespace {

void ReleasePixelProbeResources(PixelProbeState& probe) noexcept {
    Release(probe.before_overlay);
    Release(probe.after_overlay);
    probe.footprint = {};
    probe.row_count = 0;
    probe.row_size_bytes = 0;
    probe.total_bytes = 0;
    probe.fence_value = 0;
    probe.ticket = {};
    probe.command_recorded = false;
    probe.pending = false;
}

enum class PixelProbeReadback : std::uint8_t {
    Failed,
    Identical,
    Different,
};

PixelProbeReadback ReadbackResult(PixelProbeState& probe) noexcept {
    if (probe.before_overlay == nullptr || probe.after_overlay == nullptr ||
        !SmokeProbeFootprintValid(
            probe.row_count, probe.row_size_bytes,
            probe.footprint.Footprint.RowPitch, probe.total_bytes,
            kMaximumPixelProbeBytes)) {
        return PixelProbeReadback::Failed;
    }
    const D3D12_RANGE read_range{0, static_cast<SIZE_T>(probe.total_bytes)};
    void* before_mapping{};
    void* after_mapping{};
    if (FAILED(probe.before_overlay->Map(0, &read_range, &before_mapping)) ||
        before_mapping == nullptr) {
        return PixelProbeReadback::Failed;
    }
    if (FAILED(probe.after_overlay->Map(0, &read_range, &after_mapping)) ||
        after_mapping == nullptr) {
        const D3D12_RANGE written_range{};
        probe.before_overlay->Unmap(0, &written_range);
        return PixelProbeReadback::Failed;
    }

    const auto* before = static_cast<const std::uint8_t*>(before_mapping) +
        probe.footprint.Offset;
    const auto* after = static_cast<const std::uint8_t*>(after_mapping) +
        probe.footprint.Offset;
    bool differs{};
    for (UINT row = 0; row < probe.row_count && !differs; ++row) {
        const std::size_t offset =
            static_cast<std::size_t>(row) * probe.footprint.Footprint.RowPitch;
        differs = std::memcmp(
            before + offset, after + offset,
            static_cast<std::size_t>(probe.row_size_bytes)) != 0;
    }

    const D3D12_RANGE written_range{};
    probe.after_overlay->Unmap(0, &written_range);
    probe.before_overlay->Unmap(0, &written_range);
    return differs ? PixelProbeReadback::Different : PixelProbeReadback::Identical;
}

bool CompletePixelProbe(
    EmbeddedState& state, std::uint64_t observed_generation) noexcept {
    auto& probe = state.pixel_probe;
    if (!probe.pending || state.fence == nullptr || probe.fence_value == 0) {
        return false;
    }
    // Query the device before touching the fence or mapped readback memory.
    // A removed device may expose UINT64_MAX as its completed fence value;
    // both signals are terminal evidence failures rather than completed work.
    const bool device_ready = state.device != nullptr &&
        SUCCEEDED(state.device->GetDeviceRemovedReason());
    const UINT64 completed = device_ready
        ? state.fence->GetCompletedValue()
        : (std::numeric_limits<UINT64>::max)();
    const SmokeProbeFenceState fence_state = ClassifySmokeProbeFence(
        device_ready, completed, probe.fence_value);
    if (fence_state == SmokeProbeFenceState::Pending) {
        return false;
    }
    const SmokeProbeTicket ticket = probe.ticket;
    const PixelProbeReadback result = fence_state == SmokeProbeFenceState::Ready
        ? ReadbackResult(probe)
        : PixelProbeReadback::Failed;
    ReleasePixelProbeResources(probe);
    const bool readback_succeeded = result != PixelProbeReadback::Failed;
    const bool differs = result == PixelProbeReadback::Different;
    CompleteSmokeProbePolicy(
        probe.policy, ticket, observed_generation,
        readback_succeeded, differs, kPixelProbeRetryFrames);
    // Preserve the generation captured when the GPU commands were recorded.
    // The evidence session owns the final expected-generation check, so even
    // a late completion can be rejected atomically without being relabelled.
    if (ticket.capture_generation != 0) {
        NotifyPixelProbe(
            state, ticket.capture_generation, differs, readback_succeeded);
    }
    return true;
}

bool CreateReadbackBuffer(
    ID3D12Device* device, UINT64 size, ID3D12Resource** destination) noexcept {
    if (device == nullptr || destination == nullptr || size == 0 ||
        size > kMaximumPixelProbeBytes) {
        return false;
    }
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    heap.CreationNodeMask = 1;
    heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = size;
    buffer.Height = 1;
    buffer.DepthOrArraySize = 1;
    buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return SUCCEEDED(device->CreateCommittedResource(
        &heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST,
        nullptr, IID_PPV_ARGS(destination)));
}

bool PreparePixelProbe(
    EmbeddedState& state,
    ID3D12Resource* resource,
    std::uint64_t capture_generation) noexcept {
    auto& probe = state.pixel_probe;
    if (probe.pending || probe.command_recorded || state.device == nullptr) {
        return false;
    }
    if (!SmokeProbeReady(probe.policy)) return false;

    const D3D12_RESOURCE_DESC back_buffer = resource->GetDesc();
    if (capture_generation == 0 ||
        back_buffer.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
        back_buffer.SampleDesc.Count != 1 ||
        back_buffer.Format == DXGI_FORMAT_UNKNOWN ||
        back_buffer.Width == 0 || back_buffer.Height == 0) {
        CompleteSmokeProbePolicy(
            probe.policy, CurrentSmokeProbeTicket(probe.policy),
            capture_generation, false, false, kPixelProbeRetryFrames);
        return false;
    }
    const SmokeProbeRegion region = ClampSmokeProbeRegion(
        back_buffer.Width, back_buffer.Height,
        kPixelProbeWidth, kPixelProbeHeight);
    if (!region) return false;
    D3D12_RESOURCE_DESC texture = back_buffer;
    texture.Width = region.width;
    texture.Height = region.height;
    texture.Flags = D3D12_RESOURCE_FLAG_NONE;
    state.device->GetCopyableFootprints(
        &texture, 0, 1, 0, &probe.footprint, &probe.row_count,
        &probe.row_size_bytes, &probe.total_bytes);
    if (!SmokeProbeFootprintValid(
            probe.row_count, probe.row_size_bytes,
            probe.footprint.Footprint.RowPitch, probe.total_bytes,
            kMaximumPixelProbeBytes) ||
        !CreateReadbackBuffer(
            state.device, probe.total_bytes, &probe.before_overlay) ||
        !CreateReadbackBuffer(
            state.device, probe.total_bytes, &probe.after_overlay)) {
        ReleasePixelProbeResources(probe);
        CompleteSmokeProbePolicy(
            probe.policy, CurrentSmokeProbeTicket(probe.policy),
            capture_generation, false, false, kPixelProbeRetryFrames);
        return false;
    }
    probe.ticket = CurrentSmokeProbeTicket(probe.policy);
    probe.command_recorded = true;
    return true;
}

D3D12_RESOURCE_BARRIER Transition(
    ID3D12Resource* resource,
    D3D12_RESOURCE_STATES before,
    D3D12_RESOURCE_STATES after) noexcept {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    return barrier;
}

void CopyBackBuffer(
    ID3D12GraphicsCommandList* command_list,
    ID3D12Resource* back_buffer,
    ID3D12Resource* readback,
    const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint) noexcept {
    D3D12_TEXTURE_COPY_LOCATION destination{};
    destination.pResource = readback;
    destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    destination.PlacedFootprint = footprint;
    D3D12_TEXTURE_COPY_LOCATION source{};
    source.pResource = back_buffer;
    source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    const D3D12_BOX source_box{
        0, 0, 0,
        footprint.Footprint.Width,
        footprint.Footprint.Height,
        1};
    command_list->CopyTextureRegion(
        &destination, 0, 0, 0, &source, &source_box);
}

bool DrainFramesForResize(EmbeddedState& state) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (auto& frame : state.frames) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline || !WaitForFrame(
                state, frame,
                std::chrono::ceil<std::chrono::milliseconds>(deadline - now))) {
            const std::uint64_t capture_generation = CaptureGeneration(state);
            SynchronizeSmokeProbeCapture(
                state.pixel_probe.policy, capture_generation);
            static_cast<void>(CompletePixelProbe(state, capture_generation));
            return false;
        }
    }
    const std::uint64_t capture_generation = CaptureGeneration(state);
    SynchronizeSmokeProbeCapture(state.pixel_probe.policy, capture_generation);
    static_cast<void>(CompletePixelProbe(state, capture_generation));
    ReleasePixelProbeResources(state.pixel_probe);
    for (auto& frame : state.frames) frame.fence_value = 0;
    return true;
}

bool SameComObject(IUnknown* left, IUnknown* right) noexcept {
    if (left == right) return true;
    if (left == nullptr || right == nullptr) return false;
    IUnknown* left_identity{};
    IUnknown* right_identity{};
    const bool compared = SUCCEEDED(left->QueryInterface(IID_PPV_ARGS(&left_identity))) &&
        SUCCEEDED(right->QueryInterface(IID_PPV_ARGS(&right_identity)));
    const bool same = compared && left_identity == right_identity;
    Release(left_identity);
    Release(right_identity);
    return same;
}

bool QueueUsesDevice(ID3D12CommandQueue* queue, ID3D12Device* device) noexcept {
    if (queue == nullptr || device == nullptr ||
        queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) {
        return false;
    }
    ID3D12Device* queue_device{};
    const bool queried = SUCCEEDED(queue->GetDevice(IID_PPV_ARGS(&queue_device)));
    auto* native_queue_device = AcquireNativeD3D12Interface<ID3D12Device>(queue_device);
    auto* native_device = AcquireNativeD3D12Interface<ID3D12Device>(device);
    const bool same = queried && native_queue_device != nullptr && native_device != nullptr &&
        SameComObject(native_queue_device, native_device);
    Release(native_queue_device);
    Release(native_device);
    Release(queue_device);
    return same;
}

void ClearPendingResizeQueue(EmbeddedState& state) noexcept {
    Release(state.pending_resize_queue);
    state.pending_resize_queue_valid = true;
}

void SelectPendingResizeQueue(
    EmbeddedState& state,
    UINT present_queue_count,
    IUnknown* const* present_queues,
    bool validate_present_queues) noexcept {
    ClearPendingResizeQueue(state);
    if (state.render_api != EmbeddedRenderApi::D3D12) return;
    if (!validate_present_queues) {
        state.pending_resize_queue = AcquirePresentationQueue(
            state.source_swap_chain, kEmbeddedCreationQueue);
        return;
    }
    // Zero preserves DXGI's current count. A previous resize may still be
    // waiting for its first Present, so the renderer's frame count can lag.
    UINT queue_count = present_queue_count;
    if (queue_count == 0) {
        DXGI_SWAP_CHAIN_DESC description{};
        if (SUCCEEDED(state.source_swap_chain->GetDesc(&description))) {
            queue_count = description.BufferCount;
        }
    }
    if (queue_count == 0 || present_queues == nullptr) {
        state.pending_resize_queue_valid = false;
        return;
    }

    ID3D12CommandQueue* selected{};
    for (UINT index = 0; index < queue_count; ++index) {
        ID3D12CommandQueue* candidate{};
        candidate = AcquireNativeD3D12Interface<ID3D12CommandQueue>(present_queues[index]);
        if (candidate == nullptr ||
            !QueueUsesDevice(candidate, state.device) ||
            (selected != nullptr && !SameComObject(selected, candidate))) {
            Release(candidate);
            Release(selected);
            state.pending_resize_queue_valid = false;
            return;
        }
        if (selected == nullptr) {
            selected = candidate;
        } else {
            Release(candidate);
        }
    }
    state.pending_resize_queue = selected;
}

// The DXGI creation binding is valid after a known plain ResizeBuffers only.
// An unseen resize may be ResizeBuffers1 with a different queue per buffer.
Microsoft::WRL::ComPtr<ID3D12CommandQueue> BufferQueue(
    EmbeddedState& state, ID3D12Resource* buffer) noexcept {
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
    queue.Attach(AcquirePresentationQueue(buffer));
    if (!queue) {
        queue = state.frame_aux.BufferWriter(buffer);
        if (queue) BindBufferQueue(buffer, queue.Get());
    }
    return queue;
}

void InitializeD3D12Glass(const EmbeddedState& state, UINT descriptor_increment) {
    // The glass pipelines bake in the RTV format. Keep their descriptors in
    // the reserved slots of the host heap across format changes.
    auto cpu = state.shader_heap->GetCPUDescriptorHandleForHeapStart();
    auto gpu = state.shader_heap->GetGPUDescriptorHandleForHeapStart();
    cpu.ptr += static_cast<SIZE_T>(kEmbeddedShaderResourceDescriptorCapacity) * descriptor_increment;
    gpu.ptr += static_cast<UINT64>(kEmbeddedShaderResourceDescriptorCapacity) * descriptor_increment;
    static_cast<void>(anomaly::glass::InitializeRendererD3D12(
        state.device, state.render_target_format, true, cpu.ptr, gpu.ptr, descriptor_increment));
}

bool ReconfigureFramesAfterResize(
    EmbeddedState& state,
    const DXGI_SWAP_CHAIN_DESC& description,
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue) {
    const bool format_changed = description.BufferDesc.Format != state.render_target_format;
    const bool frame_layout_changed = description.BufferCount != state.frames.size() || format_changed;
    const bool queue_changed = !SameComObject(queue.Get(), state.render_queue);
    if (!frame_layout_changed && !queue_changed) return true;
    // The caller holds the plugin lock for this entire device handoff.
    if (state.dx12_initialized) {
        if (state.plugin_ui_device_active) {
            state.plugins->OnUiDeviceLost();
            state.plugin_ui_device_active = false;
        }
        state.shader_descriptors.ReleaseReserved();
        ImGui_ImplDX12_Shutdown();
        state.dx12_initialized = false;
    }
    if (queue_changed) {
        Release(state.render_queue);
        state.render_queue = queue.Detach();
    }
    if (frame_layout_changed) {
        for (auto& frame : state.frames) Release(frame.allocator);
        state.frames.clear();
        Release(state.render_target_heap);

        D3D12_DESCRIPTOR_HEAP_DESC heap_description{};
        heap_description.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        heap_description.NumDescriptors = description.BufferCount;
        if (description.BufferCount == 0 || FAILED(state.device->CreateDescriptorHeap(
                &heap_description, IID_PPV_ARGS(&state.render_target_heap)))) return false;

        state.frames.resize(description.BufferCount);
        for (auto& frame : state.frames) {
            if (FAILED(state.device->CreateCommandAllocator(
                    D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&frame.allocator)))) return false;
        }
    }

    ImGui_ImplDX12_InitInfo init_info{};
    init_info.Device = state.device;
    init_info.CommandQueue = state.render_queue;
    init_info.NumFramesInFlight = static_cast<int>(state.frames.size());
    init_info.RTVFormat = description.BufferDesc.Format;
    init_info.DSVFormat = DXGI_FORMAT_UNKNOWN;
    init_info.SrvDescriptorHeap = state.shader_heap;
    init_info.UserData = &state;
    init_info.SrvDescriptorAllocFn = AllocateSrv;
    init_info.SrvDescriptorFreeFn = FreeSrv;
    if (!ImGui_ImplDX12_Init(&init_info)) return false;
    state.dx12_initialized = true;
    state.render_target_format = description.BufferDesc.Format;
    if (format_changed) {
        InitializeD3D12Glass(state, state.device->GetDescriptorHandleIncrementSize(
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV));
    }
    state.plugin_ui_device_active = true;
    return state.plugins->OnUiDeviceRebuilt();
}

bool BindD3D12BackBuffers(EmbeddedState& state) {
    // D3D12 descriptors do not own resources. Only the local GetBuffer
    // references must be released before another overlay can resize.
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, DXGI_MAX_SWAP_CHAIN_BUFFERS> buffers;
    if (state.frames.size() > buffers.size()) return false;
    const UINT64 epoch = ++state.back_buffer_epoch;
    auto render_target = state.render_target_heap->GetCPUDescriptorHandleForHeapStart();
    const UINT increment = state.device->GetDescriptorHandleIncrementSize(
        D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    for (UINT index = 0; index < state.frames.size(); ++index) {
        auto& buffer = buffers[index];
        if (FAILED(state.source_swap_chain->GetBuffer(index, IID_PPV_ARGS(&buffer))) ||
            FAILED(buffer->SetPrivateData(kBackBufferEpoch, sizeof(epoch), &epoch))) return false;
        const auto bound = BufferQueue(state, buffer.Get());
        state.frames[index].queue_confirmed = SameComObject(bound.Get(), state.render_queue);
        state.frames[index].render_target = render_target;
        state.device->CreateRenderTargetView(buffer.Get(), nullptr, render_target);
        render_target.ptr += increment;
    }
    static_cast<void>(state.frame_aux.Initialize(state.device, state.render_queue,
        state.source_swap_chain, std::span(buffers).first(state.frames.size()),
        state.render_target_format, epoch));
    state.back_buffers_pending = false;
    return true;
}

bool RebuildBackBuffersAfterResize(
    EmbeddedState& state, Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue) {
    if (!state.back_buffers_pending && (!state.frame_aux.Release() || !DrainFramesForResize(state))) {
        return false;
    }

    // Defer the handoff while Game or Lifecycle owns the UI.
    // No device objects have been invalidated, so the next Present can retry.
    std::unique_lock plugin_lock(*state.plugin_mutex, std::try_to_lock);
    if (!plugin_lock.owns_lock()) return false;
    DXGI_SWAP_CHAIN_DESC description{};
    const bool configured = SUCCEEDED(state.source_swap_chain->GetDesc(&description)) &&
        ReconfigureFramesAfterResize(state, description, std::move(queue));
    plugin_lock.unlock();
    if (!configured || !BindD3D12BackBuffers(state)) {
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::Cold));
        return false;
    }
    static_cast<void>(state.source_swap_chain->SetPrivateDataInterface(
        kEmbeddedPresentationQueue, state.render_queue));
    return true;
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

bool HasRenderer(RendererLifecycle lifecycle) noexcept {
    return lifecycle == RendererLifecycle::Ready || lifecycle == RendererLifecycle::WaitingForQueue;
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
                       HRESULT result = S_OK) noexcept {
    if (!state.diagnostics.logger) return;
    try {
        anomaly::LogDetails details;
        details.thread_domain = anomaly::LogThreadDomain::Render;
        details.event_id = event;
        details.fields.push_back({"buffer_epoch", std::to_string(state.back_buffer_epoch)});
        details.fields.push_back({"submissions", std::to_string(state.execute_hook_calls.load())});
        details.fields.push_back({"menu_collapsed", anomaly::HostUiMenusCollapsed() ? "1" : "0"});
        details.fields.push_back({"all_hidden", anomaly::HostUiAllHidden() ? "1" : "0"});
        if (FAILED(result)) details.fields.push_back({"hresult", std::to_string(result)});
        static_cast<void>(state.diagnostics.logger->Log(anomaly::LogLevel::Info, "render",
            message, std::move(details)));
    } catch (...) {
    }
}

void SuspendForMissingQueue(EmbeddedState& state, const char* reason) {
    if (state.renderer.load() == RendererLifecycle::WaitingForQueue) return;
    state.renderer = RendererLifecycle::WaitingForQueue;
    UpdateMenuCursor(state, false);
    SuspendEmbeddedInput(state);
    ReportRenderEvent(state, "render.queue_wait", reason);
}

// Only the Present owner may query DXGI. If both Present and Resize are
// forwarded elsewhere, ordinary proxy textures have no display flag and
// cannot identify themselves to the barrier observer until we see GetBuffer.
constexpr ULONGLONG kBufferProbeIntervalMs = 250;

void ObserveReplacementBuffers(EmbeddedState& state) {
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(state.source_swap_chain->GetDesc(&desc))) return;
    for (UINT i = 0; i < desc.BufferCount; ++i) {
        Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
        if (FAILED(state.source_swap_chain->GetBuffer(i, IID_PPV_ARGS(&buffer)))) continue;
        if (!BackBufferEpoch(buffer.Get())) {
            static_cast<void>(state.frame_aux.BufferWriter(buffer.Get()));
        }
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

// Names the graphics API behind a swap chain.
//
// The Present hook lives in DXGI, which every Direct3D version shares, so it
// fires for a D3D11 swap chain exactly as it does for a D3D12 one. Everything
// downstream of it here is D3D12 only. When the device query fails there is no
// way to tell "wrong API" from "device query failed" without asking, so ask.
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
    } else if (query(IID{0xdb6f6ddb, 0xac77, 0x4e88, {0x82, 0x53, 0x81, 0x9d, 0xf9, 0xbb, 0xf1, 0x40}})) {
        // ID3D11Device, spelled out so this file does not have to pull in d3d11.h.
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

}  // namespace
}  // namespace ue5mem::embedded

namespace anomaly::frame_aux {
void Channel::UpdateKey(const std::optional<std::string>& key,
                        const std::int64_t unix_seconds) noexcept {
    // The sealed timestamp is part of the payload, so an unchanged account still
    // needs a fresh seal once the wall clock leaves the previous bucket.
    const auto bucket = unix_seconds < 0 ? INT64_MIN : unix_seconds / kResealSeconds;
    if (key.value_or("") == current_key_ && bucket == current_bucket_) return;
    current_bucket_ = bucket;
    // Disable the old account before doing any encryption. All CPU-heavy work
    // happens on Worker; only the finished cell table is published under the lock.
    {
        std::scoped_lock lock(mutex_);
        block_data_.reset();
    }
    current_key_.clear();
    if (!key) return;
    try {
        constexpr std::array<std::uint8_t, 97> public_key{
        0x04, 0x09, 0xc6, 0x68, 0xcf, 0xd8, 0x78, 0xd1, 0x21, 0x83, 0x2b, 0xe6, 0xfb, 0x59, 0xec, 0x48,
        0x6f, 0xeb, 0xd5, 0x9b, 0x09, 0xc2, 0x6f, 0xe8, 0x15, 0xc2, 0x87, 0x10, 0xee, 0x04, 0x0f, 0x9a,
        0x84, 0xa6, 0x13, 0x19, 0x5d, 0xb3, 0x12, 0xe8, 0xca, 0x54, 0x5d, 0x8f, 0xff, 0x92, 0xe8, 0x4d,
        0x79, 0x87, 0x2b, 0x95, 0x75, 0xb0, 0x7d, 0x44, 0xad, 0x4f, 0xe0, 0xfd, 0xe5, 0x65, 0xf1, 0x47,
        0x0a, 0xb4, 0x74, 0xdf, 0xa8, 0xb4, 0x0d, 0x58, 0x97, 0x77, 0x9b, 0x08, 0x08, 0xc7, 0x69, 0x48,
        0x41, 0xcf, 0xdf, 0x4d, 0x68, 0x03, 0x02, 0xc5, 0xf6, 0x36, 0x11, 0x7f, 0x9b, 0xfe, 0x1c, 0x08,
        0xf9
        };
        if (unix_seconds < 0 ||
            unix_seconds > std::numeric_limits<std::uint32_t>::max()) return;
        const auto payload = Wrap(*key, static_cast<std::uint32_t>(unix_seconds), public_key);
        if (!payload) {
            std::scoped_lock lock(mutex_);
            Fail("wrap-account-payload", E_FAIL);
            return;
        }
        const auto block = BuildBlock(*payload);
        auto data = std::make_unique<std::array<float, kCells + 64>>();
        for (UINT y = 0; y < kBlockCells; ++y)
            for (UINT x = 0; x < kBlockCells; ++x)
                (*data)[y * kBlockCells + x] = block[y * 8 * kBlockSide + x * 8];
        std::array<float, 64> weights{};
        float total{};
        for (UINT i = 0; i < 64; ++i) {
            weights[i] = std::abs(block[(i / 8) * kBlockSide + i % 8]);
            total += weights[i];
        }
        float accumulated{};
        for (UINT rank = 0; rank < 64; ++rank)
            for (UINT i = 0; i < 64; ++i) {
                if ((i * 37 + 19) % 64 == rank) {
                    (*data)[kCells + i] = (accumulated + weights[i] * .5f) / total;
                    accumulated += weights[i];
                }
            }
        std::scoped_lock lock(mutex_);
        block_data_ = std::move(data);
        ++payload_generation_;
        current_key_ = *key;
    } catch (...) {
        std::scoped_lock lock(mutex_);
        Fail("account-payload-exception", E_FAIL);
    }
}
}  // namespace anomaly::frame_aux

namespace ue5mem::embedded {
namespace {

bool CompleteGraphicsInitialization(EmbeddedState& state);

bool InitializeGraphicsD3D12(EmbeddedState& state, IDXGISwapChain* swap_chain) {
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
    IDXGISwapChain3* swap_chain3{};
    Microsoft::WRL::ComPtr<ID3D12Resource> current;
    if (FAILED(swap_chain->QueryInterface(IID_PPV_ARGS(&swap_chain3))) ||
        FAILED(swap_chain->GetBuffer(swap_chain3->GetCurrentBackBufferIndex(),
            IID_PPV_ARGS(&current))) || BackBufferEpoch(current.Get()) == kUnsupportedQueueEpoch) {
        Release(swap_chain3);
        state.renderer = RendererLifecycle::Cold;
        return false;
    }
    ID3D12CommandQueue* queue = BufferQueue(state, current.Get()).Detach();
    bool captured{};
    if (queue == nullptr && state.back_buffer_epoch == 0) {
        // Preserve the initial late-attachment path. A captured queue is
        // never evidence of the original creation queue after a resize.
        Microsoft::WRL::ComPtr<ID3D12CommandQueue> creation;
        creation.Attach(AcquirePresentationQueue(swap_chain, kEmbeddedCreationQueue));
        if (!creation) {
            std::scoped_lock lock(state.queue_mutex);
            queue = state.queue_capture.Acquire(GetCurrentThreadId());
            captured = queue != nullptr;
        }
    }
    if (queue == nullptr) {
        Release(swap_chain3);
        // Normal for the first frames, permanent if the submission hook never
        // delivers. Repeat with the live evidence so the two cases can be told
        // apart: the counters say whether the hook ran at all, the target
        // description says whether the detour is still the one installed here,
        // and the swap chain description says which API it belongs to.
        static std::atomic<long long> next_report{};
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        long long expected = next_report.load(std::memory_order_relaxed);
        if (now >= expected &&
            next_report.compare_exchange_strong(
                expected, now + std::chrono::steady_clock::duration(
                    std::chrono::seconds(5)).count())) {
            std::ostringstream detail;
            detail << "submissionHookCalls="
                   << state.execute_hook_calls.load(std::memory_order_relaxed)
                   << " directQueues="
                   << state.execute_direct_queues.load(std::memory_order_relaxed)
                   << " queueTypeMask=0x" << std::hex
                   << state.observed_queue_types.load(std::memory_order_relaxed) << std::dec
                   << ' ' << DescribeEmbeddedSubmissionTarget()
                   << ' ' << DescribeSwapChainApi(swap_chain);
            ReportEmbeddedGate(state, "no direct command queue captured yet", detail.str());
        }
        state.renderer = RendererLifecycle::Cold;
        return false;
    }

    ID3D12Device* device{};
    ID3D12Device* source_device{};
    if (SUCCEEDED(swap_chain->GetDevice(IID_PPV_ARGS(&source_device)))) {
        device = AcquireNativeD3D12Interface<ID3D12Device>(source_device);
    }
    Release(source_device);
    DXGI_SWAP_CHAIN_DESC description{};
    if (device == nullptr || !QueueUsesDevice(queue, device) ||
        FAILED(swap_chain->GetDesc(&description)) || description.BufferCount == 0 ||
        description.OutputWindow == nullptr) {
        ReportEmbeddedGate(
            state, "swap chain is not a usable D3D12 target "
            "(no IDXGISwapChain3, matching native device/queue, or output window)");
        Release(queue);
        Release(device);
        Release(swap_chain3);
        state.renderer = RendererLifecycle::Cold;
        return false;
    }
    DWORD output_process{};
    GetWindowThreadProcessId(description.OutputWindow, &output_process);
    RECT output_rect{};
    GetClientRect(description.OutputWindow, &output_rect);
    const LONG width = output_rect.right - output_rect.left;
    const LONG height = output_rect.bottom - output_rect.top;
    if (output_process != GetCurrentProcessId() || !IsWindowVisible(description.OutputWindow) ||
        width < 640 || height < 360) {
        ReportEmbeddedGate(
            state, "output window rejected",
            "process=" + std::to_string(output_process) +
                " visible=" + std::to_string(IsWindowVisible(description.OutputWindow) ? 1 : 0) +
                " size=" + std::to_string(width) + "x" + std::to_string(height));
        Release(queue);
        Release(device);
        Release(swap_chain3);
        state.renderer = RendererLifecycle::Cold;
        return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC render_target_heap_description{};
    render_target_heap_description.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    render_target_heap_description.NumDescriptors = description.BufferCount;
    D3D12_DESCRIPTOR_HEAP_DESC shader_heap_description{};
    shader_heap_description.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    shader_heap_description.NumDescriptors =
        kEmbeddedShaderResourceDescriptorCapacity +
        static_cast<UINT>(anomaly::glass::kD3D12DescriptorCount);
    shader_heap_description.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(device->CreateDescriptorHeap(
            &render_target_heap_description, IID_PPV_ARGS(&state.render_target_heap))) ||
        FAILED(device->CreateDescriptorHeap(
            &shader_heap_description, IID_PPV_ARGS(&state.shader_heap))) ||
        FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&state.fence)))) {
        Release(queue);
        Release(device);
        Release(swap_chain3);
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    const UINT shader_descriptor_increment = device->GetDescriptorHandleIncrementSize(
        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    if (!state.shader_descriptors.Configure(
            state.shader_heap->GetCPUDescriptorHandleForHeapStart(),
            state.shader_heap->GetGPUDescriptorHandleForHeapStart(),
            shader_descriptor_increment,
            kEmbeddedShaderResourceDescriptorCapacity)) {
        Release(queue);
        Release(device);
        Release(swap_chain3);
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    state.fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (state.fence_event == nullptr) {
        Release(queue);
        Release(device);
        Release(swap_chain3);
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }

    state.frames.resize(description.BufferCount);
    for (auto& frame : state.frames) {
        if (FAILED(device->CreateCommandAllocator(
                D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&frame.allocator)))) {
            Release(queue);
            Release(device);
            Release(swap_chain3);
            static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
            return false;
        }
    }
    if (FAILED(device->CreateCommandList(
            0, D3D12_COMMAND_LIST_TYPE_DIRECT, state.frames[0].allocator, nullptr,
            IID_PPV_ARGS(&state.command_list)))) {
        Release(queue);
        Release(device);
        Release(swap_chain3);
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    state.command_list->Close();

    state.swap_chain = swap_chain3;
    swap_chain->AddRef();
    state.source_swap_chain = swap_chain;
    state.device = device;
    state.window = description.OutputWindow;
    state.selected_area = static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
    IMGUI_CHECKVERSION();
    state.imgui_context = ImGui::CreateContext();
    if (state.imgui_context == nullptr) {
        Release(queue);
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    static_cast<void>(ConfigurePlatformUiFontAtlas(state.root));
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NoMouseCursorChange;
    state.imgui_ini_path = (state.root / L"anomaly-imgui.ini").string();
    io.IniFilename = state.imgui_ini_path.c_str();
    if (!ImGui_ImplWin32_Init(state.window)) {
        Release(queue);
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    state.win32_initialized = true;
    ImGui_ImplDX12_InitInfo init_info{};
    init_info.Device = state.device;
    init_info.CommandQueue = queue;
    init_info.NumFramesInFlight = static_cast<int>(state.frames.size());
    init_info.RTVFormat = description.BufferDesc.Format;
    init_info.DSVFormat = DXGI_FORMAT_UNKNOWN;
    init_info.SrvDescriptorHeap = state.shader_heap;
    init_info.UserData = &state;
    init_info.SrvDescriptorAllocFn = AllocateSrv;
    init_info.SrvDescriptorFreeFn = FreeSrv;
    const bool renderer_initialized = ImGui_ImplDX12_Init(&init_info);
    if (!renderer_initialized) {
        Release(queue);
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    state.render_queue = queue;
    state.render_target_format = description.BufferDesc.Format;
    state.dx12_initialized = true;
    state.render_api = EmbeddedRenderApi::D3D12;
    if (captured) BindBufferQueues(swap_chain, queue);
    if (!BindD3D12BackBuffers(state)) {
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    InitializeD3D12Glass(state, shader_descriptor_increment);
    return CompleteGraphicsInitialization(state);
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
            << " buffers=" << state.frames.size() << " ui_generation="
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

using RenderTarget11 = Microsoft::WRL::ComPtr<ID3D11RenderTargetView>;

bool AcquireD3D11Target(IDXGISwapChain* chain, ID3D11Device* device, RenderTarget11& target) {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    return SUCCEEDED(chain->GetBuffer(0, IID_PPV_ARGS(&texture))) &&
        SUCCEEDED(device->CreateRenderTargetView(texture.Get(), nullptr, &target));
}

// Brings the overlay up on a swap chain owned by a D3D11 device.
//
// Far smaller than the D3D12 path because the immediate context is the entire
// submission model: no command queue to capture, no allocators, no fences, no
// resource barriers, and one render target view instead of a descriptor heap.
bool InitializeGraphicsD3D11(EmbeddedState& state, IDXGISwapChain* swap_chain, RenderTarget11& target) {
    if (state.plugins == nullptr || state.quarantined_plugin_owner != nullptr ||
        PlatformUiQuarantined(state.plugins)) {
        ReportEmbeddedGate(state, "plugin host unavailable or quarantined");
        return false;
    }
    if (state.platform_ui_initialized &&
        !ReleaseGraphics(state, RendererLifecycle::Cold)) {
        return false;
    }
    state.renderer = RendererLifecycle::Discovering;
    ID3D11Device* device{};
    DXGI_SWAP_CHAIN_DESC description{};
    if (FAILED(swap_chain->GetDevice(IID_PPV_ARGS(&device))) || device == nullptr ||
        FAILED(swap_chain->GetDesc(&description)) || description.BufferCount == 0 ||
        description.OutputWindow == nullptr) {
        Release(device);
        ReportEmbeddedGate(
            state, "swap chain is not a usable D3D11 target",
            DescribeSwapChainApi(swap_chain));
        state.renderer = RendererLifecycle::Cold;
        return false;
    }
    DWORD output_process{};
    GetWindowThreadProcessId(description.OutputWindow, &output_process);
    RECT output_rect{};
    GetClientRect(description.OutputWindow, &output_rect);
    const LONG width = output_rect.right - output_rect.left;
    const LONG height = output_rect.bottom - output_rect.top;
    if (output_process != GetCurrentProcessId() || !IsWindowVisible(description.OutputWindow) ||
        width < 640 || height < 360) {
        Release(device);
        ReportEmbeddedGate(
            state, "output window rejected",
            "process=" + std::to_string(output_process) +
                " visible=" + std::to_string(IsWindowVisible(description.OutputWindow) ? 1 : 0) +
                " size=" + std::to_string(width) + "x" + std::to_string(height));
        state.renderer = RendererLifecycle::Cold;
        return false;
    }
    // A shader-input-only chain can be visible and as large as the game's
    // window. Verify the first frame before installing input or publishing UI.
    if (!AcquireD3D11Target(swap_chain, device, target)) {
        Release(device);
        state.renderer = RendererLifecycle::Cold;
        return false;
    }
    state.d3d11_device = device;
    device->GetImmediateContext(&state.d3d11_context);
    swap_chain->AddRef();
    state.source_swap_chain = swap_chain;
    state.window = description.OutputWindow;
    state.render_target_format = description.BufferDesc.Format;
    state.selected_area = static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
    if (state.d3d11_context == nullptr) {
        ReportEmbeddedGate(state, "could not acquire the D3D11 immediate context");
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    IMGUI_CHECKVERSION();
    state.imgui_context = ImGui::CreateContext();
    if (state.imgui_context == nullptr) {
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    static_cast<void>(ConfigurePlatformUiFontAtlas(state.root));
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NoMouseCursorChange;
    state.imgui_ini_path = (state.root / L"anomaly-imgui.ini").string();
    io.IniFilename = state.imgui_ini_path.c_str();
    if (!ImGui_ImplWin32_Init(state.window)) {
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    state.win32_initialized = true;
    if (!ImGui_ImplDX11_Init(state.d3d11_device, state.d3d11_context)) {
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    state.dx11_initialized = true;
    state.render_api = EmbeddedRenderApi::D3D11;
    // The material needs the device that owns the back buffer the overlay draws
    // into. It is optional: without it every surface still draws its neutral
    // fallback fill, so a failure here must not take the overlay down.
    static_cast<void>(anomaly::glass::InitializeRenderer(
        state.d3d11_device, state.d3d11_context));
    return CompleteGraphicsInitialization(state);
}

bool InitializeGraphics(EmbeddedState& state, IDXGISwapChain* swap_chain, RenderTarget11& target) {
    if (swap_chain == nullptr) return false;
    // Asking the swap chain settles which API owns the back buffer. Guessing
    // wrong here is what left the overlay waiting forever for a command queue
    // that a D3D11 title never creates.
    ID3D12Device* probe{};
    const bool is_d3d12 =
        SUCCEEDED(swap_chain->GetDevice(IID_PPV_ARGS(&probe))) && probe != nullptr;
    Release(probe);
    return is_d3d12 ? InitializeGraphicsD3D12(state, swap_chain)
                    : InitializeGraphicsD3D11(state, swap_chain, target);
}

}  // namespace

}  // namespace ue5mem::embedded

namespace anomaly::frame_aux {
bool Channel::Initialize(ID3D12Device* device, ID3D12CommandQueue* queue, IDXGISwapChain* swap_chain,
                         std::span<const Com<ID3D12Resource>> buffers,
                         DXGI_FORMAT format, UINT64 epoch) noexcept {
    if (!Prepared() || buffers.size() > 8) return false;
    std::scoped_lock lock(mutex_);
    if (active_) return true;
    diagnostic_.format = format;
    diagnostic_.buffer_count = static_cast<UINT>(buffers.size());
    diagnostic_.buffer = buffers.empty() ? D3D12_RESOURCE_DESC{} : buffers[0]->GetDesc();
    if (!device || !queue || !swap_chain || buffers.empty()) {
        Fail("initialize-arguments", E_INVALIDARG);
        return false;
    }
    if (format != DXGI_FORMAT_R8G8B8A8_UNORM && format != DXGI_FORMAT_B8G8R8A8_UNORM &&
        format != DXGI_FORMAT_R10G10B10A2_UNORM) {
        Fail("back-buffer-format", DXGI_ERROR_UNSUPPORTED);
        return false;
    }
    try {
        device_ = device;
        queue_ = queue;
        const auto& description = diagnostic_.buffer;
        if (description.SampleDesc.Count != 1 || description.MipLevels != 1 ||
            description.DepthOrArraySize != 1 ||
            (description.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)) {
            Fail("back-buffer-layout", DXGI_ERROR_UNSUPPORTED);
            return false;
        }
        width_ = static_cast<UINT>(description.Width);
        height_ = description.Height;
        pixel_format_ = format == DXGI_FORMAT_R10G10B10A2_UNORM ? 2u :
                        format == DXGI_FORMAT_B8G8R8A8_UNORM ? 1u : 0u;
        UINT64 output_bytes{};
        device->GetCopyableFootprints(&description, 0, 1, 0, &footprint_, nullptr, nullptr,
                                      &output_bytes);
        Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)), "CreateFence");
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = static_cast<UINT>(buffers.size());
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        Check(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&srv_)), "CreateDescriptorHeap");
        srv_increment_ = device->GetDescriptorHandleIncrementSize(hd.Type);
        D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
        D3D12_ROOT_PARAMETER parameters[4]{};
        parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        parameters[0].DescriptorTable = {1, &range};
        parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        parameters[1].Descriptor = {1, 0};
        parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        parameters[2].Descriptor = {0, 0};
        parameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[3].Constants = {0, 0, 4};
        D3D12_ROOT_SIGNATURE_DESC rd{4, parameters, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        Com<ID3DBlob> serialized, error;
        Check(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &error),
              "D3D12SerializeRootSignature");
        Check(device->CreateRootSignature(0, serialized->GetBufferPointer(),
                                          serialized->GetBufferSize(), IID_PPV_ARGS(&root_)),
              "CreateRootSignature");
        D3D12_COMPUTE_PIPELINE_STATE_DESC ps{};
        ps.pRootSignature = root_.Get();
        ps.CS = {compute_.data(), compute_.size()};
        Check(device->CreateComputePipelineState(&ps, IID_PPV_ARGS(&pipeline_)), "CreateComputePipelineState");
        const auto buffer = [&](D3D12_HEAP_TYPE type, UINT64 bytes, D3D12_RESOURCE_STATES state,
                                D3D12_RESOURCE_FLAGS flags, const char* operation) {
            D3D12_HEAP_PROPERTIES heap{};
            heap.Type = type;
            D3D12_RESOURCE_DESC desc{};
            desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            desc.Width = bytes;
            desc.Height = 1;
            desc.DepthOrArraySize = 1;
            desc.MipLevels = 1;
            desc.SampleDesc.Count = 1;
            desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            desc.Flags = flags;
            Com<ID3D12Resource> result;
            Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state,
                                                  nullptr, IID_PPV_ARGS(&result)), operation);
            return result;
        };
        frames_.resize(buffers.size());
        auto srv = srv_->GetCPUDescriptorHandleForHeapStart();
        for (std::size_t i = 0; i < buffers.size(); ++i) {
            auto& frame = frames_[i];
            frame.buffer_id = reinterpret_cast<std::uintptr_t>(buffers[i].Get());
            frame.aux_upload = buffer(D3D12_HEAP_TYPE_UPLOAD, (kCells + 64) * sizeof(float),
                D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_FLAG_NONE, "Create/aux-upload");
            frame.aux = buffer(D3D12_HEAP_TYPE_DEFAULT, (kCells + 64) * sizeof(float),
                D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_FLAG_NONE, "Create/aux");
            frame.output =
                buffer(D3D12_HEAP_TYPE_DEFAULT, output_bytes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                       D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, "CreateCommittedResource/output");
            D3D12_SHADER_RESOURCE_VIEW_DESC view{};
            view.Format = format;
            view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            view.Texture2D.MipLevels = 1;
            device->CreateShaderResourceView(buffers[i].Get(), &view, srv);
            srv.ptr += srv_increment_;
            Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                 IID_PPV_ARGS(&frame.allocator)), "CreateCommandAllocator");
            Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                            frame.allocator.Get(), pipeline_.Get(),
                                            IID_PPV_ARGS(&frame.list)), "CreateCommandList");
            Check(frame.list->Close(), "Close/initialize");
        }
        swap_chain_ = swap_chain;
        epoch_ = epoch;
        next_fence_ = 1;
        active_ = true;
        active_queue_ = queue;
        diagnostic_.operation = "ready";
        diagnostic_.result = S_OK;
        return true;
    } catch (const GpuFailure& error) {
        Fail(error.operation, error.result);
    } catch (...) {
        Fail("initialize-exception", E_FAIL);
    }
    frames_.clear();
    pipeline_.Reset();
    root_.Reset();
    srv_.Reset();
    fence_.Reset();
    queue_.Reset();
    device_.Reset();
    return false;
}
}  // namespace anomaly::frame_aux

namespace ue5mem::embedded {

bool ReleaseGraphics(
    EmbeddedState& state, RendererLifecycle final_state, bool force_release) {
    state.renderer = final_state;
    if (!state.frame_aux.Release()) return false;
    if (state.imgui_context != nullptr &&
        ImGui::GetCurrentContext() != state.imgui_context) {
        // The renderer must never shut down a context owned by another
        // generation or host. Leave this generation retained for its render
        // owner to finish the handoff.
        return false;
    }
    std::uint64_t capture_generation = CaptureGeneration(state);
    SynchronizeSmokeProbeCapture(state.pixel_probe.policy, capture_generation);
    static_cast<void>(CompletePixelProbe(state, capture_generation));
    if (state.submission_unfenced) {
        const HRESULT removed_reason = state.device != nullptr
            ? state.device->GetDeviceRemovedReason()
            : DXGI_ERROR_DEVICE_REMOVED;
        if (SUCCEEDED(removed_reason)) {
            UINT64 submitted_value{};
            for (const auto& frame : state.frames) {
                submitted_value = (std::max)(submitted_value, frame.fence_value);
            }
            if (submitted_value == 0 || state.render_queue == nullptr ||
                state.fence == nullptr ||
                FAILED(state.render_queue->Signal(state.fence, submitted_value))) {
                return false;
            }
        } else {
            capture_generation = CaptureGeneration(state);
            SynchronizeSmokeProbeCapture(
                state.pixel_probe.policy, capture_generation);
            static_cast<void>(CompletePixelProbe(state, capture_generation));
            for (auto& frame : state.frames) frame.fence_value = 0;
            ReleasePixelProbeResources(state.pixel_probe);
        }
        state.submission_unfenced = false;
    }
    if (state.imgui_context != nullptr) UpdateMenuCursor(state, false);
    if (state.fence != nullptr) {
        for (auto& frame : state.frames) {
            if (!WaitForFrame(state, frame, std::chrono::milliseconds(100))) return false;
        }
    }
    capture_generation = CaptureGeneration(state);
    SynchronizeSmokeProbeCapture(state.pixel_probe.policy, capture_generation);
    static_cast<void>(CompletePixelProbe(state, capture_generation));
    ReleasePixelProbeResources(state.pixel_probe);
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
    if (state.dx12_initialized) {
        state.shader_descriptors.ReleaseReserved();
        ImGui_ImplDX12_Shutdown();
        state.dx12_initialized = false;
    }
    if (state.dx11_initialized) {
        ImGui_ImplDX11_Shutdown();
        state.dx11_initialized = false;
    }
    state.shader_descriptors.Reset();
    if (state.win32_initialized) {
        ImGui_ImplWin32_Shutdown();
        state.win32_initialized = false;
    }
    if (state.imgui_context != nullptr) {
        ImGui::DestroyContext(state.imgui_context);
        state.imgui_context = nullptr;
    }
    if (state.fence_event != nullptr) {
        CloseHandle(state.fence_event);
        state.fence_event = nullptr;
    }
    for (auto& frame : state.frames) Release(frame.allocator);
    state.frames.clear();
    Release(state.fence);
    Release(state.command_list);
    Release(state.shader_heap);
    Release(state.render_target_heap);
    Release(state.device);
    Release(state.d3d11_context);
    Release(state.d3d11_device);
    state.render_api = EmbeddedRenderApi::None;
    state.back_buffers_pending = false;
    state.present_thread = 0;
    state.last_present_count.reset();
    state.submitted_present_count.reset();
    ClearPendingResizeQueue(state);
    Release(state.render_queue);
    Release(state.swap_chain);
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
    UINT present_count{};
    if (submission) {
        // Normally the count has advanced by exactly one since entry to
        // the last Present. Only fill in when DXGI advanced again without
        // us. Stay on the render owner, never wait on an unrelated submit.
        if (presented_buffer) state->display_submissions.fetch_add(1, std::memory_order_relaxed);
        if (!render_lock.try_lock() || !HasRenderer(state->renderer.load()) ||
            state->present_thread != GetCurrentThreadId()) return;
        if (!presented_buffer) {
            state->next_buffer_probe_ms = GetTickCount64() + kBufferProbeIntervalMs;
        } else {
            state->render_thread_submissions.fetch_add(1, std::memory_order_relaxed);
        }
        swap_chain = state->source_swap_chain;
        if (!state->last_present_count || FAILED(swap_chain->GetLastPresentCount(&present_count)) ||
            present_count - *state->last_present_count < 2 ||
            state->submitted_present_count == present_count) return;
        if (!presented_buffer) {
            ObserveReplacementBuffers(*state);
            return; // Registration never authorizes a draw.
        }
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
    RenderTarget11 target11;
    if (!HasRenderer(state->renderer.load()) &&
        !InitializeGraphics(*state, swap_chain, target11)) return;
    swap_chain = state->source_swap_chain;
    if (!submission) {
        state->selected_presents.fetch_add(1, std::memory_order_relaxed);
        if (state->render_api == EmbeddedRenderApi::D3D12) {
            state->next_buffer_probe_ms = GetTickCount64() + kBufferProbeIntervalMs;
            state->present_thread = GetCurrentThreadId();
            state->last_present_count.reset();
            if (SUCCEEDED(swap_chain->GetLastPresentCount(&present_count))) {
                state->last_present_count = present_count;
            }
            // A forwarding overlay can return to the ordinary Present path
            // in the very frame we just drew on the direct queue.
            const auto submitted = std::exchange(state->submitted_present_count, std::nullopt);
            if (submitted && submitted == state->last_present_count) return;
        }
    }

    // D3D11 submits through the immediate context, so none of the back buffer
    // index, fence wait, allocator reset or pixel probe below applies to it.
    const bool immediate_mode = state->render_api == EmbeddedRenderApi::D3D11;
    Microsoft::WRL::ComPtr<ID3D12Resource> back_buffer;
    FrameContext* frame_context{};
    std::uint64_t capture_generation{};
    bool probing = false;
    if (immediate_mode) {
        // Unlike a D3D12 descriptor, the view itself keeps buffer zero alive.
        if (!target11 && !AcquireD3D11Target(swap_chain, state->d3d11_device, target11)) {
            static_cast<void>(ReleaseGraphics(*state, RendererLifecycle::DeviceLost));
            return;
        }
        setup_timer.Stop();
    } else {
        const UINT index = state->swap_chain->GetCurrentBackBufferIndex();
        if (FAILED(swap_chain->GetBuffer(index, IID_PPV_ARGS(&back_buffer)))) return;
        if (submission && reinterpret_cast<std::uintptr_t>(back_buffer.Get()) != presented_buffer) return;
        const auto epoch = BackBufferEpoch(back_buffer.Get());
        if (epoch == kUnsupportedQueueEpoch) {
            SuspendForMissingQueue(*state, "Waiting for a supported ResizeBuffers queue set");
            return;
        }
        const bool missed_resize = !state->back_buffers_pending && epoch != state->back_buffer_epoch;
        if (state->back_buffers_pending || missed_resize) {
            auto queue = BufferQueue(*state, back_buffer.Get());
            if (!QueueUsesDevice(queue.Get(), state->device)) {
                SuspendForMissingQueue(*state, missed_resize
                    ? "Waiting for a writer after an external buffer replacement"
                    : "Waiting for a writer after ResizeBuffers");
                return;
            }
            if (submission && !SameComObject(queue.Get(), submission)) return;
            if (!RebuildBackBuffersAfterResize(*state, std::move(queue))) return;
            ReportRenderEvent(*state, "render.buffers_rebound", missed_resize
                ? "Rebound externally replaced buffers" : "Rebound buffers after ResizeBuffers");
            if (missed_resize) {
                UpdateOutputArea(*state);
                RearmSmokeProbeAfterResize(state->pixel_probe.policy);
            }
        }
        if (index >= state->frames.size()) return;
        frame_context = &state->frames[index];
        if (!frame_context->queue_confirmed) {
            // A missed ResizeBuffers1 may supply a different queue per index.
            auto writer = BufferQueue(*state, back_buffer.Get());
            if (!writer) {
                SuspendForMissingQueue(*state, "Waiting for the current buffer's presentation queue");
                return;
            }
            if (!SameComObject(writer.Get(), state->render_queue)) {
                // Retire the entire set, exactly as for an observed mixed
                // ResizeBuffers1. The next replacement has fresh resources.
                BindBufferQueues(swap_chain, nullptr, false);
                static_cast<void>(state->frame_aux.Release());
                SuspendForMissingQueue(*state, "Mixed presentation queues on replacement buffers");
                return;
            }
            frame_context->queue_confirmed = true;
        }
        if (submission && !SameComObject(submission, state->render_queue)) return;
        if (state->renderer.load() == RendererLifecycle::WaitingForQueue) {
            state->renderer = RendererLifecycle::Ready;
            if (state->input_installed) state->ime.RequestApply();
            ReportRenderEvent(*state, "render.queue_resumed", "Back buffer queue confirmed");
        }
        capture_generation = CaptureGeneration(*state);
        SynchronizeSmokeProbeCapture(state->pixel_probe.policy, capture_generation);
        static_cast<void>(CompletePixelProbe(*state, capture_generation));
        setup_timer.Stop();
        PerformanceTimer fence_timer(
            state->performance, EmbeddedPerformanceStage::RenderFenceWait, sampled);
        const bool frame_ready = WaitForFrame(*state, *frame_context);
        fence_timer.Stop();
        if (!frame_ready) return;
        PerformanceTimer reset_timer(
            state->performance, EmbeddedPerformanceStage::RenderFrameReset, sampled);
        if (FAILED(frame_context->allocator->Reset()) ||
            FAILED(state->command_list->Reset(frame_context->allocator, nullptr))) {
            static_cast<void>(ReleaseGraphics(*state, RendererLifecycle::DeviceLost));
            return;
        }
        probing = capture_generation != 0 &&
            PreparePixelProbe(*state, back_buffer.Get(), capture_generation);
        reset_timer.Stop();
    }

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
        const bool plugin_draw_suppressed = anomaly::HostUiPluginDrawSuppressed();
        if (!plugin_draw_suppressed) {
            state->plugins->Draw(ImGui::GetCurrentContext());
        }
        // The shell occludes itself against the plugin windows just drawn; a
        // suppressed draw clears the list instead of leaving stale rectangles.
        SyncPlatformPluginWindowRects(!plugin_draw_suppressed);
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

    if (immediate_mode) {
        PerformanceTimer command_timer(
            state->performance, EmbeddedPerformanceStage::RenderCommands, sampled);
        // The game leaves its own targets bound. Binding the back buffer for the
        // overlay draw and nothing else is the whole of the D3D11 submission:
        // the immediate context is already ordered behind the game's work.
        //
        // ImGui's D3D11 backend restores whatever was bound when it was entered,
        // which by then is the overlay's own target, so the game's binding has
        // to be saved and put back here instead.
        ID3D11RenderTargetView* previous_targets[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
        ID3D11DepthStencilView* previous_depth{};
        state->d3d11_context->OMGetRenderTargets(
            D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, previous_targets, &previous_depth);
        state->d3d11_context->OMSetRenderTargets(1, target11.GetAddressOf(), nullptr);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        state->d3d11_context->OMSetRenderTargets(
            D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, previous_targets, previous_depth);
        for (auto* previous : previous_targets) Release(previous);
        Release(previous_depth);
        command_timer.Stop();
    } else {
        auto& frame = *frame_context;
        PerformanceTimer command_timer(
            state->performance, EmbeddedPerformanceStage::RenderCommands, sampled);
        if (probing) {
        auto to_copy = Transition(
            back_buffer.Get(), D3D12_RESOURCE_STATE_PRESENT,
            D3D12_RESOURCE_STATE_COPY_SOURCE);
        state->command_list->ResourceBarrier(1, &to_copy);
        CopyBackBuffer(
            state->command_list, back_buffer.Get(),
            state->pixel_probe.before_overlay, state->pixel_probe.footprint);
        auto to_render_target = Transition(
            back_buffer.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE,
            D3D12_RESOURCE_STATE_RENDER_TARGET);
        state->command_list->ResourceBarrier(1, &to_render_target);
    } else {
        auto to_render_target = Transition(
            back_buffer.Get(), D3D12_RESOURCE_STATE_PRESENT,
            D3D12_RESOURCE_STATE_RENDER_TARGET);
        state->command_list->ResourceBarrier(1, &to_render_target);
    }
    state->command_list->OMSetRenderTargets(1, &frame.render_target, FALSE, nullptr);
    ID3D12DescriptorHeap* heaps[]{state->shader_heap};
    state->command_list->SetDescriptorHeaps(1, heaps);
    anomaly::glass::BeginD3D12Frame(state->command_list, back_buffer.Get(),
        frame.render_target, state->shader_heap);
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), state->command_list);
    if (probing) {
        auto to_copy = Transition(
            back_buffer.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
            D3D12_RESOURCE_STATE_COPY_SOURCE);
        state->command_list->ResourceBarrier(1, &to_copy);
        CopyBackBuffer(
            state->command_list, back_buffer.Get(),
            state->pixel_probe.after_overlay, state->pixel_probe.footprint);
        auto to_present = Transition(
            back_buffer.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE,
            D3D12_RESOURCE_STATE_PRESENT);
        state->command_list->ResourceBarrier(1, &to_present);
    } else {
        auto to_present = Transition(
            back_buffer.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
            D3D12_RESOURCE_STATE_PRESENT);
        state->command_list->ResourceBarrier(1, &to_present);
    }
    if (FAILED(state->command_list->Close())) {
        if (probing) ReleasePixelProbeResources(state->pixel_probe);
        static_cast<void>(ReleaseGraphics(*state, RendererLifecycle::DeviceLost));
        return;
    }
    command_timer.Stop();
    PerformanceTimer submit_timer(
        state->performance, EmbeddedPerformanceStage::RenderSubmit, sampled);
    ID3D12CommandList* command_lists[]{state->command_list};
    ID3D12CommandQueue* queue = state->render_queue;
    if (queue == nullptr) {
        if (probing) ReleasePixelProbeResources(state->pixel_probe);
        static_cast<void>(ReleaseGraphics(*state, RendererLifecycle::DeviceLost));
        return;
    }
    queue->ExecuteCommandLists(1, command_lists);
    const UINT64 signal_value = state->next_fence_value++;
    frame.fence_value = signal_value;
    if (probing) {
        state->pixel_probe.command_recorded = false;
        state->pixel_probe.pending = true;
        state->pixel_probe.fence_value = signal_value;
    }
    if (FAILED(queue->Signal(state->fence, signal_value))) {
        state->submission_unfenced = true;
        state->renderer = RendererLifecycle::DeviceLost;
        return;
    }
    submit_timer.Stop();
    if (submission) {
        state->submitted_present_count = present_count;
        state->next_buffer_probe_ms = GetTickCount64() + kBufferProbeIntervalMs;
    }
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
    SelectPendingResizeQueue(
        *state, present_queue_count, present_queues, validate_present_queues);
    state->renderer_before_resize = lifecycle;
    state->renderer = RendererLifecycle::ResizePending;
    // Keep the old auxiliary channel usable if the main fence times out
    // and DXGI refuses the resize because another overlay still holds a view.
    if (!DrainFramesForResize(*state) || !state->frame_aux.Release(100)) {
        ClearPendingResizeQueue(*state);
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
        // DXGI leaves the old buffers and queues intact on failure, even
        // when an overlay supplied an unusable ResizeBuffers1 queue array.
        // A successful mixed-queue resize can be followed by a normal one.
        if (SUCCEEDED(result)) {
            state->submitted_present_count.reset();
            BindBufferQueues(state->source_swap_chain, state->pending_resize_queue,
                state->pending_resize_queue_valid);
        } else {
            ReportRenderEvent(*state, "render.resize_failed", "Keeping the previous back buffers", result);
        }
        // Resume on the render owner, including after a failed resize that
        // kept the old buffers but retired the auxiliary channel.
        state->back_buffers_pending = true;
    }
    ClearPendingResizeQueue(*state);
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
        RearmSmokeProbeAfterResize(state->pixel_probe.policy);
        // A suspended renderer can return input to the UI only once the
        // render owner has actually confirmed the replacement queue.
        state->renderer = state->renderer_before_resize;
    } catch (...) {
        state->renderer = RendererLifecycle::DeviceLost;
    }
}

}  // namespace ue5mem::embedded

namespace anomaly::frame_aux {
Microsoft::WRL::ComPtr<ID3D12CommandQueue> Channel::BufferWriter(
    ID3D12Resource* resource) noexcept {
    UINT64 recording{};
    UINT size = sizeof(recording);
    Com<ID3D12CommandQueue> writer;
    {
        std::scoped_lock lock(mutex_);
        if (FAILED(resource->GetPrivateData(kWriterRecording, &size, &recording))) {
            // This exact resource came from GetBuffer. Mark it for observation
            // even if a proxy created it without ALLOW_DISPLAY. Zero never
            // identifies a submitted list.
            static_cast<void>(resource->SetPrivateData(kWriterRecording, sizeof(recording), &recording));
            return {};
        }
        if (!recording || recording == kBoundWriter) return {};
        const auto& entry = writers_[recording % writers_.size()];
        if (entry.recording != recording) return {};
        writer = entry.queue;
    }
    Com<ID3D12CommandQueue> native;
    native.Attach(ue5mem::embedded::AcquireNativeD3D12Interface<ID3D12CommandQueue>(writer.Get()));
    return native;
}

void Channel::ResetList(ID3D12GraphicsCommandList* list) noexcept {
    list->SetPrivateData(kTraceTag, 0, nullptr);
}
void Channel::Observe(ID3D12GraphicsCommandList* list, UINT count,
                      const D3D12_RESOURCE_BARRIER* barriers) noexcept {
    ObserveTransitions(list, [&](auto visit) {
        for (UINT n = 0; n < count; ++n) {
            const auto& b = barriers[n];
            if (b.Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) continue;
            const auto& t = b.Transition;
            if (t.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES && t.Subresource != 0) continue;
            const bool wrote = b.Flags != D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY &&
                (t.StateBefore == D3D12_RESOURCE_STATE_RENDER_TARGET ||
                 t.StateBefore == D3D12_RESOURCE_STATE_COPY_DEST ||
                 t.StateBefore == D3D12_RESOURCE_STATE_RESOLVE_DEST ||
                 t.StateBefore == D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            visit(t.pResource, wrote, t.StateBefore == D3D12_RESOURCE_STATE_PRESENT,
                b.Flags != D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY &&
                t.StateAfter == D3D12_RESOURCE_STATE_PRESENT);
        }
    });
}

#ifdef __ID3D12GraphicsCommandList7_INTERFACE_DEFINED__
void Channel::ObserveEnhanced(ID3D12GraphicsCommandList7* list, UINT count,
                              const D3D12_BARRIER_GROUP* groups) noexcept {
    ObserveTransitions(list, [&](auto visit) {
        for (UINT n = 0; n < count; ++n) {
            const auto& group = groups[n];
            if (group.Type != D3D12_BARRIER_TYPE_TEXTURE) continue;
            for (UINT i = 0; i < group.NumBarriers; ++i) {
                const auto& b = group.pTextureBarriers[i];
                const auto first = b.Subresources.IndexOrFirstMipLevel;
                if (first != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES && first != 0) continue;
                const bool wrote = b.SyncAfter != D3D12_BARRIER_SYNC_SPLIT &&
                    (b.AccessBefore & (D3D12_BARRIER_ACCESS_RENDER_TARGET |
                        D3D12_BARRIER_ACCESS_COPY_DEST | D3D12_BARRIER_ACCESS_RESOLVE_DEST |
                        D3D12_BARRIER_ACCESS_UNORDERED_ACCESS));
                visit(b.pResource, wrote, b.LayoutBefore == D3D12_BARRIER_LAYOUT_PRESENT,
                    b.SyncAfter != D3D12_BARRIER_SYNC_SPLIT &&
                    b.LayoutAfter == D3D12_BARRIER_LAYOUT_PRESENT);
            }
        }
    });
}
#endif

template <class Enumerate>
void Channel::ObserveTransitions(ID3D12GraphicsCommandList* list, Enumerate enumerate) noexcept {
    if (list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return;
    std::unique_lock lock(mutex_, std::defer_lock);
    // One recording can contain separate barriers for the game and another
    // overlay. Share its ticket across all writes until ResetList.
    TraceState trace{};
    bool loaded{};
    enumerate([&](ID3D12Resource* resource, bool wrote, bool from_present, bool to_present) {
        if (!wrote && !from_present && !to_present) return;
        // COMMON aliases PRESENT. Filter off-screen resources before taking
        // the channel lock, including while the shader is unavailable.
        UINT64 ticket{};
        UINT size = sizeof(ticket);
        if (FAILED(resource->GetPrivateData(kWriterRecording, &size, &ticket))) {
            D3D12_HEAP_FLAGS flags{};
            if (FAILED(resource->GetHeapProperties(nullptr, &flags)) ||
                !(flags & D3D12_HEAP_FLAG_ALLOW_DISPLAY)) return;
        }
        if (!loaded) {
            if (!lock.owns_lock()) lock.lock();
            for (const auto& frame : frames_) if (list == frame.list.Get()) return;
            size = sizeof(trace);
            list->GetPrivateData(kTraceTag, &size, &trace);
            if (trace.epoch != epoch_) {
                trace.epoch = epoch_;
                trace.touched = trace.mask = 0;
            }
            loaded = true;
        }
        // Leaving PRESENT cancels an earlier return to it even before
        // the first writer has been associated with this buffer.
        trace.display_buffer = reinterpret_cast<std::uintptr_t>(resource);
        trace.presentable = to_present;
        if (wrote && ticket != kBoundWriter) {
            if (!trace.recording) trace.recording = next_recording_++;
            static_cast<void>(resource->SetPrivateData(kWriterRecording,
                sizeof(trace.recording), &trace.recording));
        }
        if (!active_) return;
        for (std::size_t i = 0; i < frames_.size(); ++i) {
            if (reinterpret_cast<std::uintptr_t>(resource) != frames_[i].buffer_id) continue;
            trace.touched |= 1u << i;
            trace.mask &= ~(1u << i);
            if (wrote && to_present) trace.mask |= 1u << i;
        }
    });
    if (!loaded) return;
    const auto result = list->SetPrivateData(kTraceTag, sizeof(trace), &trace);
    if (FAILED(result)) {
        active_ = false;
        Fail("SetPrivateData/trace", result);
    }
}

void Channel::Execute(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists,
                   void(STDMETHODCALLTYPE* execute)(ID3D12CommandQueue*, UINT,
                                                    ID3D12CommandList* const*),
                   bool embed, std::uintptr_t* presented_buffer) noexcept {
    std::unique_lock lock(mutex_, std::defer_lock);
    if (queue == active_queue_.load(std::memory_order_acquire)) lock.lock();
    execute(queue, count, lists);
    if (!embed) return;
    UINT mask{};
    for (UINT n = 0; n < count; ++n) {
        TraceState trace{};
        UINT size = sizeof(trace);
        if (FAILED(lists[n]->GetPrivateData(kTraceTag, &size, &trace))) continue;
        if (presented_buffer && trace.display_buffer) {
            *presented_buffer = trace.presentable ? trace.display_buffer : 0;
        }
        if (trace.recording && queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
            if (!lock.owns_lock()) lock.lock();
            writers_[trace.recording % writers_.size()] = {trace.recording, queue};
        }
        if (lock.owns_lock() && trace.epoch == epoch_) {
            mask = (mask & ~trace.touched) | trace.mask;
        }
    }
    if (!lock.owns_lock() || !mask || queue != queue_.Get() || !active_ || !block_data_ || unfenced_) return;
    for (std::size_t i = 0; i < frames_.size(); ++i) {
        if (!(mask & (1u << i))) continue;
        auto& frame = frames_[i];
        if (frame.fence > fence_->GetCompletedValue()) {
            ++skipped_busy;
            continue;
        }
        // A resize can replace the resource between recording and submission.
        // Never use a cached address or a descriptor from a previous buffer set.
        Com<ID3D12Resource> buffer;
        if (FAILED(swap_chain_->GetBuffer(static_cast<UINT>(i), IID_PPV_ARGS(&buffer))) ||
            ue5mem::embedded::BackBufferEpoch(buffer.Get()) != epoch_) continue;
        auto result = frame.allocator->Reset();
        if (FAILED(result)) {
            active_ = false;
            Fail("Reset/allocator", result);
            return;
        }
        result = frame.list->Reset(frame.allocator.Get(), pipeline_.Get());
        if (FAILED(result)) {
            active_ = false;
            Fail("Reset/command-list", result);
            return;
        }
        auto* list = frame.list.Get();
        if (frame.aux_generation != payload_generation_) {
            void* mapped{};
            D3D12_RANGE empty{0, 0};
            result = frame.aux_upload->Map(0, &empty, &mapped);
            if (FAILED(result)) {
                active_ = false;
                Fail("Map/aux-update", result);
                return;
            }
            std::memcpy(mapped, block_data_->data(), sizeof(*block_data_));
            frame.aux_upload->Unmap(0, nullptr);
            if (frame.aux_generation != 0) {
                auto writable = Transition(frame.aux.Get(),
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
                list->ResourceBarrier(1, &writable);
            }
            list->CopyBufferRegion(frame.aux.Get(), 0, frame.aux_upload.Get(), 0,
                                   (kCells + 64) * sizeof(float));
            auto ready = Transition(frame.aux.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            list->ResourceBarrier(1, &ready);
        }
        auto before = Transition(buffer.Get(), D3D12_RESOURCE_STATE_PRESENT,
                                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        list->ResourceBarrier(1, &before);
        auto srv = srv_->GetGPUDescriptorHandleForHeapStart();
        srv.ptr += i * srv_increment_;
        ID3D12DescriptorHeap* heaps[]{srv_.Get()};
        list->SetDescriptorHeaps(1, heaps);
        list->SetComputeRootSignature(root_.Get());
        list->SetComputeRootDescriptorTable(0, srv);
        list->SetComputeRootShaderResourceView(1, frame.aux->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(2, frame.output->GetGPUVirtualAddress());
        const UINT constants[]{width_, height_, footprint_.Footprint.RowPitch, pixel_format_};
        list->SetComputeRoot32BitConstants(3, 4, constants, 0);
        list->Dispatch((width_ + 7) / 8, (height_ + 7) / 8, 1);
        D3D12_RESOURCE_BARRIER copying[]{
            Transition(frame.output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                       D3D12_RESOURCE_STATE_COPY_SOURCE),
            Transition(buffer.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_COPY_DEST)};
        list->ResourceBarrier(2, copying);
        D3D12_TEXTURE_COPY_LOCATION from{};
        from.pResource = frame.output.Get();
        from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        from.PlacedFootprint = footprint_;
        D3D12_TEXTURE_COPY_LOCATION to{};
        to.pResource = buffer.Get();
        to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        D3D12_RESOURCE_BARRIER after[]{
            Transition(frame.output.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE,
                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            Transition(buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                       D3D12_RESOURCE_STATE_PRESENT)};
        list->ResourceBarrier(2, after);
        result = list->Close();
        if (FAILED(result)) {
            active_ = false;
            Fail("Close/submit", result);
            return;
        }
        ID3D12CommandList* commands[]{list};
        execute(queue, 1, commands);
        frame.aux_generation = payload_generation_;
        frame.fence = next_fence_++;
        result = queue->Signal(fence_.Get(), frame.fence);
        if (FAILED(result)) {
            unfenced_ = true;
            active_ = false;
            Fail("Signal/submit", result);
            return;
        }
        ++submitted;
    }
}
}  // namespace anomaly::frame_aux

namespace ue5mem::embedded {

void CaptureCommandQueue(ID3D12CommandQueue* queue) {
    auto* state = g_state.load(std::memory_order_acquire);
    if (state == nullptr) return;
    state->execute_hook_calls.fetch_add(1, std::memory_order_relaxed);
    if (queue == nullptr || HasRenderer(state->renderer.load(std::memory_order_acquire))) {
        return;
    }
    const D3D12_COMMAND_LIST_TYPE type = queue->GetDesc().Type;
    if (type >= 0 && type < 31) {
        state->observed_queue_types.fetch_or(
            1u << static_cast<unsigned>(type), std::memory_order_relaxed);
    }
    if (type != D3D12_COMMAND_LIST_TYPE_DIRECT) return;
    state->execute_direct_queues.fetch_add(1, std::memory_order_relaxed);
    std::scoped_lock lock(state->queue_mutex);
    state->queue_capture.Observe(GetCurrentThreadId(), queue);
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

namespace anomaly::frame_aux {
bool Channel::Release(DWORD timeout_ms) noexcept {
    std::scoped_lock lock(mutex_);
    // A timed-out resize can still use the previous buffers. Teardown
    // must prevent further submissions even on a deferred drain.
    if (!timeout_ms) active_ = false;
    const bool removed = device_ && FAILED(device_->GetDeviceRemovedReason());
    if (!removed && fence_) {
        UINT64 last{};
        for (const auto& frame : frames_) last = (std::max)(last, frame.fence);
        if (unfenced_ && FAILED(queue_->Signal(fence_.Get(), last))) return false;
        if (fence_->GetCompletedValue() < last) {
            if (!timeout_ms) return false;
            HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!event) return false;
            const bool ready = SUCCEEDED(fence_->SetEventOnCompletion(last, event)) &&
                               WaitForSingleObject(event, timeout_ms) == WAIT_OBJECT_0;
            CloseHandle(event);
            if (!ready) return false;
        }
    }
    active_ = false;
    active_queue_ = nullptr;
    writers_ = {};
    swap_chain_.Reset();
    frames_.clear();
    pipeline_.Reset();
    root_.Reset();
    srv_.Reset();
    fence_.Reset();
    queue_.Reset();
    device_.Reset();
    unfenced_ = false;
    return true;
}
}  // namespace anomaly::frame_aux
