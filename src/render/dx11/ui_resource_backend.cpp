#include "ui_resource_backend.hpp"
#include "anomaly/ui_resource_render_backend.hpp"

namespace ue5mem::embedded::dx11 {

// Creates an immutable texture directly from the decoded pixels. There is
// no staging resource to account for, no copy to record and no fence to
// wait on before the view can be drawn with.
bool CreateTexture(ID3D11Device* device, Texture& entry,
    const anomaly::UiTextureRequest& request) noexcept {
    if (device == nullptr) return false;
    D3D11_TEXTURE2D_DESC description{};
    description.Width = request.width;
    description.Height = request.height;
    description.MipLevels = 1;
    description.ArraySize = 1;
    description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    description.SampleDesc.Count = 1;
    description.Usage = D3D11_USAGE_IMMUTABLE;
    description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA data{};
    data.pSysMem = request.encoded_bytes.data();
    data.SysMemPitch = request.width * 4U;
    if (FAILED(device->CreateTexture2D(
            &description, &data, entry.texture.ReleaseAndGetAddressOf()))) {
        return false;
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    view.Texture2D.MipLevels = 1;
    if (FAILED(device->CreateShaderResourceView(
            entry.texture.Get(), &view,
            entry.view.ReleaseAndGetAddressOf()))) {
        entry.texture.Reset();
        return false;
    }
    return true;
}

}  // namespace ue5mem::embedded::dx11
