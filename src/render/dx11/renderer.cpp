#include "renderer.hpp"
#include "render/renderer_internal.hpp"
#include "anomaly/liquid_glass.hpp"

#include <backends/imgui_impl_dx11.h>
#include <imgui.h>

namespace ue5mem::embedded::dx11 {

bool AcquireTarget(IDXGISwapChain* chain, ID3D11Device* device, RenderTarget& target) {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    return SUCCEEDED(chain->GetBuffer(0, IID_PPV_ARGS(&texture))) &&
        SUCCEEDED(device->CreateRenderTargetView(texture.Get(), nullptr, &target));
}

// Brings the overlay up on a swap chain owned by a D3D11 device.
//
// Far smaller than the D3D12 path because the immediate context is the entire
// submission model: no command queue to capture, no allocators, no fences, no
// resource barriers, and one render target view instead of a descriptor heap.
bool Initialize(EmbeddedState& state, IDXGISwapChain* swap_chain, RenderTarget& target) {
    ID3D11Device* device{};
    DXGI_SWAP_CHAIN_DESC description{};
    if (FAILED(swap_chain->GetDevice(IID_PPV_ARGS(&device))) || device == nullptr ||
        FAILED(swap_chain->GetDesc(&description)) || description.BufferCount == 0 ||
        description.OutputWindow == nullptr) {
        Release(device);
        ReportEmbeddedGate(
            state, "swap chain is not a usable D3D11 target",
            DescribeSwapChainApi(swap_chain));
        state.renderer = RendererLifecycle::Cold;
        return false;
    }
    const auto output_area = ValidateOutputWindow(state, description.OutputWindow);
    if (output_area == 0) {
        Release(device);
        state.renderer = RendererLifecycle::Cold;
        return false;
    }
    // A shader-input-only chain can be visible and as large as the game's
    // window. Verify the first frame before installing input or publishing UI.
    if (!AcquireTarget(swap_chain, device, target)) {
        Release(device);
        state.renderer = RendererLifecycle::Cold;
        return false;
    }
    state.dx11.device = device;
    device->GetImmediateContext(&state.dx11.context);
    swap_chain->AddRef();
    state.source_swap_chain = swap_chain;
    state.window = description.OutputWindow;
    state.render_target_format = description.BufferDesc.Format;
    state.selected_area = output_area;
    if (state.dx11.context == nullptr) {
        ReportEmbeddedGate(state, "could not acquire the D3D11 immediate context");
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    if (!InitializeHostImGui(state)) {
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    if (!ImGui_ImplDX11_Init(state.dx11.device, state.dx11.context)) {
        static_cast<void>(ReleaseGraphics(state, RendererLifecycle::DeviceLost));
        return false;
    }
    state.dx11.initialized = true;
    state.render_api = EmbeddedRenderApi::D3D11;
    // The material needs the device that owns the back buffer the overlay draws
    // into. It is optional: without it every surface still draws its neutral
    // fallback fill, so a failure here must not take the overlay down.
    static_cast<void>(anomaly::glass::InitializeRenderer(
        state.dx11.device, state.dx11.context));
    return true;
}

void Submit(ID3D11DeviceContext* context, const RenderTarget& target) {
    // The game leaves its own targets bound. Binding the back buffer for the
    // overlay draw and nothing else is the whole of the D3D11 submission:
    // the immediate context is already ordered behind the game's work.
    //
    // ImGui's D3D11 backend restores whatever was bound when it was entered,
    // which by then is the overlay's own target, so the game's binding has
    // to be saved and put back here instead.
    ID3D11RenderTargetView* previous_targets[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    ID3D11DepthStencilView* previous_depth{};
    context->OMGetRenderTargets(
        D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, previous_targets, &previous_depth);
    context->OMSetRenderTargets(1, target.GetAddressOf(), nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    context->OMSetRenderTargets(
        D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, previous_targets, previous_depth);
    for (auto* previous : previous_targets) Release(previous);
    Release(previous_depth);
}

}  // namespace ue5mem::embedded::dx11
