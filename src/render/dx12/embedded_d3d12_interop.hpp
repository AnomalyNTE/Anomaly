#pragma once

#include <Windows.h>
#include <d3d12.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <cstdint>
#include <optional>
#include <unordered_map>

namespace ue5mem::embedded {

// NVIDIA Streamline's QueryInterface contract, not a proxy object layout.
// See source/core/sl.api/internal.h and sl.interposer/*/QueryInterface.
inline constexpr GUID kStreamlineNativeInterface{
    0xadec44e2, 0x61f0, 0x45c3, {0xad, 0x9f, 0x1b, 0x37, 0x37, 0x92, 0x84, 0xff}};
inline constexpr GUID kEmbeddedPresentationQueue{
    0xd6906f7b, 0x24a6, 0x44c9, {0x82, 0x35, 0xd2, 0xc4, 0xf1, 0x98, 0x5d, 0x13}};
inline constexpr GUID kEmbeddedCreationQueue{
    0x7d9295ca, 0xec22, 0x4d3d, {0xb8, 0x8e, 0xa3, 0xbe, 0x82, 0xf2, 0x3b, 0xac}};

// Buffer epochs start at one. A zero tag excludes only the buffers from
// an unsupported ResizeBuffers1, including when another layer replaces them.
inline constexpr GUID kBackBufferEpoch{
    0xb59169c7, 0x0ac4, 0x47ac, {0x93, 0xe8, 0x5f, 0x32, 0xb8, 0x70, 0x69, 0x92}};
inline constexpr UINT64 kUnsupportedQueueEpoch{};

inline std::optional<UINT64> BackBufferEpoch(ID3D12Resource* buffer) noexcept {
    UINT64 observed{};
    UINT size = sizeof(observed);
    if (FAILED(buffer->GetPrivateData(kBackBufferEpoch, &size, &observed))) return std::nullopt;
    return observed;
}

// Unbound buffers carry the most recent recording ticket. Bound buffers
// need no writer discovery, including proxy textures without ALLOW_DISPLAY.
inline constexpr GUID kWriterRecording{
    0x160b3379, 0x4c39, 0x4ea5, {0x87, 0x97, 0xc4, 0x9d, 0xa7, 0x44, 0x8b, 0x11}};
inline constexpr UINT64 kBoundWriter = UINT64_MAX;

inline void BindBufferQueue(ID3D12Resource* buffer, ID3D12CommandQueue* queue) noexcept {
    if (SUCCEEDED(buffer->SetPrivateDataInterface(kEmbeddedPresentationQueue, queue))) {
        static_cast<void>(buffer->SetPrivateData(kWriterRecording, sizeof(kBoundWriter), &kBoundWriter));
    }
}

// Returns an owned reference. Native queues must receive native command lists;
// creating the latter with a proxy device would mix the two interface families.
// Do not apply this to swap chains: DLSS owns their buffers and buffer indices.
template <typename T>
[[nodiscard]] T* AcquireNativeD3D12Interface(IUnknown* source) noexcept {
    if (source == nullptr) return nullptr;
    IUnknown* native{};
    const HRESULT unwrapped = source->QueryInterface(
        kStreamlineNativeInterface, reinterpret_cast<void**>(&native));
    T* result{};
    if (SUCCEEDED(unwrapped) && native != nullptr) {
        static_cast<void>(native->QueryInterface(IID_PPV_ARGS(&result)));
        native->Release();
    } else {
        static_cast<void>(source->QueryInterface(IID_PPV_ARGS(&result)));
    }
    return result;
}

// A queue supplied to ResizeBuffers1 belongs to those particular buffers.
// Store it on the resources too: a resize outside our callbacks invalidates
// the binding automatically, even if DXGI reuses the same addresses.
inline void BindBufferQueues(IDXGISwapChain* swap_chain, ID3D12CommandQueue* queue,
                             bool supported = true) noexcept {
    static_cast<void>(swap_chain->SetPrivateDataInterface(kEmbeddedPresentationQueue, queue));
    if (!queue && supported) return;
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(swap_chain->GetDesc(&desc))) return;
    for (UINT i = 0; i < desc.BufferCount; ++i) {
        Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
        if (SUCCEEDED(swap_chain->GetBuffer(i, IID_PPV_ARGS(&buffer)))) {
            if (!supported) {
                static_cast<void>(buffer->SetPrivateData(kBackBufferEpoch,
                    sizeof(kUnsupportedQueueEpoch), &kUnsupportedQueueEpoch));
            } else {
                BindBufferQueue(buffer.Get(), queue);
            }
        }
    }
}

inline void BindPresentationQueue(IDXGISwapChain* swap_chain, IUnknown* device) noexcept {
    if (swap_chain == nullptr) return;
    auto* queue = AcquireNativeD3D12Interface<ID3D12CommandQueue>(device);
    if (queue == nullptr) return; // DXGI also accepts D3D11 devices here.
    if (queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
        // A ResizeBuffers1 queue only applies to that set of buffers. Plain
        // ResizeBuffers uses the original creation queue again.
        static_cast<void>(swap_chain->SetPrivateDataInterface(kEmbeddedCreationQueue, queue));
        BindBufferQueues(swap_chain, queue);
    }
    queue->Release();
}

template <typename T>
[[nodiscard]] inline ID3D12CommandQueue* AcquirePresentationQueue(
    T* owner, REFGUID binding = kEmbeddedPresentationQueue) noexcept {
    ID3D12CommandQueue* queue{};
    UINT size = sizeof(queue);
    if (owner == nullptr || FAILED(owner->GetPrivateData(
            binding, &size, &queue))) return nullptr;
    return queue; // GetPrivateData AddRefs interfaces stored by SetPrivateDataInterface.
}

// Used for late attachment, when swap-chain creation has already happened.
// Frame generation submits on its own threads/queues; their last submission
// must not replace the queue observed on the application's Present thread.
// The caller holds EmbeddedState::queue_mutex for every operation.
class EmbeddedQueueCapture final {
public:
    void Observe(DWORD thread, ID3D12CommandQueue* queue) {
        auto& observed = threads_[thread];
        if (observed.Get() != queue) observed = queue;
        if (latest_.Get() != queue) latest_ = queue;
    }
    [[nodiscard]] ID3D12CommandQueue* Acquire(DWORD thread) const noexcept {
        const auto found = threads_.find(thread);
        return AcquireNativeD3D12Interface<ID3D12CommandQueue>(
            found != threads_.end() ? found->second.Get() : latest_.Get());
    }
    void Clear() noexcept {
        threads_.clear();
        latest_.Reset();
    }

private:
    std::unordered_map<DWORD, Microsoft::WRL::ComPtr<ID3D12CommandQueue>> threads_;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> latest_;
};

} // namespace ue5mem::embedded
