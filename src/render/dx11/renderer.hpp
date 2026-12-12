#pragma once

#include "render_state.hpp"
#include <wrl/client.h>

namespace ue5mem::embedded {
struct EmbeddedState;

namespace dx11 {

using RenderTarget = Microsoft::WRL::ComPtr<ID3D11RenderTargetView>;

bool Initialize(EmbeddedState& state, IDXGISwapChain* swap_chain, RenderTarget& target);
bool AcquireTarget(IDXGISwapChain* chain, ID3D11Device* device, RenderTarget& target);
void Submit(ID3D11DeviceContext* context, const RenderTarget& target);

}  // namespace dx11
}  // namespace ue5mem::embedded
