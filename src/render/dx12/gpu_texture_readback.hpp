#pragma once
#include "anomaly/ui_resource_render_backend.hpp"
#include <d3d12.h>
#include <wrl/client.h>
#include <condition_variable>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <functional>
#include <mutex>

namespace ue5mem::embedded {
// Render submits on the producer's graphics queue. Worker alone waits, maps
// and copies pixels. Submitted allocations stay owned until their fence ends.
struct TextureReadbackRequest {
    std::shared_ptr<anomaly::PluginScope> scope;
    anomaly::UiResourceHandle handle;
    std::mutex mutex;
    std::condition_variable ready;
    bool cancelled{},prepared{};
    std::function<bool(std::span<std::uint8_t>)> consume;
    void Cancel() noexcept {
        { std::scoped_lock lock(mutex); cancelled = true; }
        ready.notify_all();
    }
    bool Cancelled() { std::scoped_lock lock(mutex); return cancelled || (scope && scope->SourcesFrozen()); }
    void Publish(std::function<bool(std::span<std::uint8_t>)> value = {}) {
        { std::scoped_lock lock(mutex); consume = std::move(value); prepared = true; }
        ready.notify_all();
    }
};

struct TextureReadbackGpu {
    template<class T> using Com = Microsoft::WRL::ComPtr<T>;
    Com<ID3D12Device> device;
    Com<ID3D12Resource> source,buffer;
    Com<ID3D12CommandAllocator> allocator;
    Com<ID3D12GraphicsCommandList> list;
    Com<ID3D12Fence> fence;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 bytes{};
    bool submitted{},unfenced{};
    bool Finished() const noexcept {
        return FAILED(device->GetDeviceRemovedReason()) ||
            (submitted && !unfenced && fence->GetCompletedValue() >= 1);
    }
    bool Submit(ID3D12Device* owner,ID3D12CommandQueue* queue,
        ID3D12Resource* texture,D3D12_RESOURCE_STATES before) noexcept {
        device = owner; source = texture;
        const auto desc = source->GetDesc();
        if (desc.Width > 4096 || desc.Height > 4096 || desc.DepthOrArraySize != 1 || desc.MipLevels != 1 || desc.SampleDesc.Count != 1) return false;
        switch (desc.Format) {
        case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_TYPELESS: break;
        default: return false;
        }
        UINT rows{}; UINT64 row_bytes{};
        device->GetCopyableFootprints(&desc,0,1,0,&footprint,&rows,&row_bytes,&bytes);
        if (!bytes || bytes > 64ULL*1024*1024 || rows != desc.Height || row_bytes != desc.Width*4) return false;
        D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC staging{}; staging.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        staging.Width = bytes; staging.Height = 1; staging.DepthOrArraySize = 1;
        staging.MipLevels = 1; staging.SampleDesc.Count = 1; staging.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&staging,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&buffer))) ||
            FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&allocator))) ||
            FAILED(device->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,allocator.Get(),nullptr,IID_PPV_ARGS(&list))) ||
            FAILED(device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)))) return false;
        D3D12_RESOURCE_BARRIER barrier{}; barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = source.Get(); barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = before; barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        list->ResourceBarrier(1,&barrier);
        D3D12_TEXTURE_COPY_LOCATION from{},to{};
        from.pResource = source.Get(); from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        to.pResource = buffer.Get(); to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; to.PlacedFootprint = footprint;
        list->CopyTextureRegion(&to,0,0,0,&from,nullptr);
        std::swap(barrier.Transition.StateBefore,barrier.Transition.StateAfter); list->ResourceBarrier(1,&barrier);
        if (FAILED(list->Close())) return false;
        ID3D12CommandList* commands[]{list.Get()}; queue->ExecuteCommandLists(1,commands);
        submitted = true; unfenced = FAILED(queue->Signal(fence.Get(),1));
        return !unfenced;
    }
    bool Read(std::span<std::uint8_t> destination,TextureReadbackRequest& request) noexcept {
        const auto deadline = std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while (!Finished()) {
            std::unique_lock lock(request.mutex);
            if (request.cancelled || request.ready.wait_until(lock,std::min(deadline,std::chrono::steady_clock::now()+std::chrono::milliseconds(10)),[&]{ return request.cancelled || (request.scope && request.scope->SourcesFrozen()); }) ||
                std::chrono::steady_clock::now() >= deadline) return false;
        }
        if (request.Cancelled() || FAILED(device->GetDeviceRemovedReason()) || fence->GetCompletedValue() == UINT64_MAX) return false;
        const auto width = footprint.Footprint.Width,height = footprint.Footprint.Height;
        if (destination.size() != static_cast<std::size_t>(width)*height*4) return false;
        void* mapped{}; const D3D12_RANGE range{0,static_cast<SIZE_T>(bytes)};
        if (FAILED(buffer->Map(0,&range,&mapped)) || !mapped) return false;
        const auto* pixels = static_cast<const std::uint8_t*>(mapped)+footprint.Offset;
        const auto format = source->GetDesc().Format;
        const bool bgra = format == DXGI_FORMAT_B8G8R8A8_UNORM || format == DXGI_FORMAT_B8G8R8A8_TYPELESS;
        for (UINT y = 0; y < height; ++y) {
            const auto* row = pixels+static_cast<std::size_t>(y)*footprint.Footprint.RowPitch;
            auto* out = destination.data()+static_cast<std::size_t>(y)*width*4;
            std::memcpy(out,row,static_cast<std::size_t>(width)*4);
            for (UINT x = 0; x < width; ++x) { if (bgra) std::swap(out[x*4],out[x*4+2]); out[x*4+3] = 255; }
        }
        const D3D12_RANGE written{}; buffer->Unmap(0,&written); return true;
    }
};
}
