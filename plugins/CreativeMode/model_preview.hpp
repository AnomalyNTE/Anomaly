#pragma once
#include "engine.hpp"
#include <optional>

namespace creative_mode {
inline constexpr std::uint32_t PreviewSize = 256;
struct PreviewRequest {
    std::string key,asset;
    std::uint64_t ticket{};
    double yaw{35},elevation{20},zoom{1};
    std::vector<float> custom_data;
};
struct BrowserRequests {
    bool active{};
    std::uint64_t frame{},milliseconds{};
    std::vector<PreviewRequest> images;
    bool interacting{};
    std::string viewer_key;
};
struct GpuCapture {
    PreviewRequest request;
    Handle world{},target{};
    std::uint64_t ready_after_frame{},deadline{};
    std::string error;
    unsigned stage{};
};
// Game owns only UE objects and capture submission. Each tick performs one
// preparation stage. Pixel readback and waits for Render/GPU are absent.
class ModelPreview {
public:
    std::shared_ptr<const GpuCapture> Tick(Engine& engine,const BrowserRequests& wanted,
                                         Handle world,std::uint64_t acknowledged,const anomaly::sdk::Localizer& l10n) {
        // A published capture may still be opening on Render. Keep its producer
        // alive until the host has duplicated the shared handle, even if the
        // player changes page or closes the browser in the meantime.
        if (pending_ && output_ && output_->target.id && acknowledged != pending_->ticket &&
            (!wanted.active || std::none_of(wanted.images.begin(),wanted.images.end(),[&](const auto& r) { return r.ticket == pending_->ticket; }))) return output_;
        if (!wanted.active) { Clear(engine); return {}; }
        for (auto it = completed_.begin(); it != completed_.end();) {
            if (std::none_of(wanted.images.begin(),wanted.images.end(),[&](const auto& r) { return r.ticket == *it; })) it = completed_.erase(it);
            else ++it;
        }
        if (pending_ && (acknowledged == pending_->ticket ||
            std::none_of(wanted.images.begin(),wanted.images.end(),[&](const auto& r) { return r.ticket == pending_->ticket; }))) {
            if (pending_->key != wanted.viewer_key) ReleaseTarget(engine);
            completed_.insert(pending_->ticket); pending_.reset(); output_.reset(); phase_ = 0; loading_asset_.clear();
        }
        if (!pending_ && target_.id && last_key_ != wanted.viewer_key) ReleaseTarget(engine);
        if (output_) return output_;
        if (!pending_) {
            const auto next = std::find_if(wanted.images.begin(),wanted.images.end(),[&](const auto& r) { return !completed_.contains(r.ticket); });
            if (next == wanted.images.end()) return {};
            pending_ = *next;
            const bool capture_ok = capture_.actor.id && component_.id && engine.Alive(capture_) && engine.Resolve(component_);
            const bool model_ok = model_.actor.id && asset_ == pending_->asset && engine.Alive(model_);
            const bool reuse_target = last_key_ == pending_->key && target_.id && capture_ok;
            if (reuse_target && model_ok && applied_custom_data_ == pending_->custom_data) {
                phase_ = 3;
            } else if (reuse_target && model_ok) {
                phase_ = 1;
            } else {
                phase_ = 0;
                last_key_.clear();
            }
            deadline_ = wanted.milliseconds+30000;
        }
        try {
            if (wanted.milliseconds > deadline_)
                throw std::runtime_error(l10n.Text("error.asset_timeout","The asset could not be loaded in time; select it again to retry"));
            Pose stage; stage.position = {0,0,800000};
            switch (phase_++) {
            case 0:
                if (!bindings_) { engine.PreviewPreflight(); bindings_ = true; }
                if (!capture_.actor.id || !component_.id || !engine.Alive(capture_) || !engine.Resolve(component_)) {
                    ReleaseTarget(engine);
                    capture_ = engine.SpawnAuxiliary("/Script/Engine.SceneCapture2D",stage);
                    const auto component = engine.ObjectField(engine.Resolve(capture_.actor),"CaptureComponent2D");
                    if (!engine.IsA(component,"SceneCaptureComponent2D"))
                        throw std::runtime_error(l10n.Text("error.preview_api","The native model preview interfaces are unavailable"));
                    component_ = engine.Pin(component);
                }
                engine.ConfigureCapture(engine.Resolve(component_));
                break;
            case 1:
                if (!capture_.actor.id || !component_.id || !engine.Alive(capture_) || !engine.Resolve(component_)) {
                    phase_ = 0; loading_asset_.clear(); break;
                }
                if (!EnsureMesh(engine,pending_->asset)) { --phase_; break; }
                if (asset_ != pending_->asset || !model_.actor.id || !engine.Alive(model_)) {
                    const auto component = engine.Resolve(component_);
                    engine.Call("/Script/Engine.SceneCaptureComponent:ClearShowOnlyComponents",component);
                    if (model_.actor.id) engine.Destroy(model_);
                    const auto pose = engine.PreviewMeshPose(pending_->asset,stage);
                    model_ = engine.Spawn({pending_->asset,pose,false},0,true,false); asset_ = pending_->asset;
                    applied_custom_data_.clear();
                    if (!pending_->custom_data.empty()) {
                        engine.SetCustomData(model_,pending_->custom_data);
                        applied_custom_data_ = pending_->custom_data;
                    }
                    engine.PreviewOnly(model_);
                    engine.Call("/Script/Engine.SceneCaptureComponent:ShowOnlyActorComponents",component,[&](Parameters& p) {
                        p.Put("InActor",engine.Resolve(model_.actor)); p.Put("bIncludeFromChildActors",false);
                    });
                } else if (applied_custom_data_ != pending_->custom_data) {
                    engine.SetCustomData(model_,pending_->custom_data);
                    applied_custom_data_ = pending_->custom_data;
                }
                break;
            case 2:
                if (target_.id && last_key_ != pending_->key) ReleaseTarget(engine);
                if (!target_.id) target_ = engine.CreateSharedTarget(engine.Resolve(component_),PreviewSize);
                break;
            case 3:
                Position(engine,*pending_);
                // Add one weak component reference to UE's deferred capture
                // queue. Normal viewport rendering consumes it, including when
                // gameplay is paused. Continuous capture stays disabled.
                engine.CaptureDeferred(component_);
                output_ = std::make_shared<const GpuCapture>(GpuCapture{*pending_,world,target_,wanted.frame+2,deadline_});
                last_key_ = pending_->key;
                break;
            }
        } catch (const std::exception& error) {
            if (phase_ != 2) {
                try { ReleaseTarget(engine); } catch (...) {}
                capture_ = {}; component_ = {}; target_ = {}; last_key_.clear();
            }
            output_ = std::make_shared<const GpuCapture>(GpuCapture{*pending_,world,{},0,deadline_,error.what(),phase_});
        }
        return output_ ? output_ : std::make_shared<const GpuCapture>(GpuCapture{*pending_,world,{},0,deadline_});
    }
    void Renew(Engine& engine) {
        for (const auto* item : {&capture_,&model_}) if (item->actor.id && engine.Alive(*item)) engine.Renew(*item);
    }
    void ResetWorld() {
        capture_ = {}; model_ = {}; component_ = {}; target_ = {};
        pending_.reset(); output_.reset(); completed_.clear(); asset_.clear(); last_key_.clear(); loading_asset_.clear();
        applied_custom_data_.clear();
        bindings_ = false; phase_ = 0;
    }
    void Clear(Engine& engine) {
        ReleaseTarget(engine);
        for (const auto* item : {&capture_,&model_}) if (item->actor.id) engine.Destroy(*item);
        ResetWorld();
    }
private:
    void ReleaseTarget(Engine& engine) {
        if (!target_.id) return;
        engine.ReleaseSharedTarget(component_,target_); target_ = {}; last_key_.clear();
    }
    bool EnsureMesh(Engine& engine,std::string_view asset) {
        if (engine.MeshLoaded(asset)) { loading_asset_.clear(); return true; }
        if (loading_asset_ != asset) { engine.RequestMesh(asset,capture_.actor,++load_uuid_); loading_asset_ = asset; }
        return false;
    }
    void Position(Engine& engine,const PreviewRequest& request) {
        const auto centre = model_.center;
        const auto radius = std::max(10.0,editor::geometry::Length(model_.extent));
        const auto distance = radius/std::sin(std::numbers::pi/8)*1.12*request.zoom;
        const auto yaw = request.yaw*std::numbers::pi/180, pitch = request.elevation*std::numbers::pi/180;
        const Vector offset{distance*std::cos(pitch)*std::cos(yaw),distance*std::cos(pitch)*std::sin(yaw),distance*std::sin(pitch)};
        Pose camera; camera.position = editor::geometry::Add(centre,offset); camera.rotation = {-request.elevation,request.yaw+180,0};
        engine.Move(capture_,camera,false);
    }
    LiveItem capture_,model_;
    Handle component_{},target_{};
    std::string asset_,loading_asset_,last_key_;
    std::vector<float> applied_custom_data_;
    std::int32_t load_uuid_{};
    unsigned phase_{};
    bool bindings_{};
    std::uint64_t deadline_{};
    std::optional<PreviewRequest> pending_;
    std::shared_ptr<const GpuCapture> output_;
    std::set<std::uint64_t> completed_;
};

// Render owns texture leases and shared-handle import. The imported NT handle
// pins its GPU allocation even after the transient UE render target is replaced.
class PreviewTextures {
public:
    struct Entry {
        Handle texture{},pending{},source_target{};
        PreviewRequest request;
        std::string error;
        std::uint64_t used{},started{};
        bool requested{},active{};
        std::uint32_t waiting_stage{};
    };
    void SetService(const AnomalyTextureServiceV1* texture,const AnomalyGpuTextureServiceV1* gpu,const AnomalyCoreServiceV1* core = nullptr) { texture_ = texture; gpu_ = gpu; core_ = core; }
    void BeginFrame(std::uint64_t milliseconds) { ++frame_; now_ = milliseconds; requests_ = {false,frame_,now_}; }
    void Active() { requests_.active = true; }
    void Interacting() { requests_.interacting = true; }
    Entry& Need(std::string_view asset) { return EntryFor(std::string(asset)+"|card",asset,35,20,1,false,{}); }
    Entry& Detail(std::string_view asset,double yaw,double elevation,double zoom,bool update,const std::vector<float>& custom_data = {}) {
        return EntryFor(std::string(asset)+"|detail",asset,yaw,elevation,zoom,update,custom_data);
    }
    bool Available() const { return texture_ && gpu_ && gpu_->request_shared_d3d12; }
    // Returns true only when Game can replace the target (imported, failed, or
    // obsolete). Pending native resources are polled once per Render frame.
    bool Accept(const GpuCapture& capture,const Engine& engine,const anomaly::sdk::Localizer& l10n) {
        const auto it = entries_.find(capture.request.key);
        if (it == entries_.end() || it->second.request.ticket != capture.request.ticket) return true;
        auto& entry = it->second;
        entry.active = true;
        if (entry.requested || !entry.error.empty()) return true;
        if (!capture.error.empty()) { entry.error = capture.error; return true; }
        if (now_ > capture.deadline) {
            entry.error = l10n.Text("error.preview_timeout","Model preview timed out; refresh images to try again");
            Log(entry,l10n,"diagnostic.preview_export","Preview export timed out: {0}, native resource stage {1}",entry.waiting_stage); return true;
        }
        if (!capture.target.id) return false;
        if (frame_ < capture.ready_after_frame) return false;
        // The same selected model renders into its existing target on the host
        // graphics queue. Its imported SRV stays valid while the image changes.
        if (entry.texture.id && Same(entry.source_target,capture.target)) {
            entry.requested = true; return true;
        }
        Address shared{};
        try { shared = engine.ShareTarget(capture.target,entry.waiting_stage); }
        catch (const std::exception& error) { entry.error = error.what(); return true; }
        if (!shared) return false;
        if (entry.pending.id && texture_->release) texture_->release(texture_->user,entry.pending);
        entry.pending = {};
        const auto result = gpu_->request_shared_d3d12(gpu_->user,shared,PreviewSize,PreviewSize,ANOMALY_GPU_TEXTURE_V1_FORCE_OPAQUE,&entry.pending);
        CloseSharedNative(shared);
        entry.requested = true; entry.started = now_;
        entry.source_target = capture.target;
        if (result.code != 0) entry.error = l10n.Text("error.preview_gpu","The model preview GPU resource is unavailable");
        return true;
    }
    bool Draw(Entry& entry,float size,const anomaly::sdk::Localizer& l10n) {
        if (!Available() || !texture_->state || !texture_->draw) return false;
        AnomalyTextureStateV1 state{sizeof(state)};
        if (entry.pending.id && texture_->state(texture_->user,entry.pending,&state).code == 0) {
            if (state.flags&ANOMALY_TEXTURE_STATE_V1_FAILED) {
                entry.error = l10n.Text("error.preview_gpu","The model preview GPU resource is unavailable");
                texture_->release(texture_->user,entry.pending); entry.pending = {};
            } else if (state.flags&ANOMALY_TEXTURE_STATE_V1_READY) {
                if (entry.texture.id) texture_->release(texture_->user,entry.texture);
                entry.texture = entry.pending; entry.pending = {};
            }
        }
        if (entry.pending.id && now_ > entry.started+6000) {
            entry.error = l10n.Text("error.preview_timeout","Model preview timed out; refresh images to try again");
            Log(entry,l10n,"diagnostic.preview_import","Preview texture import timed out: {0}, resource flags {1}",state.flags);
            texture_->release(texture_->user,entry.pending); entry.pending = {};
        }
        if (!entry.texture.id) return false;
        if (texture_->state(texture_->user,entry.texture,&state).code != 0 || (state.flags&ANOMALY_TEXTURE_STATE_V1_FAILED)) {
            entry.error = l10n.Text("error.preview_gpu","The model preview GPU resource is unavailable");
            texture_->release(texture_->user,entry.texture); entry.texture = {}; return false;
        }
        return (state.flags&ANOMALY_TEXTURE_STATE_V1_READY) &&
            texture_->draw(texture_->user,entry.texture,size,size,ANOMALY_RGBA_V1(255,255,255,255)).code == 0;
    }
    BrowserRequests FinishFrame() {
        if (requests_.interacting) std::erase_if(requests_.images,[](const auto& request) { return !request.key.ends_with("|detail"); });
        while (entries_.size() > 64) {
            auto it = entries_.end();
            for (auto candidate = entries_.begin(); candidate != entries_.end(); ++candidate)
                if (candidate->second.used != frame_ && (it == entries_.end() || candidate->second.used < it->second.used)) it = candidate;
            // The visible page is the working set; only older pages are cached.
            if (it == entries_.end()) break;
            Release(it->second); entries_.erase(it);
        }
        return std::move(requests_);
    }
    void Refresh() { for (auto& [key,entry] : entries_) { static_cast<void>(key); Release(entry); } entries_.clear(); }
    std::uint64_t Frame() const { return frame_; }
private:
    void Log(const Entry& entry,const anomaly::sdk::Localizer& l10n,const char* key,const char* fallback,std::uint32_t value) {
        if (!core_ || !core_->log) return;
        const auto number = std::to_string(value); const std::array args{std::string_view(entry.request.asset),std::string_view(number)};
        const auto message = l10n.Format(key,fallback,args); core_->log(core_->user,ANOMALY_CORE_LOG_LEVEL_V1_WARNING,anomaly::sdk::StringView(message));
    }
    Entry& EntryFor(std::string key,std::string_view asset,double yaw,double elevation,double zoom,bool update,const std::vector<float>& custom_data) {
        auto [it,inserted] = entries_.try_emplace(key); auto& entry = it->second;
        const bool appearance_changed = !inserted && entry.request.custom_data != custom_data;
        if (inserted || appearance_changed || (update && entry.requested && !entry.pending.id && (entry.request.yaw != yaw || entry.request.elevation != elevation || entry.request.zoom != zoom))) {
            if (entry.pending.id && texture_ && texture_->release) texture_->release(texture_->user,entry.pending);
            entry.pending = {}; entry.request = {std::move(key),std::string(asset),++ticket_,yaw,elevation,zoom,custom_data};
            entry.requested = false; entry.active = false; entry.error.clear(); entry.started = now_;
        }
        entry.used = frame_;
        if (entry.request.key.ends_with("|detail")) requests_.viewer_key = entry.request.key;
        if (Available() && !entry.requested && entry.error.empty()) {
            if (entry.request.key.ends_with("|detail")) requests_.images.insert(requests_.images.begin(),entry.request);
            else requests_.images.push_back(entry.request);
        }
        return entry;
    }
    void Release(Entry& entry) {
        if (!texture_ || !texture_->release) return;
        if (entry.texture.id) texture_->release(texture_->user,entry.texture);
        if (entry.pending.id) texture_->release(texture_->user,entry.pending);
    }
    const AnomalyTextureServiceV1* texture_{};
    const AnomalyGpuTextureServiceV1* gpu_{};
    const AnomalyCoreServiceV1* core_{};
    std::map<std::string,Entry,std::less<>> entries_;
    BrowserRequests requests_;
    std::uint64_t frame_{},ticket_{},now_{};
};
}
