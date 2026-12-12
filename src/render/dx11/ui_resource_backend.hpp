#pragma once

#include <d3d11.h>
#include <wrl/client.h>

namespace anomaly { struct UiTextureRequest; }

namespace ue5mem::embedded::dx11 {

struct Texture {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
};

bool CreateTexture(ID3D11Device* device, Texture& entry,
    const anomaly::UiTextureRequest& request) noexcept;

}  // namespace ue5mem::embedded::dx11
