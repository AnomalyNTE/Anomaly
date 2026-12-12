#pragma once

#include <d3d11.h>

namespace ue5mem::embedded::dx11 {

struct RenderState {
    ID3D11Device* device{};
    ID3D11DeviceContext* context{};
    bool initialized{};
};

}  // namespace ue5mem::embedded::dx11
