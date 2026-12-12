#pragma once

#include "render_state.hpp"

namespace anomaly { struct UiTextureRequest; }

namespace ue5mem::embedded::dx12 {

struct Texture {
    Microsoft::WRL::ComPtr<ID3D12Resource> texture;
    Microsoft::WRL::ComPtr<ID3D12Resource> upload;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE gpu{};
    std::uint64_t upload_byte_size{};
    std::uint64_t release_fence{};
    std::uint64_t upload_fence{};
    D3D12_RESOURCE_STATES read_state{D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
};

bool EstimateUploadBytes(const anomaly::UiTextureRequest& request, std::uint64_t& upload_bytes) noexcept;
bool CreateTexture(RenderState& state, Texture& entry, const anomaly::UiTextureRequest& request,
    std::uint64_t maximum_upload_bytes, std::size_t& pending_upload_count) noexcept;
bool CanRebuildFontAtlas(const RenderState& state) noexcept;

}  // namespace ue5mem::embedded::dx12
