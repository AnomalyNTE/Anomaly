#include "render/liquid_glass_internal.hpp"

#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <utility>

namespace anomaly::glass {
namespace {

using namespace detail;
using Microsoft::WRL::ComPtr;

struct RenderTarget final {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> view;
    ComPtr<ID3D11ShaderResourceView> resource;
    UINT width{};
    UINT height{};
};

struct Renderer final {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11VertexShader> full_screen;
    ComPtr<ID3D11VertexShader> quad;
    ComPtr<ID3D11PixelShader> downsample;
    ComPtr<ID3D11PixelShader> blur;
    ComPtr<ID3D11PixelShader> glass;
    ComPtr<ID3D11Buffer> glass_constants;
    ComPtr<ID3D11Buffer> pass_constants;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11BlendState> opaque;
    ComPtr<ID3D11BlendState> blend;
    ComPtr<ID3D11RasterizerState> pass_rasterizer;
    ComPtr<ID3D11DepthStencilState> depth_off;
    ComPtr<ID3D11Texture2D> backdrop;
    ComPtr<ID3D11ShaderResourceView> backdrop_view;
    UINT backdrop_width{};
    UINT backdrop_height{};
    DXGI_FORMAT backdrop_format{DXGI_FORMAT_UNKNOWN};
    RenderTarget half;
    RenderTarget half_scratch;
    RenderTarget quarter;
    RenderTarget scratch;
    int captured_frame{-1};
    std::array<ComPtr<ID3D11Texture2D>, 4> desktop_layer;
    std::array<ComPtr<ID3D11ShaderResourceView>, 3> desktop_views;
    bool desktop_sharp{};
    bool desktop_blur{};
};

std::unique_ptr<Renderer> g_renderer;

bool CreateTarget(ID3D11Device* device, RenderTarget& target,
    const UINT width, const UINT height) noexcept {
    if (target.texture != nullptr && target.width == width && target.height == height) {
        return true;
    }
    target = {};
    D3D11_TEXTURE2D_DESC description{};
    description.Width = width;
    description.Height = height;
    description.MipLevels = 1;
    description.ArraySize = 1;
    description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    description.SampleDesc.Count = 1;
    description.Usage = D3D11_USAGE_DEFAULT;
    description.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device->CreateTexture2D(&description, nullptr, &target.texture)) ||
        FAILED(device->CreateRenderTargetView(target.texture.Get(), nullptr, &target.view)) ||
        FAILED(device->CreateShaderResourceView(
            target.texture.Get(), nullptr, &target.resource))) {
        target = {};
        return false;
    }
    target.width = width;
    target.height = height;
    return true;
}

bool EnsureTargets(Renderer& renderer, const D3D11_TEXTURE2D_DESC& source) noexcept {
    if (renderer.backdrop == nullptr || renderer.backdrop_width != source.Width ||
        renderer.backdrop_height != source.Height ||
        renderer.backdrop_format != source.Format) {
        renderer.backdrop.Reset();
        renderer.backdrop_view.Reset();
        D3D11_TEXTURE2D_DESC description{};
        description.Width = source.Width;
        description.Height = source.Height;
        description.MipLevels = 1;
        description.ArraySize = 1;
        description.Format = source.Format;
        description.SampleDesc.Count = 1;
        description.Usage = D3D11_USAGE_DEFAULT;
        description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(renderer.device->CreateTexture2D(
                &description, nullptr, &renderer.backdrop)) ||
            FAILED(renderer.device->CreateShaderResourceView(
                renderer.backdrop.Get(), nullptr, &renderer.backdrop_view))) {
            renderer.backdrop.Reset();
            renderer.backdrop_view.Reset();
            return false;
        }
        renderer.backdrop_width = source.Width;
        renderer.backdrop_height = source.Height;
        renderer.backdrop_format = source.Format;
    }
    const UINT half_width = (std::max)(1U, (source.Width + 1U) / 2U);
    const UINT half_height = (std::max)(1U, (source.Height + 1U) / 2U);
    const UINT quarter_width = (std::max)(1U, (source.Width + 3U) / 4U);
    const UINT quarter_height = (std::max)(1U, (source.Height + 3U) / 4U);
    return CreateTarget(renderer.device.Get(), renderer.half, half_width, half_height) &&
        CreateTarget(renderer.device.Get(), renderer.half_scratch, half_width, half_height) &&
        CreateTarget(renderer.device.Get(), renderer.quarter, quarter_width, quarter_height) &&
        CreateTarget(renderer.device.Get(), renderer.scratch, quarter_width, quarter_height);
}

template <typename T>
void Upload(ID3D11DeviceContext* context, ID3D11Buffer* buffer, const T& value) noexcept {
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(context->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        std::memcpy(mapped.pData, &value, sizeof(T));
        context->Unmap(buffer, 0);
    }
}

void CaptureCallback(const ImDrawList*, const ImDrawCmd* draw_command) {
    const auto* command = static_cast<const Command*>(draw_command->UserCallbackData);
    if (command == nullptr) return;
    Renderer* const renderer = g_renderer.get();
    if (renderer == nullptr) return;
    ID3D11DeviceContext* const context = renderer->context.Get();
    ComPtr<ID3D11RenderTargetView> output;
    ComPtr<ID3D11DepthStencilView> depth;
    context->OMGetRenderTargets(1, &output, &depth);
    if (output == nullptr) return;
    ComPtr<ID3D11Resource> resource;
    output->GetResource(&resource);
    ComPtr<ID3D11Texture2D> texture;
    if (resource == nullptr || FAILED(resource.As(&texture))) return;
    D3D11_TEXTURE2D_DESC description{};
    texture->GetDesc(&description);
    if (description.SampleDesc.Count != 1 || !EnsureTargets(*renderer, description)) return;

    const CapturePlan plan = PlanCapture(*command, {description.Width, description.Height},
        {renderer->half.width, renderer->half.height}, {renderer->quarter.width, renderer->quarter.height});
    if (!HasPixels(plan.copy)) return;
    ID3D11ShaderResourceView* const unbound[3]{};
    context->PSSetShaderResources(0, 3, unbound);
    const RECT& r = plan.copy;
    if (r.left == 0 && r.top == 0 && r.right == static_cast<LONG>(description.Width) &&
        r.bottom == static_cast<LONG>(description.Height)) {
        context->CopyResource(renderer->backdrop.Get(), texture.Get());
    } else {
        const D3D11_BOX box{static_cast<UINT>(r.left), static_cast<UINT>(r.top), 0,
            static_cast<UINT>(r.right), static_cast<UINT>(r.bottom), 1};
        context->CopySubresourceRegion(renderer->backdrop.Get(), 0, box.left, box.top, 0, texture.Get(), 0, &box);
    }
    renderer->desktop_sharp = false;
    if (!command->blur) {
        renderer->captured_frame = command->frame;
        return;
    }

    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(renderer->full_screen.Get(), nullptr, 0);
    context->PSSetSamplers(0, 1, renderer->sampler.GetAddressOf());
    const float blend_factor[4]{};
    context->OMSetBlendState(renderer->opaque.Get(), blend_factor, 0xffffffffU);
    context->OMSetDepthStencilState(renderer->depth_off.Get(), 0);
    context->RSSetState(renderer->pass_rasterizer.Get());
    context->PSSetConstantBuffers(0, 1, renderer->pass_constants.GetAddressOf());
    const RenderTarget* const levels[LevelCount]{nullptr, &renderer->half, &renderer->half_scratch,
        &renderer->quarter, &renderer->scratch};
    // Consecutive glass callbacks skip ImGui's state reset. Preserve its viewport
    // across the blur chain and only rebind when the pass resolution changes.
    UINT viewport_count = 1;
    D3D11_VIEWPORT output_viewport{};
    context->RSGetViewports(&viewport_count, &output_viewport);
    Extent viewport_size{};
    for (std::size_t i = 0; i < plan.count; ++i) {
        if (!HasPixels(plan.passes[i])) continue;
        const BlurPass& pass = kBlurPasses[i];
        const RenderTarget* source = levels[pass.source];
        const RenderTarget& target = *levels[pass.target];
        ID3D11ShaderResourceView* srv = source ? source->resource.Get() : renderer->backdrop_view.Get();
        context->PSSetShaderResources(0, 3, unbound);
        context->OMSetRenderTargets(1, target.view.GetAddressOf(), nullptr);
        if (target.width != viewport_size.width || target.height != viewport_size.height) {
            const D3D11_VIEWPORT viewport{0.0f, 0.0f, static_cast<float>(target.width),
                static_cast<float>(target.height), 0.0f, 1.0f};
            context->RSSetViewports(1, &viewport);
            viewport_size = {target.width, target.height};
        }
        PassConstants constants;
        constants.texel[0] = 1.0f / static_cast<float>(source ? source->width : description.Width);
        constants.texel[1] = 1.0f / static_cast<float>(source ? source->height : description.Height);
        constants.texel[2] = pass.dx;
        constants.texel[3] = pass.dy;
        constants.pass[0] = pass.spread;
        Upload(context, renderer->pass_constants.Get(), constants);
        context->PSSetShader(pass.spread ? renderer->blur.Get() : renderer->downsample.Get(), nullptr, 0);
        context->PSSetShaderResources(0, 1, &srv);
        context->RSSetScissorRects(1, &plan.passes[i]);
        context->Draw(3, 0);
    }
    context->PSSetShaderResources(0, 3, unbound);
    context->OMSetRenderTargets(1, output.GetAddressOf(), depth.Get());
    context->RSSetViewports(1, &output_viewport);
    renderer->captured_frame = command->frame;
    renderer->desktop_blur = false;
}

void SurfaceCallback(const ImDrawList*, const ImDrawCmd* draw_command) {
    const auto* const command = static_cast<const Command*>(draw_command->UserCallbackData);
    if (command == nullptr) return;
    Renderer* const renderer = g_renderer.get();
    if (renderer == nullptr) return;
    ID3D11DeviceContext* const context = renderer->context.Get();
    UINT viewport_count = 1;
    D3D11_VIEWPORT viewport{};
    context->RSGetViewports(&viewport_count, &viewport);
    if (viewport_count == 0 || viewport.Width <= 0.0f || viewport.Height <= 0.0f) return;
    GlassConstants constants = command->constants;
    constants.screen[0] = viewport.Width;
    constants.screen[1] = viewport.Height;
    constants.screen[2] = 1.0f / viewport.Width;
    constants.screen[3] = 1.0f / viewport.Height;
    const bool backdrop_ready = renderer->captured_frame == command->frame &&
        renderer->backdrop_view != nullptr &&
        static_cast<float>(renderer->backdrop_width) == viewport.Width &&
        static_cast<float>(renderer->backdrop_height) == viewport.Height;
    if (!backdrop_ready) {
        // Nothing was captured for this frame: draw the tint alone rather than
        // refracting a stale picture.
        constants.tint[3] = 1.0f;
        constants.light[3] = 1.0f;
    }
    Upload(context, renderer->glass_constants.Get(), constants);
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    context->VSSetShader(renderer->quad.Get(), nullptr, 0);
    context->PSSetShader(renderer->glass.Get(), nullptr, 0);
    context->VSSetConstantBuffers(0, 1, renderer->glass_constants.GetAddressOf());
    context->PSSetConstantBuffers(0, 1, renderer->glass_constants.GetAddressOf());
    ID3D11ShaderResourceView* resources[3]{};
    if (backdrop_ready) {
        resources[0] = renderer->desktop_sharp ? renderer->desktop_views[0].Get() : renderer->backdrop_view.Get();
        resources[1] = renderer->desktop_blur ? renderer->desktop_views[2].Get() : renderer->quarter.resource.Get();
        resources[2] = renderer->desktop_blur ? renderer->desktop_views[1].Get() : renderer->half.resource.Get();
    }
    context->PSSetShaderResources(0, 3, resources);
    context->PSSetSamplers(0, 1, renderer->sampler.GetAddressOf());
    const float blend_factor[4]{};
    context->OMSetBlendState(renderer->blend.Get(), blend_factor, 0xffffffffU);
    D3D11_RECT scissor{0, 0, static_cast<LONG>(viewport.Width),
        static_cast<LONG>(viewport.Height)};
    if (command->clip) {
        scissor.left = (std::max)(0L, static_cast<LONG>(draw_command->ClipRect.x));
        scissor.top = (std::max)(0L, static_cast<LONG>(draw_command->ClipRect.y));
        scissor.right = (std::min)(scissor.right, static_cast<LONG>(draw_command->ClipRect.z));
        scissor.bottom = (std::min)(scissor.bottom, static_cast<LONG>(draw_command->ClipRect.w));
        if (scissor.right <= scissor.left || scissor.bottom <= scissor.top) return;
    }
    context->RSSetScissorRects(1, &scissor);
    context->Draw(4, 0);
    ID3D11ShaderResourceView* const unbound[3]{};
    context->PSSetShaderResources(0, 3, unbound);
}

}  // namespace

bool InitializeRenderer(ID3D11Device* device, ID3D11DeviceContext* context,
    const bool palette_tint) noexcept {
    ShutdownRenderer();
    if (device == nullptr || context == nullptr) return false;
    try {
        auto renderer = std::make_unique<Renderer>();
        renderer->device = device;
        renderer->context = context;
        g_palette_tint = palette_tint;
        if (FAILED(device->CreateVertexShader(full_screen_vs.data(), full_screen_vs.size(),
                nullptr, &renderer->full_screen)) ||
            FAILED(device->CreateVertexShader(surface_vs.data(), surface_vs.size(),
                nullptr, &renderer->quad)) ||
            FAILED(device->CreatePixelShader(downsample_ps.data(), downsample_ps.size(),
                nullptr, &renderer->downsample)) ||
            FAILED(device->CreatePixelShader(blur_ps.data(), blur_ps.size(),
                nullptr, &renderer->blur)) ||
            FAILED(device->CreatePixelShader(surface_ps.data(), surface_ps.size(),
                nullptr, &renderer->glass))) {
            return false;
        }
        D3D11_BUFFER_DESC buffer{};
        buffer.Usage = D3D11_USAGE_DYNAMIC;
        buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        buffer.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        buffer.ByteWidth = sizeof(GlassConstants);
        if (FAILED(device->CreateBuffer(&buffer, nullptr, &renderer->glass_constants))) return false;
        buffer.ByteWidth = sizeof(PassConstants);
        if (FAILED(device->CreateBuffer(&buffer, nullptr, &renderer->pass_constants))) return false;

        D3D11_SAMPLER_DESC sampler{};
        sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampler.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampler.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
        sampler.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(device->CreateSamplerState(&sampler, &renderer->sampler))) return false;

        D3D11_BLEND_DESC blend{};
        blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(device->CreateBlendState(&blend, &renderer->opaque))) return false;
        blend.RenderTarget[0].BlendEnable = TRUE;
        blend.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
        blend.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        blend.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        blend.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        blend.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        blend.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        if (FAILED(device->CreateBlendState(&blend, &renderer->blend))) return false;

        D3D11_RASTERIZER_DESC raster{};
        raster.FillMode = D3D11_FILL_SOLID;
        raster.CullMode = D3D11_CULL_NONE;
        raster.DepthClipEnable = TRUE;
        raster.ScissorEnable = TRUE;
        if (FAILED(device->CreateRasterizerState(&raster, &renderer->pass_rasterizer))) return false;

        D3D11_DEPTH_STENCIL_DESC depth{};
        depth.DepthEnable = FALSE;
        depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
        depth.DepthFunc = D3D11_COMPARISON_ALWAYS;
        if (FAILED(device->CreateDepthStencilState(&depth, &renderer->depth_off))) return false;
        g_renderer = std::move(renderer);
        g_callbacks = {CaptureCallback, SurfaceCallback, []() noexcept { g_renderer.reset(); }};
        return true;
    } catch (...) {
        return false;
    }
}

bool SaveDesktopLayer(ID3D11RenderTargetView* target) noexcept {
    Renderer* const renderer = g_renderer.get();
    if (!renderer || !target || renderer->captured_frame != ImGui::GetFrameCount()) return false;
    ComPtr<ID3D11Resource> color;
    target->GetResource(&color);
    const std::array<ID3D11Resource*, 4> inputs{
        color.Get(), renderer->backdrop.Get(), renderer->half.texture.Get(), renderer->quarter.texture.Get()};
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        D3D11_TEXTURE2D_DESC desc{};
        static_cast<ID3D11Texture2D*>(inputs[i])->GetDesc(&desc);
        auto& saved = renderer->desktop_layer[i];
        D3D11_TEXTURE2D_DESC previous{};
        if (saved) saved->GetDesc(&previous);
        if (previous.Width != desc.Width || previous.Height != desc.Height || previous.Format != desc.Format) {
            desc.BindFlags = i == 0 ? 0 : D3D11_BIND_SHADER_RESOURCE;
            desc.MiscFlags = 0;
            saved.Reset();
            if (FAILED(renderer->device->CreateTexture2D(&desc, nullptr, &saved))) return false;
            if (i != 0 && FAILED(renderer->device->CreateShaderResourceView(
                    saved.Get(), nullptr, renderer->desktop_views[i - 1].ReleaseAndGetAddressOf()))) {
                saved.Reset();
                return false;
            }
        }
        renderer->context->CopyResource(saved.Get(), inputs[i]);
    }
    return true;
}

void RestoreDesktopLayer(ID3D11RenderTargetView* target, const RECT& area) noexcept {
    Renderer& renderer = *g_renderer;
    ComPtr<ID3D11Resource> color;
    target->GetResource(&color);
    const D3D11_BOX box{static_cast<UINT>(area.left), static_cast<UINT>(area.top), 0,
        static_cast<UINT>(area.right), static_cast<UINT>(area.bottom), 1};
    renderer.context->CopySubresourceRegion(color.Get(), 0, box.left, box.top, 0,
        renderer.desktop_layer[0].Get(), 0, &box);
    renderer.desktop_sharp = true;
    renderer.desktop_blur = true;
    renderer.captured_frame = ImGui::GetFrameCount();
}

}  // namespace anomaly::glass
