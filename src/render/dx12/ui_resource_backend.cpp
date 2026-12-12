#include "ui_resource_backend.hpp"
#include "shared_texture_import.hpp"

#include "anomaly/sdk/services/ui_resources.h"
#include "anomaly/ui_resource_render_backend.hpp"

#include <cstring>
#include <limits>

namespace ue5mem::embedded::dx12 {

// The cache counts both the texture and its padded upload until the copy completes.
bool EstimateUploadBytes(const anomaly::UiTextureRequest& request, std::uint64_t& upload_bytes) noexcept {
    constexpr std::uint64_t pitch_alignment = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
    constexpr std::uint64_t placement_alignment = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
    const std::uint64_t row_bytes = static_cast<std::uint64_t>(request.width) * 4U;
    if (row_bytes == 0 || row_bytes > (std::numeric_limits<std::uint64_t>::max)() -
            (pitch_alignment - 1U)) {
        return false;
    }
    const std::uint64_t row_pitch =
        ((row_bytes + pitch_alignment - 1U) / pitch_alignment) * pitch_alignment;
    if (request.height > (std::numeric_limits<std::uint64_t>::max)() / row_pitch) return false;
    const std::uint64_t aligned_rows = row_pitch * request.height;
    if (aligned_rows > (std::numeric_limits<std::uint64_t>::max)() -
            (placement_alignment - 1U)) {
        return false;
    }
    upload_bytes = ((aligned_rows + placement_alignment - 1U) / placement_alignment) *
        placement_alignment;
    return upload_bytes != 0;
}

bool CreateTexture(RenderState& state, Texture& entry, const anomaly::UiTextureRequest& request,
    const std::uint64_t maximum_upload_bytes, std::size_t& pending_upload_count) noexcept {
    if (request.format == anomaly::UiTextureFormat::SharedD3D12) {
        if (state.device == nullptr || !request.shared_d3d12_handle) return false;
        DXGI_FORMAT view_format{};
        if (FAILED(OpenSharedTexture(state.device,request.shared_d3d12_handle.get(),
                request.width,request.height,entry.texture,view_format))) return false;
        if (!state.shader_descriptors.Allocate(&entry.cpu,&entry.gpu)) return false;
        if (request.flags & ANOMALY_GPU_TEXTURE_V1_ALL_SHADER_STAGES)
            entry.read_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE|D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        const auto view = SharedTextureView(view_format,
            (request.flags & ANOMALY_GPU_TEXTURE_V1_FORCE_OPAQUE) != 0);
        state.device->CreateShaderResourceView(entry.texture.Get(),&view,entry.cpu);
        entry.release_fence = state.next_fence_value;
        entry.upload_byte_size = 0;
        entry.upload_fence = 0;
        return true;
    }
    if (state.device == nullptr || state.command_list == nullptr) return false;

    D3D12_CPU_DESCRIPTOR_HANDLE cpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE gpu{};
    if (!state.shader_descriptors.Allocate(&cpu, &gpu)) return false;
    entry.cpu = cpu;
    entry.gpu = gpu;

    D3D12_HEAP_PROPERTIES default_heap{};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC texture{};
    texture.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texture.Width = request.width;
    texture.Height = request.height;
    texture.DepthOrArraySize = 1;
    texture.MipLevels = 1;
    texture.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture.SampleDesc.Count = 1;
    texture.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    if (FAILED(state.device->CreateCommittedResource(
            &default_heap, D3D12_HEAP_FLAG_NONE, &texture,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
            IID_PPV_ARGS(entry.texture.ReleaseAndGetAddressOf())))) {
        return false;
    }

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT rows{};
    UINT64 row_bytes{};
    UINT64 upload_bytes{};
    state.device->GetCopyableFootprints(
        &texture, 0, 1, 0, &footprint, &rows, &row_bytes, &upload_bytes);
    const std::uint64_t source_row_bytes = static_cast<std::uint64_t>(request.width) * 4U;
    if (rows != request.height || row_bytes != source_row_bytes ||
        footprint.Footprint.RowPitch < source_row_bytes || upload_bytes == 0 ||
        upload_bytes > maximum_upload_bytes ||
        upload_bytes > static_cast<UINT64>((std::numeric_limits<SIZE_T>::max)())) {
        return false;
    }

    D3D12_HEAP_PROPERTIES upload_heap{};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC upload{};
    upload.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    upload.Width = upload_bytes;
    upload.Height = 1;
    upload.DepthOrArraySize = 1;
    upload.MipLevels = 1;
    upload.SampleDesc.Count = 1;
    upload.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(state.device->CreateCommittedResource(
            &upload_heap, D3D12_HEAP_FLAG_NONE, &upload,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
            IID_PPV_ARGS(entry.upload.ReleaseAndGetAddressOf())))) {
        return false;
    }
    ++pending_upload_count;

    const D3D12_RANGE read_range{};
    void* mapped{};
    if (FAILED(entry.upload->Map(0, &read_range, &mapped)) || mapped == nullptr) return false;
    const auto* source = request.encoded_bytes.data();
    auto* upload_destination = static_cast<std::uint8_t*>(mapped) + footprint.Offset;
    for (std::uint32_t row{}; row < request.height; ++row) {
        std::memcpy(
            upload_destination + static_cast<std::size_t>(row) * footprint.Footprint.RowPitch,
            source + static_cast<std::size_t>(row) * source_row_bytes,
            static_cast<std::size_t>(source_row_bytes));
    }
    const D3D12_RANGE written_range{0, static_cast<SIZE_T>(upload_bytes)};
    entry.upload->Unmap(0, &written_range);

    D3D12_TEXTURE_COPY_LOCATION destination{};
    destination.pResource = entry.texture.Get();
    destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    destination.SubresourceIndex = 0;
    D3D12_TEXTURE_COPY_LOCATION source_location{};
    source_location.pResource = entry.upload.Get();
    source_location.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    source_location.PlacedFootprint = footprint;
    state.command_list->CopyTextureRegion(
        &destination, 0, 0, 0, &source_location, nullptr);

    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = entry.texture.Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    state.command_list->ResourceBarrier(1, &barrier);

    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Texture2D.MipLevels = 1;
    state.device->CreateShaderResourceView(entry.texture.Get(), &view, entry.cpu);
    entry.release_fence = state.next_fence_value;
    entry.upload_fence = state.next_fence_value;
    entry.upload_byte_size = upload_bytes;
    return true;
}

bool CanRebuildFontAtlas(const RenderState& state) noexcept {
    if (state.fence == nullptr || FAILED(state.device->GetDeviceRemovedReason())) {
        return false;
    }
    const std::uint64_t completed = state.fence->GetCompletedValue();
    for (const FrameContext& frame : state.frames) {
        if (frame.fence_value != 0 && completed < frame.fence_value) return false;
    }
    return true;
}

}  // namespace ue5mem::embedded::dx12
