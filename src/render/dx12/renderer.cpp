#include "renderer.hpp"
#include "render/renderer_internal.hpp"
#include "anomaly/liquid_glass.hpp"

#include <backends/imgui_impl_dx12.h>
#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>
#include <sstream>
#include <utility>

namespace ue5mem::embedded {
namespace dx12 {
namespace {

constexpr ULONGLONG kBufferProbeIntervalMs = 250;

void AllocateSrv(
    ImGui_ImplDX12_InitInfo* info,
    D3D12_CPU_DESCRIPTOR_HANDLE* cpu,
    D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
    if (cpu != nullptr) *cpu = {};
    if (gpu != nullptr) *gpu = {};
    if (info == nullptr || cpu == nullptr || gpu == nullptr) return;
    auto* state = static_cast<EmbeddedState*>(info->UserData);
    if (state == nullptr) return;
    static_cast<void>(state->dx12.shader_descriptors.AllocateReserved(cpu, gpu));
}

void FreeSrv(
    ImGui_ImplDX12_InitInfo* info,
    D3D12_CPU_DESCRIPTOR_HANDLE cpu,
    D3D12_GPU_DESCRIPTOR_HANDLE gpu) {
    if (info == nullptr) return;
    auto* state = static_cast<EmbeddedState*>(info->UserData);
    if (state == nullptr) return;
    static_cast<void>(state->dx12.shader_descriptors.Free(cpu, gpu));
}

bool WaitForFrame(
    EmbeddedState& state,
    FrameContext& frame,
    std::chrono::milliseconds timeout = std::chrono::seconds(5)) {
    if (frame.fence_value == 0 || state.dx12.fence == nullptr ||
        state.dx12.fence->GetCompletedValue() >= frame.fence_value) return true;
    if (state.dx12.fence_event == nullptr ||
        FAILED(state.dx12.fence->SetEventOnCompletion(frame.fence_value, state.dx12.fence_event))) {
        return false;
    }
    const auto bounded = (std::max)(timeout, std::chrono::milliseconds::zero());
    const auto maximum = static_cast<std::int64_t>(INFINITE - 1);
    const DWORD wait_milliseconds = static_cast<DWORD>(
        (std::min)(bounded.count(), maximum));
    if (WaitForSingleObject(state.dx12.fence_event, wait_milliseconds) != WAIT_OBJECT_0) {
        return false;
    }
    return state.dx12.fence->GetCompletedValue() >= frame.fence_value;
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
    auto& probe = state.dx12.pixel_probe;
    if (!probe.pending || state.dx12.fence == nullptr || probe.fence_value == 0) {
        return false;
    }
    // Query the device before touching the fence or mapped readback memory.
    // A removed device may expose UINT64_MAX as its completed fence value;
    // both signals are terminal evidence failures rather than completed work.
    const bool device_ready = state.dx12.device != nullptr &&
        SUCCEEDED(state.dx12.device->GetDeviceRemovedReason());
    const UINT64 completed = device_ready
        ? state.dx12.fence->GetCompletedValue()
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
    auto& probe = state.dx12.pixel_probe;
    if (probe.pending || probe.command_recorded || state.dx12.device == nullptr) {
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
    state.dx12.device->GetCopyableFootprints(
        &texture, 0, 1, 0, &probe.footprint, &probe.row_count,
        &probe.row_size_bytes, &probe.total_bytes);
    if (!SmokeProbeFootprintValid(
            probe.row_count, probe.row_size_bytes,
            probe.footprint.Footprint.RowPitch, probe.total_bytes,
            kMaximumPixelProbeBytes) ||
        !CreateReadbackBuffer(
            state.dx12.device, probe.total_bytes, &probe.before_overlay) ||
        !CreateReadbackBuffer(
            state.dx12.device, probe.total_bytes, &probe.after_overlay)) {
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

}  // namespace

bool DrainFramesForResize(EmbeddedState& state) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (auto& frame : state.dx12.frames) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline || !WaitForFrame(
                state, frame,
                std::chrono::ceil<std::chrono::milliseconds>(deadline - now))) {
            const std::uint64_t capture_generation = CaptureGeneration(state);
            SynchronizeSmokeProbeCapture(
                state.dx12.pixel_probe.policy, capture_generation);
            static_cast<void>(CompletePixelProbe(state, capture_generation));
            return false;
        }
    }
    const std::uint64_t capture_generation = CaptureGeneration(state);
    SynchronizeSmokeProbeCapture(state.dx12.pixel_probe.policy, capture_generation);
    static_cast<void>(CompletePixelProbe(state, capture_generation));
    ReleasePixelProbeResources(state.dx12.pixel_probe);
    for (auto& frame : state.dx12.frames) frame.fence_value = 0;
    return true;
}

void ClearPendingResizeQueue(EmbeddedState& state) noexcept {
    Release(state.dx12.pending_resize_queue);
    state.dx12.pending_resize_queue_valid = true;
}

void SelectPendingResizeQueue(
    EmbeddedState& state,
    UINT present_queue_count,
    IUnknown* const* present_queues,
    bool validate_present_queues) noexcept {
    ClearPendingResizeQueue(state);
    if (state.render_api != EmbeddedRenderApi::D3D12) return;
    if (!validate_present_queues) {
        state.dx12.pending_resize_queue = AcquirePresentationQueue(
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
        state.dx12.pending_resize_queue_valid = false;
        return;
    }

    ID3D12CommandQueue* selected{};
    for (UINT index = 0; index < queue_count; ++index) {
        ID3D12CommandQueue* candidate{};
        candidate = AcquireNativeD3D12Interface<ID3D12CommandQueue>(present_queues[index]);
        if (candidate == nullptr ||
            !QueueUsesDevice(candidate, state.dx12.device) ||
            (selected != nullptr && !SameComObject(selected, candidate))) {
            Release(candidate);
            Release(selected);
            state.dx12.pending_resize_queue_valid = false;
            return;
        }
        if (selected == nullptr) {
            selected = candidate;
        } else {
            Release(candidate);
        }
    }
    state.dx12.pending_resize_queue = selected;
}

namespace {

// The DXGI creation binding is valid after a known plain ResizeBuffers only.
// An unseen resize may be ResizeBuffers1 with a different queue per buffer.
Microsoft::WRL::ComPtr<ID3D12CommandQueue> BufferQueue(
    EmbeddedState& state, ID3D12Resource* buffer) noexcept {
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
    queue.Attach(AcquirePresentationQueue(buffer));
    if (!queue) {
        queue = state.dx12.frame_aux.BufferWriter(buffer);
        if (queue) BindBufferQueue(buffer, queue.Get());
    }
    return queue;
}

void InitializeD3D12Glass(const EmbeddedState& state, UINT descriptor_increment) {
    // The glass pipelines bake in the RTV format. Keep their descriptors in
    // the reserved slots of the host heap across format changes.
    auto cpu = state.dx12.shader_heap->GetCPUDescriptorHandleForHeapStart();
    auto gpu = state.dx12.shader_heap->GetGPUDescriptorHandleForHeapStart();
    cpu.ptr += static_cast<SIZE_T>(kEmbeddedShaderResourceDescriptorCapacity) * descriptor_increment;
    gpu.ptr += static_cast<UINT64>(kEmbeddedShaderResourceDescriptorCapacity) * descriptor_increment;
    static_cast<void>(anomaly::glass::InitializeRendererD3D12(
        state.dx12.device, state.render_target_format, true, cpu.ptr, gpu.ptr, descriptor_increment));
}

bool ReconfigureFramesAfterResize(
    EmbeddedState& state,
    const DXGI_SWAP_CHAIN_DESC& description,
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue) {
    const bool format_changed = description.BufferDesc.Format != state.render_target_format;
    const bool frame_layout_changed = description.BufferCount != state.dx12.frames.size() || format_changed;
    const bool queue_changed = !SameComObject(queue.Get(), state.dx12.render_queue);
    if (!frame_layout_changed && !queue_changed) return true;
    // The caller holds the plugin lock for this entire device handoff.
    if (state.dx12.initialized) {
        if (state.plugin_ui_device_active) {
            state.plugins->OnUiDeviceLost();
            state.plugin_ui_device_active = false;
        }
        state.dx12.shader_descriptors.ReleaseReserved();
        ImGui_ImplDX12_Shutdown();
        state.dx12.initialized = false;
    }
    if (queue_changed) {
        Release(state.dx12.render_queue);
        state.dx12.render_queue = queue.Detach();
    }
    if (frame_layout_changed) {
        for (auto& frame : state.dx12.frames) Release(frame.allocator);
        state.dx12.frames.clear();
        Release(state.dx12.render_target_heap);

        D3D12_DESCRIPTOR_HEAP_DESC heap_description{};
        heap_description.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        heap_description.NumDescriptors = description.BufferCount;
        if (description.BufferCount == 0 || FAILED(state.dx12.device->CreateDescriptorHeap(
                &heap_description, IID_PPV_ARGS(&state.dx12.render_target_heap)))) return false;

        state.dx12.frames.resize(description.BufferCount);
        for (auto& frame : state.dx12.frames) {
            if (FAILED(state.dx12.device->CreateCommandAllocator(
                    D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&frame.allocator)))) return false;
        }
    }

    ImGui_ImplDX12_InitInfo init_info{};
    init_info.Device = state.dx12.device;
    init_info.CommandQueue = state.dx12.render_queue;
    init_info.NumFramesInFlight = static_cast<int>(state.dx12.frames.size());
    init_info.RTVFormat = description.BufferDesc.Format;
    init_info.DSVFormat = DXGI_FORMAT_UNKNOWN;
    init_info.SrvDescriptorHeap = state.dx12.shader_heap;
    init_info.UserData = &state;
    init_info.SrvDescriptorAllocFn = AllocateSrv;
    init_info.SrvDescriptorFreeFn = FreeSrv;
    if (!ImGui_ImplDX12_Init(&init_info)) return false;
    state.dx12.initialized = true;
    state.render_target_format = description.BufferDesc.Format;
    if (format_changed) {
        InitializeD3D12Glass(state, state.dx12.device->GetDescriptorHandleIncrementSize(
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV));
    }
    state.plugin_ui_device_active = true;
    return state.plugins->OnUiDeviceRebuilt();
}

bool BindD3D12BackBuffers(EmbeddedState& state) {
    // D3D12 descriptors do not own resources. Only the local GetBuffer
    // references must be released before another overlay can resize.
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, DXGI_MAX_SWAP_CHAIN_BUFFERS> buffers;
    if (state.dx12.frames.size() > buffers.size()) return false;
    const UINT64 epoch = ++state.dx12.back_buffer_epoch;
    auto render_target = state.dx12.render_target_heap->GetCPUDescriptorHandleForHeapStart();
    const UINT increment = state.dx12.device->GetDescriptorHandleIncrementSize(
        D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    for (UINT index = 0; index < state.dx12.frames.size(); ++index) {
        auto& buffer = buffers[index];
        if (FAILED(state.source_swap_chain->GetBuffer(index, IID_PPV_ARGS(&buffer))) ||
            FAILED(buffer->SetPrivateData(kBackBufferEpoch, sizeof(epoch), &epoch))) return false;
        const auto bound = BufferQueue(state, buffer.Get());
        state.dx12.frames[index].queue_confirmed = SameComObject(bound.Get(), state.dx12.render_queue);
        state.dx12.frames[index].render_target = render_target;
        state.dx12.device->CreateRenderTargetView(buffer.Get(), nullptr, render_target);
        render_target.ptr += increment;
    }
    static_cast<void>(state.dx12.frame_aux.Initialize(state.dx12.device, state.dx12.render_queue,
        state.source_swap_chain, std::span(buffers).first(state.dx12.frames.size()),
        state.render_target_format, epoch));
    state.dx12.back_buffers_pending = false;
    return true;
}

bool RebuildBackBuffersAfterResize(
    EmbeddedState& state, Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue) {
    if (!state.dx12.back_buffers_pending && (!state.dx12.frame_aux.Release() || !DrainFramesForResize(state))) {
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
        kEmbeddedPresentationQueue, state.dx12.render_queue));
    return true;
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
void ObserveReplacementBuffers(EmbeddedState& state) {
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(state.source_swap_chain->GetDesc(&desc))) return;
    for (UINT i = 0; i < desc.BufferCount; ++i) {
        Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
        if (FAILED(state.source_swap_chain->GetBuffer(i, IID_PPV_ARGS(&buffer)))) continue;
        if (!BackBufferEpoch(buffer.Get())) {
            static_cast<void>(state.dx12.frame_aux.BufferWriter(buffer.Get()));
        }
    }
}

}  // namespace

bool Initialize(EmbeddedState& state, IDXGISwapChain* swap_chain) {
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
    if (queue == nullptr && state.dx12.back_buffer_epoch == 0) {
        // Preserve the initial late-attachment path. A captured queue is
        // never evidence of the original creation queue after a resize.
        Microsoft::WRL::ComPtr<ID3D12CommandQueue> creation;
        creation.Attach(AcquirePresentationQueue(swap_chain, kEmbeddedCreationQueue));
        if (!creation) {
            std::scoped_lock lock(state.dx12.queue_mutex);
            queue = state.dx12.queue_capture.Acquire(GetCurrentThreadId());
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
    const auto output_area = ValidateOutputWindow(state, description.OutputWindow);
    if (output_area == 0) {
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
            &render_target_heap_description, IID_PPV_ARGS(&state.dx12.render_target_heap))) ||
        FAILED(device->CreateDescriptorHeap(
            &shader_heap_description, IID_PPV_ARGS(&state.dx12.shader_heap))) ||
        FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&state.dx12.fence)))) {
        Release(queue);
        Release(device);
        Release(swap_chain3);
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    const UINT shader_descriptor_increment = device->GetDescriptorHandleIncrementSize(
        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    if (!state.dx12.shader_descriptors.Configure(
            state.dx12.shader_heap->GetCPUDescriptorHandleForHeapStart(),
            state.dx12.shader_heap->GetGPUDescriptorHandleForHeapStart(),
            shader_descriptor_increment,
            kEmbeddedShaderResourceDescriptorCapacity)) {
        Release(queue);
        Release(device);
        Release(swap_chain3);
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    state.dx12.fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (state.dx12.fence_event == nullptr) {
        Release(queue);
        Release(device);
        Release(swap_chain3);
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }

    state.dx12.frames.resize(description.BufferCount);
    for (auto& frame : state.dx12.frames) {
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
            0, D3D12_COMMAND_LIST_TYPE_DIRECT, state.dx12.frames[0].allocator, nullptr,
            IID_PPV_ARGS(&state.dx12.command_list)))) {
        Release(queue);
        Release(device);
        Release(swap_chain3);
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    state.dx12.command_list->Close();

    state.dx12.swap_chain = swap_chain3;
    swap_chain->AddRef();
    state.source_swap_chain = swap_chain;
    state.dx12.device = device;
    state.window = description.OutputWindow;
    state.selected_area = output_area;
    if (!InitializeHostImGui(state)) {
        Release(queue);
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    ImGui_ImplDX12_InitInfo init_info{};
    init_info.Device = state.dx12.device;
    init_info.CommandQueue = queue;
    init_info.NumFramesInFlight = static_cast<int>(state.dx12.frames.size());
    init_info.RTVFormat = description.BufferDesc.Format;
    init_info.DSVFormat = DXGI_FORMAT_UNKNOWN;
    init_info.SrvDescriptorHeap = state.dx12.shader_heap;
    init_info.UserData = &state;
    init_info.SrvDescriptorAllocFn = AllocateSrv;
    init_info.SrvDescriptorFreeFn = FreeSrv;
    const bool renderer_initialized = ImGui_ImplDX12_Init(&init_info);
    if (!renderer_initialized) {
        Release(queue);
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    state.dx12.render_queue = queue;
    state.render_target_format = description.BufferDesc.Format;
    state.dx12.initialized = true;
    state.render_api = EmbeddedRenderApi::D3D12;
    if (captured) BindBufferQueues(swap_chain, queue);
    if (!BindD3D12BackBuffers(state)) {
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    InitializeD3D12Glass(state, shader_descriptor_increment);
    return true;
}

std::optional<UINT> TryLockSubmission(EmbeddedState& state, std::unique_lock<std::mutex>& render_lock,
    std::uintptr_t presented_buffer) {
    // Normally the count has advanced by exactly one since entry to
    // the last Present. Only fill in when DXGI advanced again without
    // us. Stay on the render owner, never wait on an unrelated submit.
    if (presented_buffer) state.display_submissions.fetch_add(1, std::memory_order_relaxed);
    if (!render_lock.try_lock() || !HasRenderer(state.renderer.load()) ||
        state.dx12.present_thread != GetCurrentThreadId()) return std::nullopt;
    if (!presented_buffer) {
        state.dx12.next_buffer_probe_ms = GetTickCount64() + kBufferProbeIntervalMs;
    } else {
        state.render_thread_submissions.fetch_add(1, std::memory_order_relaxed);
    }
    UINT present_count{};
    if (!state.dx12.last_present_count || FAILED(state.source_swap_chain->GetLastPresentCount(&present_count)) ||
        present_count - *state.dx12.last_present_count < 2 ||
        state.dx12.submitted_present_count == present_count) return std::nullopt;
    if (!presented_buffer) {
        ObserveReplacementBuffers(state);
        return std::nullopt; // Registration never authorizes a draw.
    }
    return present_count;
}

bool BeginFrame(EmbeddedState& state, IDXGISwapChain* swap_chain, ID3D12CommandQueue* submission,
    std::uintptr_t presented_buffer, Frame& frame, PerformanceTimer& setup_timer, bool sampled) {
    if (!submission) {
        state.dx12.next_buffer_probe_ms = GetTickCount64() + kBufferProbeIntervalMs;
        state.dx12.present_thread = GetCurrentThreadId();
        state.dx12.last_present_count.reset();
        UINT present_count{};
        if (SUCCEEDED(swap_chain->GetLastPresentCount(&present_count))) {
            state.dx12.last_present_count = present_count;
        }
        // A forwarding overlay can return to the ordinary Present path
        // in the very frame we just drew on the direct queue.
        const auto submitted = std::exchange(state.dx12.submitted_present_count, std::nullopt);
        if (submitted && submitted == state.dx12.last_present_count) return false;
    }
    const UINT index = state.dx12.swap_chain->GetCurrentBackBufferIndex();
    if (FAILED(swap_chain->GetBuffer(index, IID_PPV_ARGS(&frame.back_buffer)))) return false;
    if (submission && reinterpret_cast<std::uintptr_t>(frame.back_buffer.Get()) != presented_buffer) return false;
    const auto epoch = BackBufferEpoch(frame.back_buffer.Get());
    if (epoch == kUnsupportedQueueEpoch) {
        SuspendForMissingQueue(state, "Waiting for a supported ResizeBuffers queue set");
        return false;
    }
    const bool missed_resize = !state.dx12.back_buffers_pending && epoch != state.dx12.back_buffer_epoch;
    if (state.dx12.back_buffers_pending || missed_resize) {
        auto queue = BufferQueue(state, frame.back_buffer.Get());
        if (!QueueUsesDevice(queue.Get(), state.dx12.device)) {
            SuspendForMissingQueue(state, missed_resize
                ? "Waiting for a writer after an external buffer replacement"
                : "Waiting for a writer after ResizeBuffers");
            return false;
        }
        if (submission && !SameComObject(queue.Get(), submission)) return false;
        if (!RebuildBackBuffersAfterResize(state, std::move(queue))) return false;
        ReportRenderEvent(state, "render.buffers_rebound", missed_resize
            ? "Rebound externally replaced buffers" : "Rebound buffers after ResizeBuffers");
        if (missed_resize) {
            UpdateOutputArea(state);
            RearmSmokeProbeAfterResize(state.dx12.pixel_probe.policy);
        }
    }
    if (index >= state.dx12.frames.size()) return false;
    frame.context = &state.dx12.frames[index];
    if (!frame.context->queue_confirmed) {
        // A missed ResizeBuffers1 may supply a different queue per index.
        auto writer = BufferQueue(state, frame.back_buffer.Get());
        if (!writer) {
            SuspendForMissingQueue(state, "Waiting for the current buffer's presentation queue");
            return false;
        }
        if (!SameComObject(writer.Get(), state.dx12.render_queue)) {
            // Retire the entire set, exactly as for an observed mixed
            // ResizeBuffers1. The next replacement has fresh resources.
            BindBufferQueues(swap_chain, nullptr, false);
            static_cast<void>(state.dx12.frame_aux.Release());
            SuspendForMissingQueue(state, "Mixed presentation queues on replacement buffers");
            return false;
        }
        frame.context->queue_confirmed = true;
    }
    if (submission && !SameComObject(submission, state.dx12.render_queue)) return false;
    if (state.renderer.load() == RendererLifecycle::WaitingForQueue) {
        state.renderer = RendererLifecycle::Ready;
        if (state.input_installed) state.ime.RequestApply();
        ReportRenderEvent(state, "render.queue_resumed", "Back buffer queue confirmed");
    }
    frame.capture_generation = CaptureGeneration(state);
    SynchronizeSmokeProbeCapture(state.dx12.pixel_probe.policy, frame.capture_generation);
    static_cast<void>(CompletePixelProbe(state, frame.capture_generation));
    setup_timer.Stop();
    PerformanceTimer fence_timer(
        state.performance, EmbeddedPerformanceStage::RenderFenceWait, sampled);
    const bool frame_ready = WaitForFrame(state, *frame.context);
    fence_timer.Stop();
    if (!frame_ready) return false;
    PerformanceTimer reset_timer(
        state.performance, EmbeddedPerformanceStage::RenderFrameReset, sampled);
    if (FAILED(frame.context->allocator->Reset()) ||
        FAILED(state.dx12.command_list->Reset(frame.context->allocator, nullptr))) {
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    frame.probing = frame.capture_generation != 0 &&
        PreparePixelProbe(state, frame.back_buffer.Get(), frame.capture_generation);
    reset_timer.Stop();
    return true;
}

bool Submit(EmbeddedState& state, const Frame& current,
    std::optional<UINT> submission_present, bool sampled) {
    auto& frame = *current.context;
    PerformanceTimer command_timer(
        state.performance, EmbeddedPerformanceStage::RenderCommands, sampled);
    if (current.probing) {
        auto to_copy = Transition(
            current.back_buffer.Get(), D3D12_RESOURCE_STATE_PRESENT,
            D3D12_RESOURCE_STATE_COPY_SOURCE);
        state.dx12.command_list->ResourceBarrier(1, &to_copy);
        CopyBackBuffer(
            state.dx12.command_list, current.back_buffer.Get(),
            state.dx12.pixel_probe.before_overlay, state.dx12.pixel_probe.footprint);
        auto to_render_target = Transition(
            current.back_buffer.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE,
            D3D12_RESOURCE_STATE_RENDER_TARGET);
        state.dx12.command_list->ResourceBarrier(1, &to_render_target);
    } else {
        auto to_render_target = Transition(
            current.back_buffer.Get(), D3D12_RESOURCE_STATE_PRESENT,
            D3D12_RESOURCE_STATE_RENDER_TARGET);
        state.dx12.command_list->ResourceBarrier(1, &to_render_target);
    }
    state.dx12.command_list->OMSetRenderTargets(1, &frame.render_target, FALSE, nullptr);
    ID3D12DescriptorHeap* heaps[]{state.dx12.shader_heap};
    state.dx12.command_list->SetDescriptorHeaps(1, heaps);
    anomaly::glass::BeginD3D12Frame(state.dx12.command_list, current.back_buffer.Get(),
        frame.render_target, state.dx12.shader_heap);
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), state.dx12.command_list);
    if (current.probing) {
        auto to_copy = Transition(
            current.back_buffer.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
            D3D12_RESOURCE_STATE_COPY_SOURCE);
        state.dx12.command_list->ResourceBarrier(1, &to_copy);
        CopyBackBuffer(
            state.dx12.command_list, current.back_buffer.Get(),
            state.dx12.pixel_probe.after_overlay, state.dx12.pixel_probe.footprint);
        auto to_present = Transition(
            current.back_buffer.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE,
            D3D12_RESOURCE_STATE_PRESENT);
        state.dx12.command_list->ResourceBarrier(1, &to_present);
    } else {
        auto to_present = Transition(
            current.back_buffer.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
            D3D12_RESOURCE_STATE_PRESENT);
        state.dx12.command_list->ResourceBarrier(1, &to_present);
    }
    if (FAILED(state.dx12.command_list->Close())) {
        if (current.probing) ReleasePixelProbeResources(state.dx12.pixel_probe);
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    command_timer.Stop();
    PerformanceTimer submit_timer(
        state.performance, EmbeddedPerformanceStage::RenderSubmit, sampled);
    ID3D12CommandList* command_lists[]{state.dx12.command_list};
    ID3D12CommandQueue* queue = state.dx12.render_queue;
    if (queue == nullptr) {
        if (current.probing) ReleasePixelProbeResources(state.dx12.pixel_probe);
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    queue->ExecuteCommandLists(1, command_lists);
    const UINT64 signal_value = state.dx12.next_fence_value++;
    frame.fence_value = signal_value;
    if (current.probing) {
        state.dx12.pixel_probe.command_recorded = false;
        state.dx12.pixel_probe.pending = true;
        state.dx12.pixel_probe.fence_value = signal_value;
    }
    if (FAILED(queue->Signal(state.dx12.fence, signal_value))) {
        state.dx12.submission_unfenced = true;
        state.renderer = RendererLifecycle::DeviceLost;
        return false;
    }
    submit_timer.Stop();
    if (submission_present) {
        state.dx12.submitted_present_count = submission_present;
        state.dx12.next_buffer_probe_ms = GetTickCount64() + kBufferProbeIntervalMs;
    }
    return true;
}

bool ResolvePendingSubmission(EmbeddedState& state) {
    std::uint64_t capture_generation = CaptureGeneration(state);
    SynchronizeSmokeProbeCapture(state.dx12.pixel_probe.policy, capture_generation);
    static_cast<void>(CompletePixelProbe(state, capture_generation));
    if (state.dx12.submission_unfenced) {
        const HRESULT removed_reason = state.dx12.device != nullptr
            ? state.dx12.device->GetDeviceRemovedReason()
            : DXGI_ERROR_DEVICE_REMOVED;
        if (SUCCEEDED(removed_reason)) {
            UINT64 submitted_value{};
            for (const auto& frame : state.dx12.frames) {
                submitted_value = (std::max)(submitted_value, frame.fence_value);
            }
            if (submitted_value == 0 || state.dx12.render_queue == nullptr ||
                state.dx12.fence == nullptr ||
                FAILED(state.dx12.render_queue->Signal(state.dx12.fence, submitted_value))) {
                return false;
            }
        } else {
            capture_generation = CaptureGeneration(state);
            SynchronizeSmokeProbeCapture(
                state.dx12.pixel_probe.policy, capture_generation);
            static_cast<void>(CompletePixelProbe(state, capture_generation));
            for (auto& frame : state.dx12.frames) frame.fence_value = 0;
            ReleasePixelProbeResources(state.dx12.pixel_probe);
        }
        state.dx12.submission_unfenced = false;
    }
    return true;
}

bool DrainForShutdown(EmbeddedState& state) {
    if (state.dx12.fence != nullptr) {
        for (auto& frame : state.dx12.frames) {
            if (!WaitForFrame(state, frame, std::chrono::milliseconds(100))) return false;
        }
    }
    const auto capture_generation = CaptureGeneration(state);
    SynchronizeSmokeProbeCapture(state.dx12.pixel_probe.policy, capture_generation);
    static_cast<void>(CompletePixelProbe(state, capture_generation));
    ReleasePixelProbeResources(state.dx12.pixel_probe);
    return true;
}

void ReleaseDevice(RenderState& device) {
    if (device.fence_event != nullptr) {
        CloseHandle(device.fence_event);
        device.fence_event = nullptr;
    }
    for (auto& frame : device.frames) Release(frame.allocator);
    device.frames.clear();
    Release(device.fence);
    Release(device.command_list);
    Release(device.shader_heap);
    Release(device.render_target_heap);
    Release(device.device);
}

void ReleaseSwapChain(EmbeddedState& state) {
    state.dx12.back_buffers_pending = false;
    state.dx12.present_thread = 0;
    state.dx12.last_present_count.reset();
    state.dx12.submitted_present_count.reset();
    ClearPendingResizeQueue(state);
    Release(state.dx12.render_queue);
    Release(state.dx12.swap_chain);
}

void CompleteResize(EmbeddedState& state, HRESULT result) {
    // DXGI leaves the old buffers and queues intact on failure, even
    // when an overlay supplied an unusable ResizeBuffers1 queue array.
    // A successful mixed-queue resize can be followed by a normal one.
    if (SUCCEEDED(result)) {
        state.dx12.submitted_present_count.reset();
        BindBufferQueues(state.source_swap_chain, state.dx12.pending_resize_queue,
            state.dx12.pending_resize_queue_valid);
    } else {
        ReportRenderEvent(state, "render.resize_failed", "Keeping the previous back buffers", result);
    }
    // Resume on the render owner, including after a failed resize that
    // kept the old buffers but retired the auxiliary channel.
    state.dx12.back_buffers_pending = true;
}

}  // namespace dx12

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
    std::scoped_lock lock(state->dx12.queue_mutex);
    state->dx12.queue_capture.Observe(GetCurrentThreadId(), queue);
}

}  // namespace ue5mem::embedded
