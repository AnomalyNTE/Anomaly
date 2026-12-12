#include "render/liquid_glass_internal.hpp"

#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <utility>

namespace anomaly::glass {
namespace {

using namespace detail;
using Microsoft::WRL::ComPtr;

// The same material on a host whose back buffer is a D3D12 resource. Every
// command here is recorded into the list the overlay's own UI is being recorded
// on, which is what lets a surface sit under the window that owns it: the two
// callbacks below run from inside ImGui_ImplDX12_RenderDrawData.
//
// The shaders are the shipped ones, so this backend has to supply exactly what
// they expect: the sharp capture and the two blurred levels the D3D11 host
// builds (light at half resolution, heavy at quarter). The chain below mirrors
// that host pass for pass.
//
// One difference is forced by the platform: the game's back buffer carries no
// meaningful alpha, and the material treats its backdrop as premultiplied. The
// views below therefore map alpha to a constant one, which makes the sampled
// backdrop opaque exactly as it is under the D3D11 host.

struct D3d12Level final {
    ComPtr<ID3D12Resource> texture;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
    UINT width{};
    UINT height{};
};

// The descriptor layout of one frame. A root table is resolved as a whole
// range, and the GPU reads the heap when the list executes rather than when the
// command was recorded, so a table can only be shared by draws that sample the
// same texture. Every texture the chain touches therefore owns a fixed slot for
// the whole frame: several captures happen in one frame, all of them re-blur the
// same five levels in order, and rewriting a slot per pass would hand the last
// pass's source to every earlier pass in the queue.
// The first slots follow BackdropLevel so every pass can bind its source directly.
// The material's own backdrop: the sharp capture, its heavy blur and its light
// blur, the same three the D3D11 host binds.
constexpr std::size_t kGlassSurfaceFirst = LevelCount;
constexpr std::size_t kGlassDescriptorCount = kGlassSurfaceFirst + 3;
static_assert(kGlassDescriptorCount == kD3D12DescriptorCount,
    "LiquidGlass D3D12 descriptor count must match header constant");

struct D3d12Renderer final {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12RootSignature> root_signature;
    ComPtr<ID3D12PipelineState> glass;
    ComPtr<ID3D12PipelineState> downsample;
    ComPtr<ID3D12PipelineState> blur;
    ComPtr<ID3D12DescriptorHeap> rtv_heap;
    UINT rtv_stride{};
    // Root descriptors cannot address a Texture2D, so the textures live in a
    // shader-visible heap: every chain pass owns a table of its own for the one
    // texture it samples, and the last three descriptors are the material's
    // backdrop -- the sharp capture, its heavy blur and its light blur, the
    // same three the D3D11 host binds. When the host supplies a reserved block
    // inside its own shader-visible heap, srv_heap stays null and no heap
    // switching occurs during command recording.
    ComPtr<ID3D12DescriptorHeap> srv_heap;
    bool uses_host_heap{};
    UINT srv_stride{};
    D3D12_CPU_DESCRIPTOR_HANDLE srv_cpu_base{};
    D3D12_GPU_DESCRIPTOR_HANDLE srv_base{};
    D3D12_GPU_DESCRIPTOR_HANDLE surface_table{};
    ComPtr<ID3D12Resource> capture;
    D3D12_CPU_DESCRIPTOR_HANDLE capture_rtv{};
    D3d12Level half;
    D3d12Level half_scratch;
    D3d12Level quarter;
    D3d12Level quarter_scratch;
    UINT width{};
    UINT height{};
    DXGI_FORMAT format{DXGI_FORMAT_UNKNOWN};
    ID3D12GraphicsCommandList* list{};
    ID3D12Resource* back_buffer{};
    D3D12_CPU_DESCRIPTOR_HANDLE frame_rtv{};
    ID3D12DescriptorHeap* host_heap{};
    int captured_frame{-1};
    bool frame_desc_ready{};
    bool surface_pipeline_ready{};
};

std::unique_ptr<D3d12Renderer> g_d3d12;

[[nodiscard]] D3D12_RESOURCE_BARRIER MakeBarrier(ID3D12Resource* const resource,
    const D3D12_RESOURCE_STATES before, const D3D12_RESOURCE_STATES after) noexcept {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    return barrier;
}

// Alpha forced to one: the material's backdrop is opaque by contract, and the
// overlay's back buffer does not carry that in its alpha channel.
[[nodiscard]] D3D12_SHADER_RESOURCE_VIEW_DESC OpaqueTextureView(
    const DXGI_FORMAT format) noexcept {
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = format;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Shader4ComponentMapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
        0, 1, 2, D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1);
    view.Texture2D.MipLevels = 1;
    return view;
}

[[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE SrvHandle(
    const D3d12Renderer& renderer, const std::size_t slot) noexcept {
    D3D12_CPU_DESCRIPTOR_HANDLE handle{};
    handle.ptr = renderer.srv_cpu_base.ptr +
        static_cast<SIZE_T>(renderer.srv_stride) * slot;
    return handle;
}

// The table one chain pass binds: the first descriptor is the level it samples,
// the other two are never read.
[[nodiscard]] D3D12_GPU_DESCRIPTOR_HANDLE PassTable(
    const D3d12Renderer& renderer, const std::size_t slot) noexcept {
    D3D12_GPU_DESCRIPTOR_HANDLE handle{};
    handle.ptr = renderer.srv_base.ptr + static_cast<UINT64>(renderer.srv_stride) * slot;
    return handle;
}

[[nodiscard]] ComPtr<ID3D12Resource> CreateOpaqueTarget(ID3D12Device* const device,
    const UINT width, const UINT height, const DXGI_FORMAT format) noexcept {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap.CreationNodeMask = 1;
    heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC description{};
    description.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    description.Width = width;
    description.Height = height;
    description.DepthOrArraySize = 1;
    description.MipLevels = 1;
    description.Format = format;
    description.SampleDesc.Count = 1;
    description.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    description.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ComPtr<ID3D12Resource> resource;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
            IID_PPV_ARGS(&resource)))) {
        return {};
    }
    return resource;
}

[[nodiscard]] bool EnsureCapture(D3d12Renderer& renderer, const UINT width,
    const UINT height, const DXGI_FORMAT format) noexcept {
    if (renderer.capture != nullptr && renderer.width == width &&
        renderer.height == height && renderer.format == format) {
        return true;
    }
    renderer.capture.Reset();
    renderer.half = {};
    renderer.half_scratch = {};
    renderer.quarter = {};
    renderer.quarter_scratch = {};
    renderer.width = width;
    renderer.height = height;
    renderer.format = format;

    renderer.capture = CreateOpaqueTarget(renderer.device.Get(), width, height, format);
    if (renderer.capture == nullptr) return false;
    // Render-target views for the level chain, allocated from our own heap.
    const UINT half_width = (std::max)(1U, width / 2U);
    const UINT half_height = (std::max)(1U, height / 2U);
    const UINT quarter_width = (std::max)(1U, half_width / 2U);
    const UINT quarter_height = (std::max)(1U, half_height / 2U);
    const auto make_level = [&](D3d12Level& level, const UINT level_width,
                                const UINT level_height,
                                const UINT rtv_slot) -> bool {
        level.texture = CreateOpaqueTarget(
            renderer.device.Get(), level_width, level_height, format);
        if (level.texture == nullptr) return false;
        level.width = level_width;
        level.height = level_height;
        level.rtv.ptr = renderer.rtv_heap->GetCPUDescriptorHandleForHeapStart().ptr +
            static_cast<SIZE_T>(renderer.rtv_stride) * rtv_slot;
        D3D12_RENDER_TARGET_VIEW_DESC view{};
        view.Format = format;
        view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        renderer.device->CreateRenderTargetView(level.texture.Get(), &view, level.rtv);
        return true;
    };
    // slot 0 holds the capture's own target (unused after the copy), 1..4 the
    // four chain levels.
    if (!make_level(renderer.half, half_width, half_height, 1) ||
        !make_level(renderer.half_scratch, half_width, half_height, 2) ||
        !make_level(renderer.quarter, quarter_width, quarter_height, 3) ||
        !make_level(renderer.quarter_scratch, quarter_width, quarter_height, 4)) {
        return false;
    }
    const auto store = [&](const std::size_t slot, ID3D12Resource* const texture) {
        const D3D12_SHADER_RESOURCE_VIEW_DESC view = OpaqueTextureView(format);
        renderer.device->CreateShaderResourceView(texture, &view, SrvHandle(renderer, slot));
    };
    store(Sharp, renderer.capture.Get());
    store(Half, renderer.half.texture.Get());
    store(HalfScratch, renderer.half_scratch.texture.Get());
    store(Quarter, renderer.quarter.texture.Get());
    store(QuarterScratch, renderer.quarter_scratch.texture.Get());
    store(kGlassSurfaceFirst, renderer.capture.Get());
    store(kGlassSurfaceFirst + 1, renderer.quarter.texture.Get());
    store(kGlassSurfaceFirst + 2, renderer.half.texture.Get());
    return true;
}

// ImGui's D3D12 backend binds its shader-visible heap once, around the whole
// draw data, and neither its per-command path nor ImDrawCallback_ResetRenderState
// ever binds it again. Anything that switches heaps therefore has to hand the
// host's own back, or every later draw -- labels, glyphs, images -- resolves its
// texture through the material's heap.
void RestoreHostHeap(D3d12Renderer& renderer) noexcept {
    if (renderer.list == nullptr || renderer.host_heap == nullptr) return;
    ID3D12DescriptorHeap* const heaps[]{renderer.host_heap};
    renderer.list->SetDescriptorHeaps(1, heaps);
}

void D3d12Capture(const Command& command) noexcept {
    D3d12Renderer* const renderer = g_d3d12.get();
    if (renderer == nullptr || renderer->list == nullptr || renderer->back_buffer == nullptr) return;
    if (!renderer->frame_desc_ready) {
        const D3D12_RESOURCE_DESC description = renderer->back_buffer->GetDesc();
        if (description.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) return;
        if (!EnsureCapture(*renderer, static_cast<UINT>(description.Width),
                static_cast<UINT>(description.Height), description.Format)) {
            return;
        }
        renderer->frame_desc_ready = true;
    }
    const Extent full{renderer->width, renderer->height};
    const CapturePlan plan = PlanCapture(command, full, {renderer->half.width, renderer->half.height},
        {renderer->quarter.width, renderer->quarter.height});
    if (!HasPixels(plan.copy)) return;
    ID3D12GraphicsCommandList* const list = renderer->list;
    renderer->surface_pipeline_ready = false;
    D3D12_RESOURCE_BARRIER barriers[]{
        MakeBarrier(renderer->back_buffer, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE),
        MakeBarrier(renderer->capture.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST)};
    list->ResourceBarrier(2, barriers);
    const RECT& r = plan.copy;
    if (r.left == 0 && r.top == 0 && r.right == static_cast<LONG>(full.width) &&
        r.bottom == static_cast<LONG>(full.height)) {
        list->CopyResource(renderer->capture.Get(), renderer->back_buffer);
    } else {
        const D3D12_BOX box{static_cast<UINT>(r.left), static_cast<UINT>(r.top), 0,
            static_cast<UINT>(r.right), static_cast<UINT>(r.bottom), 1};
        const D3D12_TEXTURE_COPY_LOCATION src{renderer->back_buffer, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        const D3D12_TEXTURE_COPY_LOCATION dst{renderer->capture.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        list->CopyTextureRegion(&dst, box.left, box.top, 0, &src, &box);
    }
    for (auto& barrier : barriers) std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    list->ResourceBarrier(2, barriers);
    renderer->captured_frame = command.frame;
    if (!command.blur) {
        list->OMSetRenderTargets(1, &renderer->frame_rtv, FALSE, nullptr);
        return;
    }
    if (!renderer->uses_host_heap) {
        ID3D12DescriptorHeap* const heaps[]{renderer->srv_heap.Get()};
        list->SetDescriptorHeaps(1, heaps);
    }
    list->SetGraphicsRootSignature(renderer->root_signature.Get());
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    D3d12Level* const levels[LevelCount]{nullptr, &renderer->half, &renderer->half_scratch,
        &renderer->quarter, &renderer->quarter_scratch};
    ID3D12Resource* pending_rt{};
    ID3D12PipelineState* current_pso{};
    UINT current_vp_w{};
    UINT current_vp_h{};
    for (std::size_t i = 0; i < plan.count; ++i) {
        if (!HasPixels(plan.passes[i])) continue;
        const BlurPass& pass = kBlurPasses[i];
        const D3d12Level* source_level = levels[pass.source];
        const Extent source = source_level ? Extent{source_level->width, source_level->height} : full;
        D3d12Level& target = *levels[pass.target];
        ID3D12Resource* const target_resource = target.texture.Get();
        D3D12_RESOURCE_BARRIER pass_barriers[2];
        UINT barrier_count{};
        if (pending_rt != nullptr && pending_rt != target_resource) {
            pass_barriers[barrier_count++] = MakeBarrier(
                pending_rt, D3D12_RESOURCE_STATE_RENDER_TARGET,
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
        if (pending_rt != target_resource) {
            pass_barriers[barrier_count++] = MakeBarrier(
                target_resource, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                D3D12_RESOURCE_STATE_RENDER_TARGET);
        }
        if (barrier_count != 0) list->ResourceBarrier(barrier_count, pass_barriers);
        pending_rt = target_resource;

        ID3D12PipelineState* const want_pso =
            pass.spread ? renderer->blur.Get() : renderer->downsample.Get();
        if (want_pso != current_pso) {
            list->SetPipelineState(want_pso);
            current_pso = want_pso;
        }
        PassConstants constants;
        constants.texel[0] = 1.0F / static_cast<float>(source.width);
        constants.texel[1] = 1.0F / static_cast<float>(source.height);
        constants.texel[2] = pass.dx;
        constants.texel[3] = pass.dy;
        constants.pass[0] = pass.spread;
        list->SetGraphicsRoot32BitConstants(0, sizeof(constants) / sizeof(UINT), &constants, 0);
        list->SetGraphicsRootDescriptorTable(1, PassTable(*renderer, pass.source));
        list->OMSetRenderTargets(1, &target.rtv, FALSE, nullptr);
        if (target.width != current_vp_w || target.height != current_vp_h) {
            const D3D12_VIEWPORT viewport{0.0F, 0.0F, static_cast<float>(target.width),
                static_cast<float>(target.height), 0.0F, 1.0F};
            list->RSSetViewports(1, &viewport);
            current_vp_w = target.width;
            current_vp_h = target.height;
        }
        list->RSSetScissorRects(1, &plan.passes[i]);
        list->DrawInstanced(3, 1, 0, 0);
    }
    if (pending_rt != nullptr) {
        const D3D12_RESOURCE_BARRIER final_barrier = MakeBarrier(
            pending_rt, D3D12_RESOURCE_STATE_RENDER_TARGET,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        list->ResourceBarrier(1, &final_barrier);
    }
    list->OMSetRenderTargets(1, &renderer->frame_rtv, FALSE, nullptr);
    const D3D12_VIEWPORT viewport{0.0F, 0.0F, static_cast<float>(renderer->width),
        static_cast<float>(renderer->height), 0.0F, 1.0F};
    list->RSSetViewports(1, &viewport);
    if (!renderer->uses_host_heap) {
        RestoreHostHeap(*renderer);
    }
}

void D3d12Surface(const Command& command, const ImDrawCmd& draw_command) noexcept {
    D3d12Renderer* const renderer = g_d3d12.get();
    if (renderer == nullptr || renderer->list == nullptr || renderer->capture == nullptr ||
        renderer->width == 0 || renderer->height == 0) {
        return;
    }
    ID3D12GraphicsCommandList* const list = renderer->list;
    GlassConstants constants = command.constants;
    constants.screen[0] = static_cast<float>(renderer->width);
    constants.screen[1] = static_cast<float>(renderer->height);
    constants.screen[2] = 1.0F / static_cast<float>(renderer->width);
    constants.screen[3] = 1.0F / static_cast<float>(renderer->height);
    if (renderer->captured_frame != command.frame) {
        // Nothing was captured for this frame: the tint alone, as on D3D11.
        constants.tint[3] = 1.0F;
        constants.light[3] = 1.0F;
    }
    D3D12_RECT scissor{0, 0, static_cast<LONG>(renderer->width),
        static_cast<LONG>(renderer->height)};
    if (command.clip) {
        scissor.left = (std::max)(0L, static_cast<LONG>(draw_command.ClipRect.x));
        scissor.top = (std::max)(0L, static_cast<LONG>(draw_command.ClipRect.y));
        scissor.right = (std::min)(scissor.right, static_cast<LONG>(draw_command.ClipRect.z));
        scissor.bottom = (std::min)(scissor.bottom, static_cast<LONG>(draw_command.ClipRect.w));
        if (scissor.right <= scissor.left || scissor.bottom <= scissor.top) return;
    }
    const bool reuse =
        renderer->uses_host_heap && command.can_reuse_surface_state && renderer->surface_pipeline_ready;
    if (!reuse) {
        if (!renderer->uses_host_heap) {
            ID3D12DescriptorHeap* const heaps[]{renderer->srv_heap.Get()};
            list->SetDescriptorHeaps(1, heaps);
        }
        list->SetGraphicsRootSignature(renderer->root_signature.Get());
        list->SetPipelineState(renderer->glass.Get());
        list->SetGraphicsRootDescriptorTable(1, renderer->surface_table);
        list->OMSetRenderTargets(1, &renderer->frame_rtv, FALSE, nullptr);
        const D3D12_VIEWPORT viewport{0.0F, 0.0F, static_cast<float>(renderer->width),
            static_cast<float>(renderer->height), 0.0F, 1.0F};
        list->RSSetViewports(1, &viewport);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        renderer->surface_pipeline_ready = renderer->uses_host_heap;
    }
    list->SetGraphicsRoot32BitConstants(0, sizeof(constants) / sizeof(UINT), &constants, 0);
    list->RSSetScissorRects(1, &scissor);
    list->DrawInstanced(4, 1, 0, 0);
    // Hand the host's heap back: every ImGui draw after this one resolves its
    // texture through it.
    if (!renderer->uses_host_heap) {
        RestoreHostHeap(*renderer);
    }
}

void CaptureCallback(const ImDrawList*, const ImDrawCmd* draw_command) {
    const auto* command = static_cast<const Command*>(draw_command->UserCallbackData);
    if (command) D3d12Capture(*command);
}

void SurfaceCallback(const ImDrawList*, const ImDrawCmd* draw_command) {
    const auto* command = static_cast<const Command*>(draw_command->UserCallbackData);
    if (command) D3d12Surface(*command, *draw_command);
}

}  // namespace

bool InitializeRendererD3D12(ID3D12Device* const device, const DXGI_FORMAT format,
    const bool palette_tint,
    const std::size_t external_srv_cpu_ptr,
    const std::uint64_t external_srv_gpu_ptr,
    const std::uint32_t external_srv_stride) noexcept {
    ShutdownRenderer();
    if (device == nullptr || format == DXGI_FORMAT_UNKNOWN) return false;
    try {
        auto renderer = std::make_unique<D3d12Renderer>();
        renderer->device = device;
        renderer->format = format;
        g_palette_tint = palette_tint;
        // Inline uniforms are owned by the recorded command list. Blur passes set only
        // their first two float4s, and each surface supplies its full material.
        D3D12_ROOT_PARAMETER parameters[2]{};
        parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[0].Constants.Num32BitValues = sizeof(GlassConstants) / sizeof(UINT);
        parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        D3D12_DESCRIPTOR_RANGE texture_range{};
        texture_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        texture_range.NumDescriptors = 3;
        texture_range.BaseShaderRegister = 0;
        texture_range.RegisterSpace = 0;
        texture_range.OffsetInDescriptorsFromTableStart = 0;
        parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        parameters[1].DescriptorTable.NumDescriptorRanges = 1;
        parameters[1].DescriptorTable.pDescriptorRanges = &texture_range;
        parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_STATIC_SAMPLER_DESC sampler{};
        sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        sampler.BorderColor = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
        sampler.MaxLOD = D3D12_FLOAT32_MAX;
        sampler.ShaderRegister = 0;
        sampler.RegisterSpace = 0;
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_ROOT_SIGNATURE_DESC signature_description{};
        signature_description.NumParameters = 2;
        signature_description.pParameters = parameters;
        signature_description.NumStaticSamplers = 1;
        signature_description.pStaticSamplers = &sampler;
        signature_description.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
        ComPtr<ID3DBlob> signature;
        ComPtr<ID3DBlob> signature_error;
        if (FAILED(D3D12SerializeRootSignature(&signature_description,
                D3D_ROOT_SIGNATURE_VERSION_1, &signature, &signature_error))) {
            return false;
        }
        if (FAILED(device->CreateRootSignature(0, signature->GetBufferPointer(),
                signature->GetBufferSize(), IID_PPV_ARGS(&renderer->root_signature)))) {
            return false;
        }
        // Every enum is filled in explicitly: D3D12 validates them even where the
        // stage is disabled, and a zeroed field is not "no setting".
        const auto build_pipeline = [&](const void* const vertex, const std::size_t vertex_size,
            const void* const pixel, const std::size_t pixel_size,
            const bool blend) -> ComPtr<ID3D12PipelineState> {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC description{};
        description.pRootSignature = renderer->root_signature.Get();
        description.VS.pShaderBytecode = vertex;
        description.VS.BytecodeLength = vertex_size;
        description.PS.pShaderBytecode = pixel;
        description.PS.BytecodeLength = pixel_size;
        D3D12_RENDER_TARGET_BLEND_DESC& target = description.BlendState.RenderTarget[0];
        target.BlendEnable = blend ? TRUE : FALSE;
        target.LogicOpEnable = FALSE;
        target.SrcBlend = blend ? D3D12_BLEND_SRC_ALPHA : D3D12_BLEND_ONE;
        target.DestBlend = blend ? D3D12_BLEND_INV_SRC_ALPHA : D3D12_BLEND_ZERO;
        target.BlendOp = D3D12_BLEND_OP_ADD;
        target.SrcBlendAlpha = D3D12_BLEND_ONE;
        target.DestBlendAlpha = blend ? D3D12_BLEND_INV_SRC_ALPHA : D3D12_BLEND_ZERO;
        target.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        target.LogicOp = D3D12_LOGIC_OP_NOOP;
        target.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        description.BlendState.AlphaToCoverageEnable = FALSE;
        description.BlendState.IndependentBlendEnable = FALSE;
        description.SampleMask = UINT_MAX;
        description.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        description.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        description.RasterizerState.FrontCounterClockwise = FALSE;
        description.RasterizerState.DepthBias = D3D12_DEFAULT_DEPTH_BIAS;
        description.RasterizerState.DepthBiasClamp = D3D12_DEFAULT_DEPTH_BIAS_CLAMP;
        description.RasterizerState.SlopeScaledDepthBias = D3D12_DEFAULT_SLOPE_SCALED_DEPTH_BIAS;
        description.RasterizerState.DepthClipEnable = TRUE;
        description.RasterizerState.MultisampleEnable = FALSE;
        description.RasterizerState.AntialiasedLineEnable = FALSE;
        description.RasterizerState.ForcedSampleCount = 0;
        description.RasterizerState.ConservativeRaster =
            D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;
        D3D12_DEPTH_STENCIL_DESC& depth = description.DepthStencilState;
        depth.DepthEnable = FALSE;
        depth.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        depth.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        depth.StencilEnable = FALSE;
        depth.StencilReadMask = D3D12_DEFAULT_STENCIL_READ_MASK;
        depth.StencilWriteMask = D3D12_DEFAULT_STENCIL_WRITE_MASK;
        depth.FrontFace.StencilFailOp = D3D12_STENCIL_OP_KEEP;
        depth.FrontFace.StencilDepthFailOp = D3D12_STENCIL_OP_KEEP;
        depth.FrontFace.StencilPassOp = D3D12_STENCIL_OP_KEEP;
        depth.FrontFace.StencilFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        depth.BackFace = depth.FrontFace;
        description.IBStripCutValue = D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
        description.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        description.NumRenderTargets = 1;
        description.RTVFormats[0] = format;
        description.DSVFormat = DXGI_FORMAT_UNKNOWN;
        description.SampleDesc.Count = 1;
        description.SampleDesc.Quality = 0;
        description.NodeMask = 0;
        description.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;
        ComPtr<ID3D12PipelineState> pipeline;
        if (FAILED(device->CreateGraphicsPipelineState(
                &description, IID_PPV_ARGS(&pipeline)))) {
            return {};
        }
        return pipeline;
        };
        renderer->downsample = build_pipeline(full_screen_vs.data(), full_screen_vs.size(),
            downsample_ps.data(), downsample_ps.size(), false);
        renderer->blur = build_pipeline(full_screen_vs.data(), full_screen_vs.size(),
            blur_ps.data(), blur_ps.size(), false);
        renderer->glass = build_pipeline(surface_vs.data(), surface_vs.size(),
            surface_ps.data(), surface_ps.size(), true);
        if (renderer->downsample == nullptr || renderer->blur == nullptr ||
            renderer->glass == nullptr) {
            return false;
        }
        D3D12_DESCRIPTOR_HEAP_DESC heap_description{};
        heap_description.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        heap_description.NumDescriptors = 5;
        if (FAILED(device->CreateDescriptorHeap(
                &heap_description, IID_PPV_ARGS(&renderer->rtv_heap)))) {
            return false;
        }
        renderer->rtv_stride =
            device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        if (external_srv_cpu_ptr != 0 && external_srv_gpu_ptr != 0 && external_srv_stride != 0) {
            renderer->uses_host_heap = true;
            renderer->srv_stride = external_srv_stride;
            renderer->srv_cpu_base.ptr = external_srv_cpu_ptr;
            renderer->srv_base.ptr = external_srv_gpu_ptr;
        } else {
            D3D12_DESCRIPTOR_HEAP_DESC srv_description{};
            srv_description.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
            srv_description.NumDescriptors = static_cast<UINT>(kGlassDescriptorCount);
            srv_description.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
            if (FAILED(device->CreateDescriptorHeap(
                    &srv_description, IID_PPV_ARGS(&renderer->srv_heap)))) {
                return false;
            }
            renderer->srv_stride =
                device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
            renderer->srv_cpu_base = renderer->srv_heap->GetCPUDescriptorHandleForHeapStart();
            renderer->srv_base = renderer->srv_heap->GetGPUDescriptorHandleForHeapStart();
        }
        renderer->surface_table.ptr = renderer->srv_base.ptr +
            static_cast<UINT64>(renderer->srv_stride) * kGlassSurfaceFirst;
        g_d3d12 = std::move(renderer);
        g_callbacks = {CaptureCallback, SurfaceCallback, []() noexcept { g_d3d12.reset(); }};
        return true;
    } catch (...) {
        return false;
    }
}

void BeginD3D12Frame(ID3D12GraphicsCommandList* const list,
    ID3D12Resource* const back_buffer,
    const D3D12_CPU_DESCRIPTOR_HANDLE frame_rtv,
    ID3D12DescriptorHeap* const host_heap) noexcept {
    D3d12Renderer* const renderer = g_d3d12.get();
    if (renderer == nullptr) return;
    renderer->list = list;
    renderer->back_buffer = back_buffer;
    renderer->frame_rtv = frame_rtv;
    renderer->host_heap = host_heap;
    renderer->captured_frame = -1;
    renderer->frame_desc_ready = false;
    renderer->surface_pipeline_ready = false;
}

}  // namespace anomaly::glass
