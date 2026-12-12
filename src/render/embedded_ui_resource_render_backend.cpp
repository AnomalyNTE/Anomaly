#include "embedded_ui_resource_render_backend.hpp"

#include "embedded_host_internal.hpp"
#include "dx11/ui_resource_backend.hpp"
#include "dx12/ui_resource_backend.hpp"
#include "dx12/gpu_texture_readback.hpp"

#include "anomaly/platform_ui_layout.hpp"
#include "anomaly/platform_ui_theme.hpp"
#include "anomaly/ui_resource_render_backend.hpp"

#include <imgui.h>
#include <backends/imgui_impl_dx11.h>
#include <backends/imgui_impl_dx12.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ue5mem::embedded {
namespace {

constexpr std::uint64_t kUiTextureCacheBudgetBytes = 128ULL * 1024ULL * 1024ULL;

[[nodiscard]] bool IsUsableDimension(const float value) noexcept {
    return std::isfinite(value) && value > 0.0F;
}

[[nodiscard]] const ImWchar* GlyphRangeFor(
    ImFontAtlas& atlas, const anomaly::UiGlyphRange range) noexcept {
    switch (range) {
    case anomaly::UiGlyphRange::Cyrillic:
        return atlas.GetGlyphRangesCyrillic();
    case anomaly::UiGlyphRange::Japanese:
        return atlas.GetGlyphRangesJapanese();
    case anomaly::UiGlyphRange::ChineseFull:
        return atlas.GetGlyphRangesChineseFull();
    case anomaly::UiGlyphRange::PrivateUse: {
        static constexpr ImWchar kPrivateUse[]{0xE000, 0xF8FF, 0};
        return kPrivateUse;
    }
    case anomaly::UiGlyphRange::Default:
    case anomaly::UiGlyphRange::Latin:
    default:
        return atlas.GetGlyphRangesDefault();
    }
}

struct LeaseReference final {
    std::weak_ptr<anomaly::PluginScope> scope;
    anomaly::UiResourceHandle handle;
};

struct TextureEntry final {
    std::vector<LeaseReference> leases;
    dx11::Texture dx11;
    dx12::Texture dx12;

    [[nodiscard]] ImTextureID Id(bool immediate) const noexcept {
        return immediate ? reinterpret_cast<ImTextureID>(dx11.view.Get())
                         : static_cast<ImTextureID>(dx12.gpu.ptr);
    }

    std::uint64_t byte_size{};
    std::uint64_t device_generation{};
    std::uint32_t width{};
    std::uint32_t height{};
};

struct FontEntry final {
    std::vector<LeaseReference> leases;
    std::vector<std::uint8_t> bytes;
    float size_pixels{};
    anomaly::UiGlyphRange glyph_range{anomaly::UiGlyphRange::Default};
    ImFont* font{};
    bool failed{};
};

class EmbeddedUiResourceRenderBackend final : public anomaly::UiResourceRenderBackend {
public:
    explicit EmbeddedUiResourceRenderBackend(EmbeddedState& state) noexcept : state_(state) {}

    ~EmbeddedUiResourceRenderBackend() override { CancelReadbacks(); ReleaseTextures(true); }

    bool ReadTexture(anomaly::UiResourceRegistry& registry,
        const std::shared_ptr<anomaly::PluginScope>& scope,anomaly::UiResourceHandle handle,
        std::span<std::uint8_t> destination) noexcept override {
        try {
            const auto resource = registry.ResourceState(scope,handle);
            if (!resource || resource->kind != anomaly::UiResourceKind::Texture) return false;
            const auto request = std::make_shared<TextureReadbackRequest>(); request->scope = scope; request->handle = handle;
            const auto token = scope->Register(anomaly::PluginResourceKind::Texture,"texture-readback",[weak = std::weak_ptr(request)] {
                if (const auto value = weak.lock()) value->Cancel();
            });
            if (!token) return false;
            struct Release { std::shared_ptr<anomaly::PluginScope> scope; std::uint64_t token; ~Release() { scope->Release(token); } } release{scope,token};
            {
                std::scoped_lock lock(readbacks_mutex_);
                if (readbacks_stopped_ || !readbacks_.empty()) return false;
                readbacks_.push_back(request);
                has_pending_readbacks_.store(true, std::memory_order_release);
            }
            std::function<bool(std::span<std::uint8_t>)> consume;
            {
                std::unique_lock lock(request->mutex);
                // Stop freezes sources before draining Worker leases. Render
                // may already be stopped or waiting for the plugin gate then.
                const auto deadline = std::chrono::steady_clock::now()+std::chrono::seconds(5);
                while (!request->prepared && !request->cancelled && !scope->SourcesFrozen() && std::chrono::steady_clock::now() < deadline)
                    request->ready.wait_until(lock,std::min(deadline,std::chrono::steady_clock::now()+std::chrono::milliseconds(10)));
                if (!request->prepared || request->cancelled || scope->SourcesFrozen()) return false;
                consume = std::move(request->consume);
            }
            return consume && consume(destination);
        } catch (...) { return false; }
    }

    bool PushFont(
        anomaly::UiResourceRegistry& registry,
        const std::shared_ptr<anomaly::PluginScope>& scope,
        const anomaly::UiResourceHandle handle) noexcept override {
        try {
            if (scope == nullptr || !handle || ImGui::GetCurrentContext() == nullptr) return false;
            const auto resource = registry.ResourceState(scope, handle);
            if (!resource || resource->kind != anomaly::UiResourceKind::Font ||
                resource->resource_id == 0 || resource->state != anomaly::UiResourceState::Ready ||
                resource->device_generation != device_generation_) {
                return false;
            }
            const auto found = fonts_.find(resource->resource_id);
            if (found == fonts_.end() || found->second.font == nullptr || found->second.failed) {
                return false;
            }
            TrackLease(found->second.leases, scope, handle);
            ImGui::PushFont(found->second.font);
            ++pushed_fonts_;
            return true;
        } catch (...) {
            return false;
        }
    }

    bool PopFont() noexcept override {
        try {
            if (pushed_fonts_ == 0 || ImGui::GetCurrentContext() == nullptr) return false;
            ImGui::PopFont();
            --pushed_fonts_;
            return true;
        } catch (...) {
            return false;
        }
    }

    bool DrawTexture(
        anomaly::UiResourceRegistry& registry,
        const std::shared_ptr<anomaly::PluginScope>& scope,
        const anomaly::UiResourceHandle handle,
        const float width,
        const float height,
        const std::uint32_t tint_rgba) noexcept override {
        try {
            if (scope == nullptr || !handle || ImGui::GetCurrentContext() == nullptr) return false;
            const auto resource = registry.ResourceState(scope, handle);
            if (!resource || resource->kind != anomaly::UiResourceKind::Texture ||
                resource->resource_id == 0 || resource->state != anomaly::UiResourceState::Ready ||
                resource->device_generation != device_generation_) {
                return false;
            }
            const auto found = textures_.find(resource->resource_id);
            if (found == textures_.end() || found->second.device_generation != device_generation_) {
                return false;
            }
            const ImTextureID texture_id = found->second.Id(ImmediateMode());
            if (texture_id == ImTextureID{}) return false;
            TrackLease(found->second.leases, scope, handle);
            found->second.dx12.release_fence =
                (std::max)(found->second.dx12.release_fence, state_.dx12.next_fence_value);
            const float resolved_width = IsUsableDimension(width)
                ? width : static_cast<float>(found->second.width);
            const float resolved_height = IsUsableDimension(height)
                ? height : static_cast<float>(found->second.height);
            if (!IsUsableDimension(resolved_width) || !IsUsableDimension(resolved_height)) return false;
            const ImVec4 tint(
                static_cast<float>(tint_rgba & 0xffU) / 255.0F,
                static_cast<float>((tint_rgba >> 8U) & 0xffU) / 255.0F,
                static_cast<float>((tint_rgba >> 16U) & 0xffU) / 255.0F,
                static_cast<float>((tint_rgba >> 24U) & 0xffU) / 255.0F);
            ImGui::ImageWithBg(
                texture_id,
                ImVec2(resolved_width, resolved_height), ImVec2(0.0F, 0.0F),
                ImVec2(1.0F, 1.0F), ImVec4(0.0F, 0.0F, 0.0F, 0.0F), tint);
            return true;
        } catch (...) {
            return false;
        }
    }

    bool DrawTextureEx(
        anomaly::UiResourceRegistry& registry,
        const std::shared_ptr<anomaly::PluginScope>& scope,
        const anomaly::UiResourceHandle handle,
        const anomaly::UiTextureDrawRequest& request) noexcept override {
        try {
            if (scope == nullptr || !handle || ImGui::GetCurrentContext() == nullptr) return false;
            const ImVec2 size(request.width, request.height);
            if (!IsUsableDimension(size.x) || !IsUsableDimension(size.y)) return false;
            const auto resource = registry.ResourceState(scope, handle);
            if (!resource || resource->kind != anomaly::UiResourceKind::Texture ||
                resource->resource_id == 0 || resource->state != anomaly::UiResourceState::Ready ||
                resource->device_generation != device_generation_) {
                return false;
            }
            const auto found = textures_.find(resource->resource_id);
            if (found == textures_.end() || found->second.device_generation != device_generation_) {
                return false;
            }
            const ImTextureID texture_id = found->second.Id(ImmediateMode());
            if (texture_id == ImTextureID{}) return false;
            ImDrawList* const draw_list = request.behind ? ImGui::GetBackgroundDrawList()
                : request.on_top                            ? ImGui::GetForegroundDrawList()
                                                            : ImGui::GetWindowDrawList();
            if (draw_list == nullptr) return false;
            TrackLease(found->second.leases, scope, handle);
            found->second.dx12.release_fence =
                (std::max)(found->second.dx12.release_fence, state_.dx12.next_fence_value);
            const ImVec4 tint(
                static_cast<float>(request.tint_rgba & 0xffU) / 255.0F,
                static_cast<float>((request.tint_rgba >> 8U) & 0xffU) / 255.0F,
                static_cast<float>((request.tint_rgba >> 16U) & 0xffU) / 255.0F,
                static_cast<float>((request.tint_rgba >> 24U) & 0xffU) / 255.0F);
            const ImU32 color = ImGui::ColorConvertFloat4ToU32(tint);
            const ImVec2 origin = request.viewport_relative
                ? ImGui::GetMainViewport()->Pos : ImVec2(0.0F, 0.0F);
            if (request.rotation_degrees == 0.0F) {
                const ImVec2 minimum(origin.x + request.x, origin.y + request.y);
                const ImVec2 maximum(minimum.x + size.x, minimum.y + size.y);
                const ImVec2 uv_min(request.uv0_x, request.uv0_y);
                const ImVec2 uv_max(request.uv1_x, request.uv1_y);
                if (request.rounding > 0.0F) {
                    // A wallpaper is the shell body's own paint, so it carries the
                    // same continuous corners the veil is drawn with; sampling it
                    // square left the shell looking rectangular in game.
                    draw_list->AddImageRounded(
                        texture_id, minimum, maximum, uv_min, uv_max, color, request.rounding);
                    return true;
                }
                draw_list->AddImage(texture_id, minimum, maximum, uv_min, uv_max, color);
                return true;
            }
            const anomaly::PlatformUiStickerPlacement placement{
                request.x, request.y, size.x, size.y, request.rotation_degrees,
                request.uv0_x, request.uv0_y, request.uv1_x, request.uv1_y, 1.0F};
            const anomaly::PlatformUiImageQuad quad =
                anomaly::ComputePlatformUiImageQuad(placement);
            draw_list->AddImageQuad(texture_id,
                ImVec2(quad.x[0], quad.y[0]), ImVec2(quad.x[1], quad.y[1]),
                ImVec2(quad.x[2], quad.y[2]), ImVec2(quad.x[3], quad.y[3]),
                ImVec2(quad.u[0], quad.v[0]), ImVec2(quad.u[1], quad.v[1]),
                ImVec2(quad.u[2], quad.v[2]), ImVec2(quad.u[3], quad.v[3]), color);
            return true;
        } catch (...) {
            return false;
        }
    }

    void PrepareFont(
        anomaly::UiResourceRegistry& registry,
        const std::shared_ptr<anomaly::PluginScope>& scope,
        const anomaly::UiResourceHandle handle) noexcept override {
        try {
            if (scope == nullptr || !handle || !CanTouchImGui()) return;
            const auto resource = registry.ResourceState(scope, handle);
            if (!resource || resource->kind != anomaly::UiResourceKind::Font ||
                resource->resource_id == 0) {
                return;
            }
            const std::uint64_t resource_id = resource->resource_id;
            const auto found = fonts_.find(resource_id);
            if (found != fonts_.end()) TrackLease(found->second.leases, scope, handle);
            if (resource->state == anomaly::UiResourceState::Failed) {
                if (found != fonts_.end() && !found->second.failed) {
                    found->second.failed = true;
                    found->second.font = nullptr;
                    font_atlas_dirty_ = true;
                }
                return;
            }
            if (resource->state == anomaly::UiResourceState::Ready &&
                resource->device_generation == device_generation_ && found != fonts_.end() &&
                found->second.font != nullptr && !found->second.failed) {
                return;
            }
            if (resource->state != anomaly::UiResourceState::Queued &&
                resource->state != anomaly::UiResourceState::StaleDevice &&
                resource->state != anomaly::UiResourceState::Ready) {
                return;
            }
            // Copy the payload only for a new, stale, or missing atlas entry.
            auto state = registry.FontState(scope, handle);
            if (!state || state->resource.resource_id != resource_id ||
                state->resource.state == anomaly::UiResourceState::Failed) {
                return;
            }
            anomaly::UiFontRequest& request = state->request;
            if (request.encoded_bytes.empty()) return;

            if (found == fonts_.end()) {
                FontEntry entry;
                TrackLease(entry.leases, scope, handle);
                entry.bytes = std::move(request.encoded_bytes);
                entry.size_pixels = state->effective_size_pixels;
                entry.glyph_range = request.glyph_range;
                fonts_.emplace(resource_id, std::move(entry));
                font_atlas_dirty_ = true;
            } else if (found->second.bytes != request.encoded_bytes ||
                       found->second.size_pixels != state->effective_size_pixels ||
                       found->second.glyph_range != request.glyph_range ||
                       state->resource.state != anomaly::UiResourceState::Ready ||
                       found->second.failed) {
                found->second.bytes = std::move(request.encoded_bytes);
                found->second.size_pixels = state->effective_size_pixels;
                found->second.glyph_range = request.glyph_range;
                found->second.font = nullptr;
                found->second.failed = false;
                font_atlas_dirty_ = true;
            }
            RebuildFontAtlas(registry);
        } catch (...) {
            static_cast<void>(registry.MarkFontFailed(scope, handle));
        }
    }

    void PrepareTexture(
        anomaly::UiResourceRegistry& registry,
        const std::shared_ptr<anomaly::PluginScope>& scope,
        const anomaly::UiResourceHandle handle) noexcept override {
        try {
            if (scope == nullptr || !handle || !CanUploadTexture()) {
                return;
            }
            const auto resource = registry.ResourceState(scope, handle);
            if (!resource || resource->kind != anomaly::UiResourceKind::Texture ||
                resource->resource_id == 0) {
                return;
            }
            const std::uint64_t resource_id = resource->resource_id;
            const auto existing = textures_.find(resource_id);
            if (existing != textures_.end()) TrackLease(existing->second.leases, scope, handle);
            if (resource->state == anomaly::UiResourceState::Failed) {
                return;
            }

            const std::uint64_t generation = registry.DeviceGeneration();
            if (resource->state == anomaly::UiResourceState::Ready &&
                resource->device_generation == generation && existing != textures_.end() &&
                existing->second.device_generation == generation &&
                existing->second.Id(ImmediateMode()) != ImTextureID{}) {
                return;
            }
            if (resource->state != anomaly::UiResourceState::Queued &&
                resource->state != anomaly::UiResourceState::StaleDevice &&
                resource->state != anomaly::UiResourceState::Ready) {
                return;
            }
            // Copy the payload only when the cache must upload or recover it.
            const auto state = registry.TextureState(scope, handle);
            if (!state || state->resource.resource_id != resource_id ||
                state->resource.state == anomaly::UiResourceState::Failed ||
                (state->request.format != anomaly::UiTextureFormat::Rgba8 &&
                 state->request.format != anomaly::UiTextureFormat::SharedD3D12) ||
                state->request.encoded_bytes.empty()) {
                return;
            }
            const bool shared = state->request.format == anomaly::UiTextureFormat::SharedD3D12;
            const std::uint64_t byte_size = shared ?
                static_cast<std::uint64_t>(state->request.width)*state->request.height*4U :
                state->request.encoded_bytes.size();
            std::uint64_t maximum_upload_bytes{};
            // D3D11 hands the pixels directly to the device, without a staging allocation.
            if (!shared && (state->request.width == 0 || state->request.height == 0 ||
                    (!ImmediateMode() && !dx12::EstimateUploadBytes(state->request, maximum_upload_bytes)))) {
                static_cast<void>(registry.MarkTextureFailed(scope, handle));
                return;
            }

            std::vector<LeaseReference> leases;
            if (existing != textures_.end()) {
                leases = std::move(existing->second.leases);
                RetireTexture(resource_id);
            }
            ReclaimCompletedUploads();
            const auto [entry_iterator, inserted] = textures_.try_emplace(resource_id);
            static_cast<void>(inserted);
            TextureEntry& entry = entry_iterator->second;
            entry.leases = std::move(leases);
            TrackLease(entry.leases, scope, handle);
            if (byte_size == 0 || byte_size > kUiTextureCacheBudgetBytes ||
                maximum_upload_bytes > kUiTextureCacheBudgetBytes - byte_size ||
                resident_texture_bytes_ >
                    kUiTextureCacheBudgetBytes - byte_size - maximum_upload_bytes) {
                MarkTextureFailedForLeases(registry, resource_id, entry);
                textures_.erase(entry_iterator);
                return;
            }

            entry.device_generation = generation;
            entry.width = state->request.width;
            entry.height = state->request.height;
            if (!CreateTexture(entry, state->request, maximum_upload_bytes)) {
                ReleaseTexture(entry);
                MarkTextureFailedForLeases(registry, resource_id, entry);
                textures_.erase(entry_iterator);
                return;
            }
            entry.byte_size = byte_size;
            resident_texture_bytes_ += byte_size + entry.dx12.upload_byte_size;
            if (!MarkTextureReadyForLeases(
                    registry, resource_id, entry, generation,
                    state->request.width, state->request.height)) {
                RetireTexture(resource_id);
            }
        } catch (...) {
            static_cast<void>(registry.MarkTextureFailed(scope, handle));
        }
    }

    void CollectGarbage(anomaly::UiResourceRegistry& registry) noexcept override {
        try {
            if (has_pending_readbacks_.load(std::memory_order_acquire) ||
                !active_readbacks_.empty()) {
                ProcessReadbacks(registry);
            }
            if (pending_upload_count_ != 0) {
                ReclaimCompletedUploads();
            }
            const std::uint64_t resource_gen = registry.ResourceMutationGeneration();
            if (resource_gen != last_gc_resource_generation_) {
                for (auto iterator = textures_.begin(); iterator != textures_.end();) {
                    const std::uint64_t resource_id = iterator->first;
                    if (!PruneTextureLeases(registry, resource_id, iterator->second) &&
                        !registry.IsResourceLive(resource_id)) {
                        ++iterator;
                        RetireTexture(resource_id);
                    } else {
                        ++iterator;
                    }
                }
                for (auto iterator = fonts_.begin(); iterator != fonts_.end();) {
                    const std::uint64_t resource_id = iterator->first;
                    if (!PruneFontLeases(registry, resource_id, iterator->second) &&
                        !registry.IsResourceLive(resource_id)) {
                        retired_fonts_.push_back(std::move(iterator->second));
                        iterator = fonts_.erase(iterator);
                        font_atlas_dirty_ = true;
                    } else {
                        ++iterator;
                    }
                }
                if (registry.ResourceMutationGeneration() == resource_gen) {
                    last_gc_resource_generation_ = resource_gen;
                }
            }
            if (!retired_textures_.empty()) {
                ReclaimRetiredTextures();
            }
            if (font_atlas_dirty_) {
                RebuildFontAtlas(registry);
            }
        } catch (...) {
        }
    }

    void OnDeviceLost() noexcept override {
        try {
            CancelReadbacks();
            pushed_fonts_ = 0;
            device_generation_ = 0;
            last_gc_resource_generation_ = 0;
            font_atlas_dirty_ = true;
            ReleaseTextures(true);
        } catch (...) {
        }
    }

    bool OnDeviceRebuilt(const std::uint64_t device_generation) noexcept override {
        if (device_generation == 0 || !CanTouchImGui()) return false;
        { std::scoped_lock lock(readbacks_mutex_); readbacks_stopped_ = false; }
        device_generation_ = device_generation;
        last_gc_resource_generation_ = 0;
        // A new backend already has the host fonts configured. OnDeviceLost
        // marks an existing atlas dirty when its device actually changes.
        return true;
    }

private:
    void CancelReadbacks() noexcept {
        std::vector<std::shared_ptr<TextureReadbackRequest>> pending;
        {
            std::scoped_lock lock(readbacks_mutex_);
            readbacks_stopped_ = true;
            pending.swap(readbacks_);
            has_pending_readbacks_.store(false, std::memory_order_release);
        }
        for (const auto& request : pending) request->Cancel();
    }
    void ProcessReadbacks(anomaly::UiResourceRegistry& registry) {
        std::erase_if(active_readbacks_,[](const auto& value) { return value->Finished(); });
        std::vector<std::shared_ptr<TextureReadbackRequest>> pending;
        {
            std::scoped_lock lock(readbacks_mutex_);
            pending.swap(readbacks_);
            has_pending_readbacks_.store(false, std::memory_order_release);
        }
        for (const auto& request : pending) {
            if (request->Cancelled() || request->scope->SourcesFrozen() || ImmediateMode() || !state_.dx12.device || !state_.dx12.render_queue) { request->Publish(); continue; }
            PrepareTexture(registry,request->scope,request->handle);
            const auto resource = registry.ResourceState(request->scope,request->handle);
            const auto found = resource ? textures_.find(resource->resource_id) : textures_.end();
            if (found == textures_.end() || !found->second.dx12.texture || active_readbacks_.size() >= 2) { request->Publish(); continue; }
            // Raw UI uploads are recorded into the host frame list. Their copy
            // must finish before this separate readback submission can sample it.
            if (found->second.dx12.upload_fence && state_.dx12.fence && state_.dx12.fence->GetCompletedValue() < found->second.dx12.upload_fence) {
                std::scoped_lock lock(readbacks_mutex_);
                readbacks_.push_back(request);
                has_pending_readbacks_.store(true, std::memory_order_release);
                continue;
            }
            const auto gpu = std::make_shared<TextureReadbackGpu>();
            const bool submitted = gpu->Submit(state_.dx12.device,state_.dx12.render_queue,found->second.dx12.texture.Get(),found->second.dx12.read_state);
            if (gpu->submitted) active_readbacks_.push_back(gpu);
            if (gpu->unfenced) state_.dx12.submission_unfenced = true;
            if (!submitted) { request->Publish(); continue; }
            request->Publish([gpu,weak = std::weak_ptr(request)](std::span<std::uint8_t> destination) {
                const auto owner = weak.lock(); return owner && gpu->Read(destination,*owner);
            });
        }
    }
    // True while the overlay draws through the immediate context, which is the
    // whole of D3D11 submission: no queue, no fences, no descriptor heaps, and
    // therefore none of the deferral the D3D12 paths below need.
    [[nodiscard]] bool ImmediateMode() const noexcept {
        return state_.render_api == EmbeddedRenderApi::D3D11;
    }

    [[nodiscard]] bool CanTouchImGui() const noexcept {
        if (state_.imgui_context == nullptr ||
            ImGui::GetCurrentContext() != state_.imgui_context) {
            return false;
        }
        if (ImmediateMode()) {
            return state_.dx11.initialized && state_.dx11.device != nullptr;
        }
        return state_.dx12.initialized && state_.dx12.device != nullptr &&
            state_.dx12.shader_heap != nullptr;
    }

    [[nodiscard]] bool CanUploadTexture() const noexcept {
        if (!CanTouchImGui()) return false;
        if (ImmediateMode()) return true;
        return state_.dx12.command_list != nullptr && state_.dx12.shader_descriptors.Available() != 0;
    }

    [[nodiscard]] bool CanRebuildFontAtlas() const noexcept {
        if (!CanTouchImGui()) return false;
        // Nothing is in flight to wait for when submission is immediate.
        if (ImmediateMode()) return true;
        return dx12::CanRebuildFontAtlas(state_.dx12);
    }

    static void TrackLease(
        std::vector<LeaseReference>& leases,
        const std::shared_ptr<anomaly::PluginScope>& scope,
        const anomaly::UiResourceHandle handle) {
        const auto found = std::find_if(
            leases.begin(), leases.end(), [handle](const LeaseReference& lease) {
                return lease.handle == handle;
            });
        if (found != leases.end()) {
            found->scope = scope;
            return;
        }
        leases.push_back({scope, handle});
    }

    template <typename IsLive>
    [[nodiscard]] static bool PruneLeases(
        std::vector<LeaseReference>& leases, IsLive&& is_live) {
        const auto stale = std::remove_if(
            leases.begin(), leases.end(), [&is_live](const LeaseReference& lease) {
                return !is_live(lease);
            });
        leases.erase(stale, leases.end());
        return !leases.empty();
    }

    [[nodiscard]] bool PruneFontLeases(
        anomaly::UiResourceRegistry& registry,
        const std::uint64_t resource_id,
        FontEntry& entry) {
        return PruneLeases(entry.leases, [&registry, resource_id](const LeaseReference& lease) {
            const auto scope = lease.scope.lock();
            if (scope == nullptr) return false;
            const auto resource = registry.ResourceState(scope, lease.handle);
            return resource && resource->kind == anomaly::UiResourceKind::Font &&
                resource->resource_id == resource_id;
        });
    }

    [[nodiscard]] bool PruneTextureLeases(
        anomaly::UiResourceRegistry& registry,
        const std::uint64_t resource_id,
        TextureEntry& entry) {
        return PruneLeases(entry.leases, [&registry, resource_id](const LeaseReference& lease) {
            const auto scope = lease.scope.lock();
            if (scope == nullptr) return false;
            const auto resource = registry.ResourceState(scope, lease.handle);
            return resource && resource->kind == anomaly::UiResourceKind::Texture &&
                resource->resource_id == resource_id;
        });
    }

    void MarkFontFailedForLeases(
        anomaly::UiResourceRegistry& registry,
        const std::uint64_t resource_id,
        FontEntry& entry) {
        static_cast<void>(PruneFontLeases(registry, resource_id, entry));
        for (const LeaseReference& lease : entry.leases) {
            const auto scope = lease.scope.lock();
            if (scope != nullptr) {
                static_cast<void>(registry.MarkFontFailed(scope, lease.handle));
            }
        }
    }

    void MarkFontReadyForLeases(
        anomaly::UiResourceRegistry& registry,
        const std::uint64_t resource_id,
        FontEntry& entry,
        const std::uint64_t generation) {
        static_cast<void>(PruneFontLeases(registry, resource_id, entry));
        for (const LeaseReference& lease : entry.leases) {
            const auto scope = lease.scope.lock();
            if (scope != nullptr) {
                static_cast<void>(registry.MarkFontReady(scope, lease.handle, generation));
            }
        }
    }

    void MarkTextureFailedForLeases(
        anomaly::UiResourceRegistry& registry,
        const std::uint64_t resource_id,
        TextureEntry& entry) {
        static_cast<void>(PruneTextureLeases(registry, resource_id, entry));
        for (const LeaseReference& lease : entry.leases) {
            const auto scope = lease.scope.lock();
            if (scope != nullptr) {
                static_cast<void>(registry.MarkTextureFailed(scope, lease.handle));
            }
        }
    }

    [[nodiscard]] bool MarkTextureReadyForLeases(
        anomaly::UiResourceRegistry& registry,
        const std::uint64_t resource_id,
        TextureEntry& entry,
        const std::uint64_t generation,
        const std::uint32_t width,
        const std::uint32_t height) {
        static_cast<void>(PruneTextureLeases(registry, resource_id, entry));
        bool marked{};
        for (const LeaseReference& lease : entry.leases) {
            const auto scope = lease.scope.lock();
            if (scope != nullptr) {
                marked = registry.MarkTextureReady(
                    scope, lease.handle, generation, width, height) || marked;
            }
        }
        return marked;
    }

    [[nodiscard]] bool CreateTexture(
        TextureEntry& entry, const anomaly::UiTextureRequest& request,
        const std::uint64_t maximum_upload_bytes) noexcept {
        if (request.format != anomaly::UiTextureFormat::SharedD3D12) {
            if (request.width == 0 || request.height == 0 || request.encoded_bytes.empty() ||
                static_cast<std::uint64_t>(request.width) * request.height * 4U !=
                    request.encoded_bytes.size()) {
                return false;
            }
            if (ImmediateMode()) return dx11::CreateTexture(state_.dx11.device, entry.dx11, request);
        } else if (ImmediateMode()) {
            return false;
        }
        return dx12::CreateTexture(state_.dx12, entry.dx12, request, maximum_upload_bytes,
            pending_upload_count_);
    }

    void RebuildFontAtlas(anomaly::UiResourceRegistry& registry) noexcept {
        // ImGui invalidates the prior atlas and releases its descriptor while
        // rebuilding. Defer that mutation until every submitted frame that
        // could reference the old atlas has reached the shared fence.
        if (!font_atlas_dirty_ || !CanRebuildFontAtlas()) return;

        ImGuiIO& io = ImGui::GetIO();
        const bool immediate = ImmediateMode();
        if (immediate) {
            ImGui_ImplDX11_InvalidateDeviceObjects();
        } else {
            ImGui_ImplDX12_InvalidateDeviceObjects();
        }
        static_cast<void>(ConfigurePlatformUiFontAtlas(state_.root));
        bool device_objects_ready = true;
        for (auto& [resource_id, entry] : fonts_) {
            entry.font = nullptr;
            if (!registry.IsResourceLive(resource_id) || entry.failed || entry.bytes.empty() ||
                !IsUsableDimension(entry.size_pixels)) {
                continue;
            }
            ImFontConfig configuration;
            configuration.FontDataOwnedByAtlas = false;
            entry.font = io.Fonts->AddFontFromMemoryTTF(
                entry.bytes.data(), static_cast<int>(entry.bytes.size()), entry.size_pixels,
                &configuration, GlyphRangeFor(*io.Fonts, entry.glyph_range));
            if (entry.font == nullptr) {
                entry.failed = true;
                MarkFontFailedForLeases(registry, resource_id, entry);
            } else {
                entry.failed = false;
            }
        }
        const bool created = immediate ? ImGui_ImplDX11_CreateDeviceObjects()
                                       : ImGui_ImplDX12_CreateDeviceObjects();
        if (!created) device_objects_ready = false;
        if (device_objects_ready) {
            const std::uint64_t generation = registry.DeviceGeneration();
            device_generation_ = generation;
            for (auto& [resource_id, entry] : fonts_) {
                if (entry.font != nullptr && !entry.failed) {
                    MarkFontReadyForLeases(registry, resource_id, entry, generation);
                }
            }
        } else {
            for (auto& [resource_id, entry] : fonts_) {
                if (!entry.failed) {
                    MarkFontFailedForLeases(registry, resource_id, entry);
                    entry.failed = true;
                    entry.font = nullptr;
                }
            }
        }
        retired_fonts_.clear();
        font_atlas_dirty_ = false;
    }

    [[nodiscard]] bool IsFenceComplete(const TextureEntry& entry) const noexcept {
        if (ImmediateMode()) return true;
        return entry.dx12.release_fence == 0 ||
            (state_.dx12.fence != nullptr && state_.dx12.fence->GetCompletedValue() >= entry.dx12.release_fence);
    }

    [[nodiscard]] bool IsUploadFenceComplete(const TextureEntry& entry) const noexcept {
        if (ImmediateMode()) return true;
        return entry.dx12.upload_fence == 0 ||
            (state_.dx12.fence != nullptr && state_.dx12.fence->GetCompletedValue() >= entry.dx12.upload_fence);
    }

    void ReleaseResidentBytes(const std::uint64_t byte_size) noexcept {
        if (resident_texture_bytes_ >= byte_size) resident_texture_bytes_ -= byte_size;
        else resident_texture_bytes_ = 0;
    }

    void ReleaseUpload(TextureEntry& entry) noexcept {
        if (entry.dx12.upload != nullptr) {
            entry.dx12.upload.Reset();
            if (pending_upload_count_ != 0) --pending_upload_count_;
        }
        ReleaseResidentBytes(entry.dx12.upload_byte_size);
        entry.dx12.upload_byte_size = 0;
        entry.dx12.upload_fence = 0;
    }

    void ReclaimCompletedUploads() noexcept {
        const auto reclaim = [this](TextureEntry& entry) {
            if (entry.dx12.upload != nullptr && IsUploadFenceComplete(entry)) ReleaseUpload(entry);
        };
        for (auto& [resource_id, entry] : textures_) {
            static_cast<void>(resource_id);
            reclaim(entry);
        }
        for (TextureEntry& entry : retired_textures_) reclaim(entry);
    }

    void RetireTexture(const std::uint64_t resource_id) noexcept {
        const auto found = textures_.find(resource_id);
        if (found == textures_.end()) return;
        if (IsFenceComplete(found->second)) {
            ReleaseTexture(found->second);
        } else {
            retired_textures_.push_back(std::move(found->second));
        }
        textures_.erase(found);
    }

    void ReclaimRetiredTextures() noexcept {
        for (auto iterator = retired_textures_.begin(); iterator != retired_textures_.end();) {
            if (iterator->dx12.upload != nullptr && IsUploadFenceComplete(*iterator)) {
                ReleaseUpload(*iterator);
            }
            if (IsFenceComplete(*iterator)) {
                ReleaseTexture(*iterator);
                iterator = retired_textures_.erase(iterator);
            } else {
                ++iterator;
            }
        }
    }

    void ReleaseTextures(const bool force) noexcept {
        if (!force) {
            for (auto iterator = textures_.begin(); iterator != textures_.end();) {
                if (IsFenceComplete(iterator->second)) {
                    ReleaseTexture(iterator->second);
                    iterator = textures_.erase(iterator);
                } else {
                    ++iterator;
                }
            }
            ReclaimRetiredTextures();
            return;
        }
        for (auto& [resource_id, entry] : textures_) {
            static_cast<void>(resource_id);
            ReleaseTexture(entry);
        }
        textures_.clear();
        for (TextureEntry& entry : retired_textures_) {
            ReleaseTexture(entry);
        }
        retired_textures_.clear();
        resident_texture_bytes_ = 0;
    }

    void ReleaseTexture(TextureEntry& entry) noexcept {
        entry.dx11.view.Reset();
        entry.dx11.texture.Reset();
        if (entry.dx12.cpu.ptr != 0 || entry.dx12.gpu.ptr != 0) {
            static_cast<void>(state_.dx12.shader_descriptors.Free(entry.dx12.cpu, entry.dx12.gpu));
            entry.dx12.cpu = {};
            entry.dx12.gpu = {};
        }
        ReleaseUpload(entry);
        entry.dx12.texture.Reset();
        ReleaseResidentBytes(entry.byte_size);
        entry.byte_size = 0;
        entry.dx12.release_fence = 0;
    }

    EmbeddedState& state_;
    std::mutex readbacks_mutex_;
    std::vector<std::shared_ptr<TextureReadbackRequest>> readbacks_;
    std::atomic_bool has_pending_readbacks_{};
    std::vector<std::shared_ptr<TextureReadbackGpu>> active_readbacks_;
    bool readbacks_stopped_{};
    std::unordered_map<std::uint64_t, TextureEntry> textures_;
    std::vector<TextureEntry> retired_textures_;
    std::unordered_map<std::uint64_t, FontEntry> fonts_;
    std::vector<FontEntry> retired_fonts_;
    std::uint64_t resident_texture_bytes_{};
    std::uint64_t device_generation_{};
    std::uint64_t last_gc_resource_generation_{};
    std::size_t pending_upload_count_{};
    std::size_t pushed_fonts_{};
    bool font_atlas_dirty_{};
};

}  // namespace

std::shared_ptr<anomaly::UiResourceRenderBackend>
CreateEmbeddedUiResourceRenderBackend(EmbeddedState& state) noexcept {
    try {
        return std::make_shared<EmbeddedUiResourceRenderBackend>(state);
    } catch (...) {
        return {};
    }
}

}  // namespace ue5mem::embedded
