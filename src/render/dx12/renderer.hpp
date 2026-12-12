#pragma once

#include "render_state.hpp"

namespace ue5mem::embedded {
struct EmbeddedState;
class PerformanceTimer;

namespace dx12 {

struct Frame {
    Microsoft::WRL::ComPtr<ID3D12Resource> back_buffer;
    FrameContext* context{};
    std::uint64_t capture_generation{};
    bool probing{};
};

bool Initialize(EmbeddedState& state, IDXGISwapChain* swap_chain);
bool BeginFrame(EmbeddedState& state, IDXGISwapChain* swap_chain, ID3D12CommandQueue* submission,
    std::uintptr_t presented_buffer, Frame& frame, PerformanceTimer& setup_timer, bool sampled);
std::optional<UINT> TryLockSubmission(EmbeddedState& state, std::unique_lock<std::mutex>& render_lock,
    std::uintptr_t presented_buffer);
bool Submit(EmbeddedState& state, const Frame& frame,
    std::optional<UINT> submission_present, bool sampled);
bool ResolvePendingSubmission(EmbeddedState& state);
bool DrainForShutdown(EmbeddedState& state);
void ReleaseDevice(RenderState& device);
void ReleaseSwapChain(EmbeddedState& state);

bool DrainFramesForResize(EmbeddedState& state);
void ClearPendingResizeQueue(EmbeddedState& state) noexcept;
void SelectPendingResizeQueue(EmbeddedState& state, UINT present_queue_count,
    IUnknown* const* present_queues, bool validate_present_queues) noexcept;
void CompleteResize(EmbeddedState& state, HRESULT result);

}  // namespace dx12
}  // namespace ue5mem::embedded
