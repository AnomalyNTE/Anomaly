#include "frame_aux.hpp"
#include "embedded_d3d12_interop.hpp"

#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace anomaly::frame_aux {
namespace {
constexpr GUID kTraceTag{
    0x6cc5c02b, 0x6e47, 0x4a08, {0xae, 0xa0, 0x35, 0xe2, 0x73, 0x18, 0x44, 0xc1}};
using ue5mem::embedded::kBoundWriter;
using ue5mem::embedded::kWriterRecording;
struct TraceState {
    UINT64 epoch{};
    UINT mask{}, touched{};
    UINT64 recording{};
    std::uintptr_t display_buffer{}; // Identity only, never dereferenced.
    bool presentable{};
};

constexpr UINT kCells = static_cast<UINT>(kBlockCells * kBlockCells);
// Quantize a block's lowest horizontal AC projection to the even/odd lattice.
// Its longer spatial wavelength survives more resampling. Distribute the
// correction as at most two eight-bit code steps; each block can be decoded from one
// image. Ten-bit SDR preserves its original precision outside changed pixels.
constexpr char kShader[] = R"(
Texture2D<float4> source : register(t0);
StructuredBuffer<float> aux : register(t1);
RWByteAddressBuffer output : register(u0);
cbuffer Layout : register(b0) { uint width; uint height; uint pitch; uint pixelFormat; };
groupshared float luminances[64];
groupshared float3 sums[64];
groupshared float correction;
static const float strength = 2;
float axis(uint p) {
    uint i = p < 4 ? p : 7-p;
    float magnitude = i == 0 ? 1 : i == 1 ? .8477590650 : i == 2 ? .5664544974 : .1989123674;
    return p >= 4 ? -magnitude : magnitude;
}
[numthreads(8,8,1)]
void CS(uint3 pixel : SV_DispatchThreadID, uint3 group : SV_GroupID,
        uint3 local : SV_GroupThreadID, uint index : SV_GroupIndex) {
    uint2 p = min(pixel.xy, uint2(width-1,height-1));
    float4 original = source.Load(int3(p,0));
    // Quantize the analysis to the eight-bit capture domain. The write below
    // retains the original ten-bit values, including every untouched low bit.
    float3 codes = floor(original.rgb * 255 + .5);
    float gray = dot(codes,float3(.2126,.7152,.0722));
    float basis = axis(local.x);
    luminances[index] = gray;
    GroupMemoryBarrierWithGroupSync();
    float neighbor = (luminances[local.y*8 + max(int(local.x)-1,0)]
        + luminances[local.y*8 + min(local.x+1,7)]
        + luminances[max(int(local.y)-1,0)*8 + local.x]
        + luminances[min(local.y+1,7)*8 + local.x]) * .25;
    bool invalid = pixel.x >= width || pixel.y >= height ||
        min(codes.r,min(codes.g,codes.b)) < 2 || max(codes.r,max(codes.g,codes.b)) > 253;
    // Eight-bit rounding can map a ten-bit value of 7 to code 2. Require
    // enough native headroom for both steps so clipping never loses low bits.
    if (pixelFormat == 2) invalid = invalid ||
        min(original.r,min(original.g,original.b))*1023 < 8 ||
        max(original.r,max(original.g,original.b))*1023 > 1015;
    sums[index] = float3(gray*basis,abs(gray-neighbor),invalid ? 1 : 0);
    GroupMemoryBarrierWithGroupSync();
    for (uint stride=32; stride>0; stride>>=1) {
        if (index < stride) sums[index] += sums[index+stride];
        GroupMemoryBarrierWithGroupSync();
    }
    if (index == 0) {
        float bit = aux[(group.y%46)*46 + group.x%46] > 0 ? 1 : 0;
        float projection = sums[0].x / 41.8100148760;
        float target = (floor((projection/strength-bit)*.5+.5)*2+bit)*strength;
        correction = sums[0].y >= 64 && sums[0].z == 0 ? target-projection : 0;
    }
    GroupMemoryBarrierWithGroupSync();
    if (pixel.x < width && pixel.y < height) {
        float threshold = aux[2116+index];
        float magnitude = (abs(correction) > threshold ? 1 : 0)
            + (abs(correction) > 1+threshold ? 1 : 0);
        float change = magnitude*sign(correction)*sign(basis);
        uint packed;
        if (pixelFormat == 2) {
            uint3 rgb = uint3(clamp(floor(original.rgb*1023+.5) + change*4,0,1023));
            uint alpha = uint(floor(original.a*3+.5));
            packed = rgb.r | (rgb.g<<10) | (rgb.b<<20) | (alpha<<30);
        } else {
            uint3 rgb = uint3(clamp(codes+change,0,255));
            uint alpha = uint(floor(original.a*255+.5));
            packed = pixelFormat == 1 ? (rgb.b | (rgb.g<<8) | (rgb.r<<16)) : (rgb.r | (rgb.g<<8) | (rgb.b<<16));
            packed |= alpha<<24;
        }
        output.Store(pixel.y*pitch+pixel.x*4, packed);
    }
}
)";

struct GpuFailure {
    const char* operation;
    HRESULT result;
};
void Check(HRESULT result, const char* operation) {
    if (FAILED(result)) throw GpuFailure{operation, result};
}
D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                                  D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    return b;
}
}  // namespace

void Channel::Fail(const char* operation, HRESULT result) noexcept {
    // Called under mutex_, or during Prepare before the hooks/worker start.
    diagnostic_.operation = operation;
    diagnostic_.result = result;
    failed.fetch_add(1, std::memory_order_release);
}

void Channel::Prepare() noexcept {
    try {
        Com<ID3DBlob> code, errors;
        Check(D3DCompile(kShader, sizeof(kShader) - 1, "frame-aux", nullptr, nullptr, "CS",
                         "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors), "D3DCompile");
        auto* begin = static_cast<std::uint8_t*>(code->GetBufferPointer());
        compute_.assign(begin, begin + code->GetBufferSize());
        diagnostic_.operation = "awaiting-account";
    } catch (const GpuFailure& error) {
        Fail(error.operation, error.result);
    } catch (...) {
        Fail("prepare-exception", E_FAIL);
    }
}

void Channel::UpdateKey(const std::optional<std::string>& key,
                        const std::int64_t unix_seconds) noexcept {
    // The sealed timestamp is part of the payload, so an unchanged account still
    // needs a fresh seal once the wall clock leaves the previous bucket.
    const auto bucket = unix_seconds < 0 ? INT64_MIN : unix_seconds / kResealSeconds;
    if (key.value_or("") == current_key_ && bucket == current_bucket_) return;
    current_bucket_ = bucket;
    // Disable the old account before doing any encryption. All CPU-heavy work
    // happens on Worker; only the finished cell table is published under the lock.
    {
        std::scoped_lock lock(mutex_);
        block_data_.reset();
    }
    current_key_.clear();
    if (!key) return;
    try {
        constexpr std::array<std::uint8_t, 97> public_key{
        0x04, 0x09, 0xc6, 0x68, 0xcf, 0xd8, 0x78, 0xd1, 0x21, 0x83, 0x2b, 0xe6, 0xfb, 0x59, 0xec, 0x48,
        0x6f, 0xeb, 0xd5, 0x9b, 0x09, 0xc2, 0x6f, 0xe8, 0x15, 0xc2, 0x87, 0x10, 0xee, 0x04, 0x0f, 0x9a,
        0x84, 0xa6, 0x13, 0x19, 0x5d, 0xb3, 0x12, 0xe8, 0xca, 0x54, 0x5d, 0x8f, 0xff, 0x92, 0xe8, 0x4d,
        0x79, 0x87, 0x2b, 0x95, 0x75, 0xb0, 0x7d, 0x44, 0xad, 0x4f, 0xe0, 0xfd, 0xe5, 0x65, 0xf1, 0x47,
        0x0a, 0xb4, 0x74, 0xdf, 0xa8, 0xb4, 0x0d, 0x58, 0x97, 0x77, 0x9b, 0x08, 0x08, 0xc7, 0x69, 0x48,
        0x41, 0xcf, 0xdf, 0x4d, 0x68, 0x03, 0x02, 0xc5, 0xf6, 0x36, 0x11, 0x7f, 0x9b, 0xfe, 0x1c, 0x08,
        0xf9
        };
        if (unix_seconds < 0 ||
            unix_seconds > std::numeric_limits<std::uint32_t>::max()) return;
        const auto payload = Wrap(*key, static_cast<std::uint32_t>(unix_seconds), public_key);
        if (!payload) {
            std::scoped_lock lock(mutex_);
            Fail("wrap-account-payload", E_FAIL);
            return;
        }
        const auto block = BuildBlock(*payload);
        auto data = std::make_unique<std::array<float, kCells + 64>>();
        for (UINT y = 0; y < kBlockCells; ++y)
            for (UINT x = 0; x < kBlockCells; ++x)
                (*data)[y * kBlockCells + x] = block[y * 8 * kBlockSide + x * 8];
        std::array<float, 64> weights{};
        float total{};
        for (UINT i = 0; i < 64; ++i) {
            weights[i] = std::abs(block[(i / 8) * kBlockSide + i % 8]);
            total += weights[i];
        }
        float accumulated{};
        for (UINT rank = 0; rank < 64; ++rank)
            for (UINT i = 0; i < 64; ++i) {
                if ((i * 37 + 19) % 64 == rank) {
                    (*data)[kCells + i] = (accumulated + weights[i] * .5f) / total;
                    accumulated += weights[i];
                }
            }
        std::scoped_lock lock(mutex_);
        block_data_ = std::move(data);
        ++payload_generation_;
        current_key_ = *key;
    } catch (...) {
        std::scoped_lock lock(mutex_);
        Fail("account-payload-exception", E_FAIL);
    }
}

bool Channel::Initialize(ID3D12Device* device, ID3D12CommandQueue* queue, IDXGISwapChain* swap_chain,
                         std::span<const Com<ID3D12Resource>> buffers,
                         DXGI_FORMAT format, UINT64 epoch) noexcept {
    if (!Prepared() || buffers.size() > 8) return false;
    std::scoped_lock lock(mutex_);
    if (active_) return true;
    diagnostic_.format = format;
    diagnostic_.buffer_count = static_cast<UINT>(buffers.size());
    diagnostic_.buffer = buffers.empty() ? D3D12_RESOURCE_DESC{} : buffers[0]->GetDesc();
    if (!device || !queue || !swap_chain || buffers.empty()) {
        Fail("initialize-arguments", E_INVALIDARG);
        return false;
    }
    if (format != DXGI_FORMAT_R8G8B8A8_UNORM && format != DXGI_FORMAT_B8G8R8A8_UNORM &&
        format != DXGI_FORMAT_R10G10B10A2_UNORM) {
        Fail("back-buffer-format", DXGI_ERROR_UNSUPPORTED);
        return false;
    }
    try {
        device_ = device;
        queue_ = queue;
        const auto& description = diagnostic_.buffer;
        if (description.SampleDesc.Count != 1 || description.MipLevels != 1 ||
            description.DepthOrArraySize != 1 ||
            (description.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)) {
            Fail("back-buffer-layout", DXGI_ERROR_UNSUPPORTED);
            return false;
        }
        width_ = static_cast<UINT>(description.Width);
        height_ = description.Height;
        pixel_format_ = format == DXGI_FORMAT_R10G10B10A2_UNORM ? 2u :
                        format == DXGI_FORMAT_B8G8R8A8_UNORM ? 1u : 0u;
        UINT64 output_bytes{};
        device->GetCopyableFootprints(&description, 0, 1, 0, &footprint_, nullptr, nullptr,
                                      &output_bytes);
        Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)), "CreateFence");
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = static_cast<UINT>(buffers.size());
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        Check(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&srv_)), "CreateDescriptorHeap");
        srv_increment_ = device->GetDescriptorHandleIncrementSize(hd.Type);
        D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
        D3D12_ROOT_PARAMETER parameters[4]{};
        parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        parameters[0].DescriptorTable = {1, &range};
        parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        parameters[1].Descriptor = {1, 0};
        parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        parameters[2].Descriptor = {0, 0};
        parameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[3].Constants = {0, 0, 4};
        D3D12_ROOT_SIGNATURE_DESC rd{4, parameters, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        Com<ID3DBlob> serialized, error;
        Check(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &error),
              "D3D12SerializeRootSignature");
        Check(device->CreateRootSignature(0, serialized->GetBufferPointer(),
                                          serialized->GetBufferSize(), IID_PPV_ARGS(&root_)),
              "CreateRootSignature");
        D3D12_COMPUTE_PIPELINE_STATE_DESC ps{};
        ps.pRootSignature = root_.Get();
        ps.CS = {compute_.data(), compute_.size()};
        Check(device->CreateComputePipelineState(&ps, IID_PPV_ARGS(&pipeline_)), "CreateComputePipelineState");
        const auto buffer = [&](D3D12_HEAP_TYPE type, UINT64 bytes, D3D12_RESOURCE_STATES state,
                                D3D12_RESOURCE_FLAGS flags, const char* operation) {
            D3D12_HEAP_PROPERTIES heap{};
            heap.Type = type;
            D3D12_RESOURCE_DESC desc{};
            desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            desc.Width = bytes;
            desc.Height = 1;
            desc.DepthOrArraySize = 1;
            desc.MipLevels = 1;
            desc.SampleDesc.Count = 1;
            desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            desc.Flags = flags;
            Com<ID3D12Resource> result;
            Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state,
                                                  nullptr, IID_PPV_ARGS(&result)), operation);
            return result;
        };
        frames_.resize(buffers.size());
        auto srv = srv_->GetCPUDescriptorHandleForHeapStart();
        for (std::size_t i = 0; i < buffers.size(); ++i) {
            auto& frame = frames_[i];
            frame.buffer_id = reinterpret_cast<std::uintptr_t>(buffers[i].Get());
            frame.aux_upload = buffer(D3D12_HEAP_TYPE_UPLOAD, (kCells + 64) * sizeof(float),
                D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_FLAG_NONE, "Create/aux-upload");
            frame.aux = buffer(D3D12_HEAP_TYPE_DEFAULT, (kCells + 64) * sizeof(float),
                D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_FLAG_NONE, "Create/aux");
            frame.output =
                buffer(D3D12_HEAP_TYPE_DEFAULT, output_bytes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                       D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, "CreateCommittedResource/output");
            D3D12_SHADER_RESOURCE_VIEW_DESC view{};
            view.Format = format;
            view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            view.Texture2D.MipLevels = 1;
            device->CreateShaderResourceView(buffers[i].Get(), &view, srv);
            srv.ptr += srv_increment_;
            Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                 IID_PPV_ARGS(&frame.allocator)), "CreateCommandAllocator");
            Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                            frame.allocator.Get(), pipeline_.Get(),
                                            IID_PPV_ARGS(&frame.list)), "CreateCommandList");
            Check(frame.list->Close(), "Close/initialize");
        }
        swap_chain_ = swap_chain;
        epoch_ = epoch;
        next_fence_ = 1;
        active_ = true;
        active_queue_ = queue;
        diagnostic_.operation = "ready";
        diagnostic_.result = S_OK;
        return true;
    } catch (const GpuFailure& error) {
        Fail(error.operation, error.result);
    } catch (...) {
        Fail("initialize-exception", E_FAIL);
    }
    frames_.clear();
    pipeline_.Reset();
    root_.Reset();
    srv_.Reset();
    fence_.Reset();
    queue_.Reset();
    device_.Reset();
    return false;
}

Microsoft::WRL::ComPtr<ID3D12CommandQueue> Channel::BufferWriter(
    ID3D12Resource* resource) noexcept {
    UINT64 recording{};
    UINT size = sizeof(recording);
    Com<ID3D12CommandQueue> writer;
    {
        std::scoped_lock lock(mutex_);
        if (FAILED(resource->GetPrivateData(kWriterRecording, &size, &recording))) {
            // This exact resource came from GetBuffer. Mark it for observation
            // even if a proxy created it without ALLOW_DISPLAY. Zero never
            // identifies a submitted list.
            static_cast<void>(resource->SetPrivateData(kWriterRecording, sizeof(recording), &recording));
            return {};
        }
        if (!recording || recording == kBoundWriter) return {};
        const auto& entry = writers_[recording % writers_.size()];
        if (entry.recording != recording) return {};
        writer = entry.queue;
    }
    Com<ID3D12CommandQueue> native;
    native.Attach(ue5mem::embedded::AcquireNativeD3D12Interface<ID3D12CommandQueue>(writer.Get()));
    return native;
}

void Channel::ResetList(ID3D12GraphicsCommandList* list) noexcept {
    list->SetPrivateData(kTraceTag, 0, nullptr);
}
void Channel::Observe(ID3D12GraphicsCommandList* list, UINT count,
                      const D3D12_RESOURCE_BARRIER* barriers) noexcept {
    ObserveTransitions(list, [&](auto visit) {
        for (UINT n = 0; n < count; ++n) {
            const auto& b = barriers[n];
            if (b.Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) continue;
            const auto& t = b.Transition;
            if (t.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES && t.Subresource != 0) continue;
            const bool wrote = b.Flags != D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY &&
                (t.StateBefore == D3D12_RESOURCE_STATE_RENDER_TARGET ||
                 t.StateBefore == D3D12_RESOURCE_STATE_COPY_DEST ||
                 t.StateBefore == D3D12_RESOURCE_STATE_RESOLVE_DEST ||
                 t.StateBefore == D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            visit(t.pResource, wrote, t.StateBefore == D3D12_RESOURCE_STATE_PRESENT,
                b.Flags != D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY &&
                t.StateAfter == D3D12_RESOURCE_STATE_PRESENT);
        }
    });
}

#ifdef __ID3D12GraphicsCommandList7_INTERFACE_DEFINED__
void Channel::ObserveEnhanced(ID3D12GraphicsCommandList7* list, UINT count,
                              const D3D12_BARRIER_GROUP* groups) noexcept {
    ObserveTransitions(list, [&](auto visit) {
        for (UINT n = 0; n < count; ++n) {
            const auto& group = groups[n];
            if (group.Type != D3D12_BARRIER_TYPE_TEXTURE) continue;
            for (UINT i = 0; i < group.NumBarriers; ++i) {
                const auto& b = group.pTextureBarriers[i];
                const auto first = b.Subresources.IndexOrFirstMipLevel;
                if (first != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES && first != 0) continue;
                const bool wrote = b.SyncAfter != D3D12_BARRIER_SYNC_SPLIT &&
                    (b.AccessBefore & (D3D12_BARRIER_ACCESS_RENDER_TARGET |
                        D3D12_BARRIER_ACCESS_COPY_DEST | D3D12_BARRIER_ACCESS_RESOLVE_DEST |
                        D3D12_BARRIER_ACCESS_UNORDERED_ACCESS));
                visit(b.pResource, wrote, b.LayoutBefore == D3D12_BARRIER_LAYOUT_PRESENT,
                    b.SyncAfter != D3D12_BARRIER_SYNC_SPLIT &&
                    b.LayoutAfter == D3D12_BARRIER_LAYOUT_PRESENT);
            }
        }
    });
}
#endif

template <class Enumerate>
void Channel::ObserveTransitions(ID3D12GraphicsCommandList* list, Enumerate enumerate) noexcept {
    if (list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return;
    std::unique_lock lock(mutex_, std::defer_lock);
    // One recording can contain separate barriers for the game and another
    // overlay. Share its ticket across all writes until ResetList.
    TraceState trace{};
    bool loaded{};
    enumerate([&](ID3D12Resource* resource, bool wrote, bool from_present, bool to_present) {
        if (!wrote && !from_present && !to_present) return;
        // COMMON aliases PRESENT. Filter off-screen resources before taking
        // the channel lock, including while the shader is unavailable.
        UINT64 ticket{};
        UINT size = sizeof(ticket);
        if (FAILED(resource->GetPrivateData(kWriterRecording, &size, &ticket))) {
            D3D12_HEAP_FLAGS flags{};
            if (FAILED(resource->GetHeapProperties(nullptr, &flags)) ||
                !(flags & D3D12_HEAP_FLAG_ALLOW_DISPLAY)) return;
        }
        if (!loaded) {
            if (!lock.owns_lock()) lock.lock();
            for (const auto& frame : frames_) if (list == frame.list.Get()) return;
            size = sizeof(trace);
            list->GetPrivateData(kTraceTag, &size, &trace);
            if (trace.epoch != epoch_) {
                trace.epoch = epoch_;
                trace.touched = trace.mask = 0;
            }
            loaded = true;
        }
        // Leaving PRESENT cancels an earlier return to it even before
        // the first writer has been associated with this buffer.
        trace.display_buffer = reinterpret_cast<std::uintptr_t>(resource);
        trace.presentable = to_present;
        if (wrote && ticket != kBoundWriter) {
            if (!trace.recording) trace.recording = next_recording_++;
            static_cast<void>(resource->SetPrivateData(kWriterRecording,
                sizeof(trace.recording), &trace.recording));
        }
        if (!active_) return;
        for (std::size_t i = 0; i < frames_.size(); ++i) {
            if (reinterpret_cast<std::uintptr_t>(resource) != frames_[i].buffer_id) continue;
            trace.touched |= 1u << i;
            trace.mask &= ~(1u << i);
            if (wrote && to_present) trace.mask |= 1u << i;
        }
    });
    if (!loaded) return;
    const auto result = list->SetPrivateData(kTraceTag, sizeof(trace), &trace);
    if (FAILED(result)) {
        active_ = false;
        Fail("SetPrivateData/trace", result);
    }
}

void Channel::Execute(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists,
                   void(STDMETHODCALLTYPE* execute)(ID3D12CommandQueue*, UINT,
                                                    ID3D12CommandList* const*),
                   bool embed, std::uintptr_t* presented_buffer) noexcept {
    std::unique_lock lock(mutex_, std::defer_lock);
    if (queue == active_queue_.load(std::memory_order_acquire)) lock.lock();
    execute(queue, count, lists);
    if (!embed) return;
    UINT mask{};
    for (UINT n = 0; n < count; ++n) {
        TraceState trace{};
        UINT size = sizeof(trace);
        if (FAILED(lists[n]->GetPrivateData(kTraceTag, &size, &trace))) continue;
        if (presented_buffer && trace.display_buffer) {
            *presented_buffer = trace.presentable ? trace.display_buffer : 0;
        }
        if (trace.recording && queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
            if (!lock.owns_lock()) lock.lock();
            writers_[trace.recording % writers_.size()] = {trace.recording, queue};
        }
        if (lock.owns_lock() && trace.epoch == epoch_) {
            mask = (mask & ~trace.touched) | trace.mask;
        }
    }
    if (!lock.owns_lock() || !mask || queue != queue_.Get() || !active_ || !block_data_ || unfenced_) return;
    for (std::size_t i = 0; i < frames_.size(); ++i) {
        if (!(mask & (1u << i))) continue;
        auto& frame = frames_[i];
        if (frame.fence > fence_->GetCompletedValue()) {
            ++skipped_busy;
            continue;
        }
        // A resize can replace the resource between recording and submission.
        // Never use a cached address or a descriptor from a previous buffer set.
        Com<ID3D12Resource> buffer;
        if (FAILED(swap_chain_->GetBuffer(static_cast<UINT>(i), IID_PPV_ARGS(&buffer))) ||
            ue5mem::embedded::BackBufferEpoch(buffer.Get()) != epoch_) continue;
        auto result = frame.allocator->Reset();
        if (FAILED(result)) {
            active_ = false;
            Fail("Reset/allocator", result);
            return;
        }
        result = frame.list->Reset(frame.allocator.Get(), pipeline_.Get());
        if (FAILED(result)) {
            active_ = false;
            Fail("Reset/command-list", result);
            return;
        }
        auto* list = frame.list.Get();
        if (frame.aux_generation != payload_generation_) {
            void* mapped{};
            D3D12_RANGE empty{0, 0};
            result = frame.aux_upload->Map(0, &empty, &mapped);
            if (FAILED(result)) {
                active_ = false;
                Fail("Map/aux-update", result);
                return;
            }
            std::memcpy(mapped, block_data_->data(), sizeof(*block_data_));
            frame.aux_upload->Unmap(0, nullptr);
            if (frame.aux_generation != 0) {
                auto writable = Transition(frame.aux.Get(),
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
                list->ResourceBarrier(1, &writable);
            }
            list->CopyBufferRegion(frame.aux.Get(), 0, frame.aux_upload.Get(), 0,
                                   (kCells + 64) * sizeof(float));
            auto ready = Transition(frame.aux.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            list->ResourceBarrier(1, &ready);
        }
        auto before = Transition(buffer.Get(), D3D12_RESOURCE_STATE_PRESENT,
                                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        list->ResourceBarrier(1, &before);
        auto srv = srv_->GetGPUDescriptorHandleForHeapStart();
        srv.ptr += i * srv_increment_;
        ID3D12DescriptorHeap* heaps[]{srv_.Get()};
        list->SetDescriptorHeaps(1, heaps);
        list->SetComputeRootSignature(root_.Get());
        list->SetComputeRootDescriptorTable(0, srv);
        list->SetComputeRootShaderResourceView(1, frame.aux->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(2, frame.output->GetGPUVirtualAddress());
        const UINT constants[]{width_, height_, footprint_.Footprint.RowPitch, pixel_format_};
        list->SetComputeRoot32BitConstants(3, 4, constants, 0);
        list->Dispatch((width_ + 7) / 8, (height_ + 7) / 8, 1);
        D3D12_RESOURCE_BARRIER copying[]{
            Transition(frame.output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                       D3D12_RESOURCE_STATE_COPY_SOURCE),
            Transition(buffer.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_COPY_DEST)};
        list->ResourceBarrier(2, copying);
        D3D12_TEXTURE_COPY_LOCATION from{};
        from.pResource = frame.output.Get();
        from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        from.PlacedFootprint = footprint_;
        D3D12_TEXTURE_COPY_LOCATION to{};
        to.pResource = buffer.Get();
        to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        D3D12_RESOURCE_BARRIER after[]{
            Transition(frame.output.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE,
                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            Transition(buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                       D3D12_RESOURCE_STATE_PRESENT)};
        list->ResourceBarrier(2, after);
        result = list->Close();
        if (FAILED(result)) {
            active_ = false;
            Fail("Close/submit", result);
            return;
        }
        ID3D12CommandList* commands[]{list};
        execute(queue, 1, commands);
        frame.aux_generation = payload_generation_;
        frame.fence = next_fence_++;
        result = queue->Signal(fence_.Get(), frame.fence);
        if (FAILED(result)) {
            unfenced_ = true;
            active_ = false;
            Fail("Signal/submit", result);
            return;
        }
        ++submitted;
    }
}

bool Channel::Release(DWORD timeout_ms) noexcept {
    std::scoped_lock lock(mutex_);
    // A timed-out resize can still use the previous buffers. Teardown
    // must prevent further submissions even on a deferred drain.
    if (!timeout_ms) active_ = false;
    const bool removed = device_ && FAILED(device_->GetDeviceRemovedReason());
    if (!removed && fence_) {
        UINT64 last{};
        for (const auto& frame : frames_) last = (std::max)(last, frame.fence);
        if (unfenced_ && FAILED(queue_->Signal(fence_.Get(), last))) return false;
        if (fence_->GetCompletedValue() < last) {
            if (!timeout_ms) return false;
            HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!event) return false;
            const bool ready = SUCCEEDED(fence_->SetEventOnCompletion(last, event)) &&
                               WaitForSingleObject(event, timeout_ms) == WAIT_OBJECT_0;
            CloseHandle(event);
            if (!ready) return false;
        }
    }
    active_ = false;
    active_queue_ = nullptr;
    writers_ = {};
    swap_chain_.Reset();
    frames_.clear();
    pipeline_.Reset();
    root_.Reset();
    srv_.Reset();
    fence_.Reset();
    queue_.Reset();
    device_.Reset();
    unfenced_ = false;
    return true;
}
}  // namespace anomaly::frame_aux
