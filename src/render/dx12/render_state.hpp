#pragma once

#include "embedded_d3d12_interop.hpp"
#include "frame_aux.hpp"
#include "shader_resource_descriptor_allocator.hpp"
#include "smoke_probe_policy.hpp"

#include <atomic>
#include <mutex>
#include <optional>
#include <vector>

namespace ue5mem::embedded::dx12 {

struct FrameContext {
    ID3D12CommandAllocator* allocator{};
    D3D12_CPU_DESCRIPTOR_HANDLE render_target{};
    UINT64 fence_value{};
    bool queue_confirmed{};
};

struct PixelProbeState {
    ID3D12Resource* before_overlay{};
    ID3D12Resource* after_overlay{};
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT row_count{};
    UINT64 row_size_bytes{};
    UINT64 total_bytes{};
    UINT64 fence_value{};
    SmokeProbePolicy policy;
    SmokeProbeTicket ticket;
    bool command_recorded{};
    bool pending{};
};

struct RenderState {
    anomaly::frame_aux::Channel frame_aux;
    std::mutex queue_mutex;
    EmbeddedQueueCapture queue_capture;
    ID3D12CommandQueue* render_queue{};
    ID3D12CommandQueue* pending_resize_queue{};
    bool pending_resize_queue_valid{true};
    IDXGISwapChain3* swap_chain{};
    ID3D12Device* device{};
    ID3D12DescriptorHeap* render_target_heap{};
    ID3D12DescriptorHeap* shader_heap{};
    ShaderResourceDescriptorAllocator shader_descriptors;
    ID3D12GraphicsCommandList* command_list{};
    ID3D12Fence* fence{};
    HANDLE fence_event{};
    std::vector<FrameContext> frames;
    UINT64 back_buffer_epoch{};
    bool back_buffers_pending{};
    std::atomic<DWORD> present_thread{};
    std::atomic<ULONGLONG> next_buffer_probe_ms{};
    std::optional<UINT> last_present_count;
    std::optional<UINT> submitted_present_count;
    UINT64 next_fence_value{1};
    bool submission_unfenced{};
    PixelProbeState pixel_probe;
    bool initialized{};
};

}  // namespace ue5mem::embedded::dx12
