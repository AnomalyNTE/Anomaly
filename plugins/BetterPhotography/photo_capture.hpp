#pragma once
#include "engine.hpp"
#include <anomaly/sdk/cpp.hpp>
#include <anomaly/sdk/camera_control.hpp>
#include "photo_png.hpp"
#include "frozen_clock.hpp"
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace better_photography {
struct PhotoSnapshot {
    std::string state{"idle"},path,error;
    std::uint64_t frames{},total{};
    std::uint32_t render_width{},render_height{},settled{},settle_total{};
    std::uint32_t columns{},rows{},width{},height{},streamed{};
    double game_seconds{},camera_z{};
    bool time_sync{};
    bool time_restored{};
};

// Game owns capture actors. Render only imports the target and submits scoped
// readback work. The encoder thread owns PNG compression and disk I/O, and never calls a
// host service. Only one frame can be in flight, so long exports remain bounded.
class PhotoCapture final {
    struct Pixels { std::vector<std::uint8_t> rgba; };
    struct ImportedTarget {
        Handle texture{};
        const AnomalyTextureServiceV1* service{};
        ~ImportedTarget() { if (texture.id) service->release(service->user,texture); }
    };
    struct Job {
        Handle world{};
        explicit Job(PhotoPlan plan):photo(std::move(plan)) {}
        PhotoPlan photo;
        mutable std::mutex mutex;
        std::condition_variable ready;
        std::optional<Pixels> pixels;
        PhotoSnapshot snapshot;
        std::atomic_bool cancel{},done{};
        bool failed{},photo_checked{};
        std::string encode_error;
    };
    enum FramePhase : unsigned { pending,importing,reading,finished };
    struct Frame : std::enable_shared_from_this<Frame> {
        std::shared_ptr<Job> job;
        Handle target{};
        std::shared_ptr<ImportedTarget> imported;
        const AnomalyGpuTextureServiceV1* gpu{};
        std::uint64_t index{},ready_frame{},deadline{};
        std::string capture_error;
        std::atomic<unsigned> phase{pending};
    };
public:
    ~PhotoCapture() { Stop(); }
    void Initialize(const AnomalyHostApiV1* host,const anomaly::sdk::Localizer& localizer) {
        localizer_=&localizer;
        const anomaly::sdk::Host services(host);
        camera_control_.Initialize(host);
        player_=services.QuerySized<AnomalyNtePlayerServiceV1>(ANOMALY_NTE_PLAYER_SERVICE_V1_ID);
        scheduler_ = services.QuerySized<AnomalySchedulerServiceV1>(ANOMALY_SCHEDULER_SERVICE_V1_ID);
        gpu_ = services.QuerySized<AnomalyGpuTextureServiceV1>(ANOMALY_GPU_TEXTURE_SERVICE_V1_ID,
            offsetof(AnomalyGpuTextureServiceV1,read_rgba8)+sizeof(AnomalyGpuTextureServiceV1::read_rgba8));
        if(gpu_ && gpu_->struct_size>=offsetof(AnomalyGpuTextureServiceV1,maximum_readback_height)+sizeof(gpu_->maximum_readback_height)) {
            maximum_width_=gpu_->maximum_readback_width;maximum_height_=gpu_->maximum_readback_height;
        }
        textures_ = services.QuerySized<AnomalyTextureServiceV1>(ANOMALY_TEXTURE_SERVICE_V1_ID);
        unavailable_ = localizer.Text("photo.unavailable","Photo capture services are unavailable");
        busy_error_ = localizer.Text("photo.busy","A photo capture is already running");
        photo_error_=localizer.Text("photo.write_failed","Could not save the PNG. Use a new local file name and check the free disk space.");
        capture_error_=localizer.Text("photo.capture_failed","Photo tile capture failed");
        photo_timeout_=localizer.Text("photo.timeout","Photo tile capture timed out");
        if (Available() && !encoder_thread_.joinable()) encoder_thread_ = std::thread([this] { EncodeLoop(); });
    }
    bool Available() const {
        return maximum_width_>=512 && maximum_height_>=512 && scheduler_ && scheduler_->schedule && gpu_ &&
            gpu_->struct_size >= offsetof(AnomalyGpuTextureServiceV1,read_rgba8)+sizeof(gpu_->read_rgba8) &&
            gpu_->request_shared_d3d12 && gpu_->read_rgba8 && textures_ && textures_->release;
    }
    std::uint32_t MaximumWidth() const {return maximum_width_;}
    std::uint32_t MaximumHeight() const {return maximum_height_;}
    std::shared_ptr<const PhotoSnapshot> State() const {
        const auto job = current_.load();
        if (!job) return std::make_shared<const PhotoSnapshot>();
        std::scoped_lock lock(job->mutex);
        return std::make_shared<const PhotoSnapshot>(job->snapshot);
    }
    bool Busy() const {
        const auto job = current_.load();
        const auto frame = frame_.load();
        return (job && (!job->done || !scene_cleaned_)) || (frame && frame->phase.load() != finished);
    }
    static constexpr std::uint32_t kCameraPriority = 6;
    void StartPhoto(Engine& engine,Handle world,PhotoSettings photo) {
        if(!Available() || !encoder_thread_.joinable()) throw std::runtime_error(unavailable_);
        if(Busy()) throw std::runtime_error(busy_error_);
        if(!world.id || !ValidPhoto(photo)) throw std::runtime_error(capture_error_);
        RestorePendingDetails(engine,true);
        auto job=std::make_shared<Job>(PhotoPlan(std::move(photo),maximum_width_,maximum_height_));
        job->world=world;
        const auto& plan=job->photo;
        job->encode_error=photo_error_;
        auto& s=job->snapshot;
        s.state="preparing";s.path=plan.settings.path;s.total=plan.Count();
        s.width=plan.settings.width;s.height=plan.settings.height;s.columns=plan.columns;s.rows=plan.rows;
        s.render_width=plan.Width();s.render_height=plan.Height();
        s.settle_total=plan.settings.settle_frames;s.time_sync=plan.settings.freeze_time;
        ClearScene(engine,Same(job->world,capture_world_));
        cleanup_error_.clear();clock_cleaned_=scene_cleaned_=false;
        try {if(job->snapshot.time_sync) game_clock_.Begin(engine,*localizer_);}
        catch(...) {clock_cleaned_=scene_cleaned_=true;throw;}
        current_.store(job);
        capture_world_ = job->world; phase_ = 0;
        control_deadline_=GetTickCount64()+3000;
        sample_prepared_=false; settle_remaining_=0;
        frame_.store({});
        {
            std::scoped_lock lock(encoder_mutex_);
            next_job_ = job;
        }
        encoder_ready_.notify_one();
    }
    // Game only. Always call this even when the world becomes unavailable.
    void Tick(Engine& engine,Handle world,bool ready) {
        const auto job = current_.load(); if (!job || scene_cleaned_) return;
        const bool same_world = ready && Same(world,job->world);
        if (!same_world) Cancel();
        auto frame = frame_.load();
        try {
            if (job->cancel || job->done) {
                RestoreClock(engine,same_world);
                if (frame) {
                    unsigned expected = pending;
                    frame->phase.compare_exchange_strong(expected,finished);
                    if (frame->phase.load() != finished) return;
                    frame_.store({});
                }
                ClearScene(engine,same_world);
                return;
            }
            game_clock_.Tick(engine);
            if(job->photo.settings.stream_tiles && !clock_cleaned_ && !camera_control_.Request(kCameraPriority)) {
                if(!phase_ && GetTickCount64()<control_deadline_) return;
                throw std::runtime_error(localizer_->Text("camera.player_unavailable","The player camera is unavailable"));
            }
            if(job->snapshot.time_sync) {
                std::scoped_lock lock(job->mutex);job->snapshot.game_seconds=game_clock_.Seconds();
            }
            if (capture_.actor.id) engine.Renew(capture_);
            if (anchor_.actor.id) engine.Renew(anchor_);
            if (frame) {
                if (frame->phase.load() != finished) {
                    if (GetTickCount64() > frame->deadline) throw std::runtime_error(photo_timeout_);
                    return;
                }
                // No more tiles will be rendered. Verify and release the clock
                // before encoding the last band or publishing the file.
                if(frame->index+1==job->snapshot.total && !clock_cleaned_) {
                    RestoreClock(engine,true);
                    if(!cleanup_error_.empty()) throw std::runtime_error(cleanup_error_);
                    {std::scoped_lock lock(job->mutex);job->photo_checked=true;}
                    job->ready.notify_one();
                }
                std::uint64_t encoded{};
                { std::scoped_lock lock(job->mutex); encoded = job->snapshot.frames; }
                if (encoded <= frame->index) return;
                frame_.store({}); frame.reset();
            }
            switch (phase_) {
            case 0: {
                engine.PreviewPreflight();
                const Pose pose=job->photo.Camera(0);
                capture_ = engine.SpawnAuxiliary("/Script/Engine.SceneCapture2D",pose);
                const auto component = engine.ObjectField(engine.Resolve(capture_.actor),"CaptureComponent2D");
                if (!engine.IsA(component,"SceneCaptureComponent2D")) throw std::runtime_error(capture_error_);
                component_ = engine.Pin(component);
                if(job->photo.settings.stream_tiles) {
                    if(player_->get_object_handles(player_->user,nullptr,&controller_).code || !controller_.id)
                        throw std::runtime_error(localizer_->Text("camera.player_unavailable","The player camera is unavailable"));
                    previous_target_=engine.ViewTarget(controller_);
                    // Cascaded shadow maps project a tile-relative rectangle in
                    // orthographic views. Keep other shadows, including bridge silhouettes.
                    for(auto detail:{Engine::Detail::foliage,Engine::Detail::scene,Engine::Detail::cascades}) {
                        if(const auto original=engine.GetDetail(detail)) {
                            saved_detail_.emplace_back(detail,original);
                            engine.SetDetail(detail,0);
                        }
                    }
                }
                engine.ConfigureSceneCapture(component,job->photo);
                phase_ = 1; break;
            }
            case 1:
                target_ = engine.CreateSharedTarget(engine.Resolve(component_),job->snapshot.render_width,job->snapshot.render_height);
                phase_ = 2; break;
            case 2: case 3: case 4:
                // Let the new target and its persistent scene-view state
                // render before reading back the first tile.
                engine.CaptureScene(component_); ++phase_; break;
            default: {
                std::uint64_t encoded{},total{};
                { std::scoped_lock lock(job->mutex); encoded = job->snapshot.frames; total = job->snapshot.total; }
                if (encoded >= total) return;
                if(sample_prepared_) {
                    if(GetTickCount64()>settle_deadline_) throw std::runtime_error(photo_timeout_);
                    if(render_frame_.load()<settle_ready_) return;
                    { std::scoped_lock lock(job->mutex); ++job->snapshot.settled; }
                    if(settle_remaining_) {
                        engine.CaptureScene(component_); --settle_remaining_;
                        settle_ready_=render_frame_.load()+2; settle_deadline_=GetTickCount64()+15000;
                        return;
                    }
                    frame=std::make_shared<Frame>();frame->job=job;frame->target=target_;
                    frame->gpu=gpu_;frame->index=encoded;frame->ready_frame=render_frame_.load();
                    frame->deadline=GetTickCount64()+15000;frame->capture_error=capture_error_;
                    frame_.store(frame);sample_prepared_=false;
                    return;
                }
                const auto tile=static_cast<std::uint32_t>(encoded);
                if(job->photo.settings.stream_tiles) {
                    if(!stream_wait_) {
                        const auto pose=job->photo.Camera(tile);
                        if(!job->photo.settings.clearance_m) engine.Move(capture_,pose);
                        // The aerial camera can be far above the streaming grid; stay at or below the camera Z.
                        const Pose ground{{pose.position[0],pose.position[1],
                            std::min(pose.position[2],std::min(20000.,job->photo.OrthoWidth()*.5))},pose.rotation};
                        if(!anchor_.actor.id) {
                            anchor_=engine.SpawnAuxiliary("/Script/Engine.CameraActor",ground);
                            source_=engine.AddTileSource(anchor_.actor);
                            engine.ViewTarget(controller_,anchor_.actor);
                        } else engine.Move(anchor_,ground);
                        // Allow the partition to evaluate the new transform before
                        // asking whether the requested cells have been activated.
                        stream_wait_=render_frame_.load()+3;
                        // A cold mountain-to-city load can exceed 30 s at LOD 0.
                        settle_deadline_=GetTickCount64()+120000;
                        return;
                    }
                    if(GetTickCount64()>settle_deadline_)
                        throw std::runtime_error(localizer_->Text("photo.stream_timeout","Timed out loading scenery for this tile"));
                    if(render_frame_.load()<stream_wait_ || !engine.TileReady(source_)) return;
                    if(!height_set_) {
                        auto pose=job->photo.Camera(tile);
                        if(job->photo.settings.clearance_m) {
                            const double surface=engine.TileSurface(job->photo,pose);
                            pose.position[2]=surface+job->photo.settings.clearance_m*100.;
                            engine.Move(capture_,pose);
                            // Recheck streaming after bringing the texture view above
                            // the loaded terrain instead of leaving it under the hill.
                            auto view=anchor_.item.pose;
                            view.position[2]=std::min(pose.position[2],surface+view.position[2]);
                            engine.Move(anchor_,view);
                            height_set_=true;
                            stream_wait_=render_frame_.load()+3;
                            return;
                        }
                        if(pose.position[2]>anchor_.item.pose.position[2]) {
                            const double surface=engine.TileSurface(job->photo,pose);
                            auto view=anchor_.item.pose;
                            const double lifted=std::min(pose.position[2],surface+view.position[2]);
                            if(lifted>view.position[2]+100.) {
                                view.position[2]=lifted;
                                engine.Move(anchor_,view);
                                height_set_=true;
                                stream_wait_=render_frame_.load()+3;
                                return;
                            }
                        }
                    }
                    height_set_=false;
                    stream_wait_=0;
                    std::scoped_lock lock(job->mutex);
                    job->snapshot.camera_z=capture_.item.pose.position[2];
                    ++job->snapshot.streamed;
                }
                else if(job->photo.settings.top_down) engine.Move(capture_,job->photo.Camera(tile),false);
                else engine.SetPhotoProjection(engine.Resolve(component_),job->photo,tile);
                { std::scoped_lock lock(job->mutex); job->snapshot.settled=0; }
                engine.CaptureScene(component_);
                sample_prepared_=true;settle_remaining_=job->snapshot.settle_total-1;
                settle_ready_=render_frame_.load()+2;settle_deadline_=GetTickCount64()+15000;
                break;
            }
            }
        } catch (const std::exception& error) { Fail(job,error.what());RestoreClock(engine,same_world); }
          catch (...) { Fail(job,capture_error_);RestoreClock(engine,same_world); }
    }
    // Render only. Neither pixel copying nor encoding runs here.
    void Render(Engine& engine,Handle world,bool ready) {
        const auto serial = render_frame_.fetch_add(1)+1;
        const auto frame = frame_.load();
        if (!frame || !ready || !Same(world,frame->job->world) || frame->job->cancel ||
            frame->job->done || serial < frame->ready_frame) return;
        unsigned expected = pending;
        if (!frame->phase.compare_exchange_strong(expected,importing)) return;
        try {
            auto imported = imported_.load();
            if (!imported) {
                auto next = std::make_shared<ImportedTarget>(); next->service = textures_;
                std::uint32_t stage{}; const auto shared = engine.ShareTarget(frame->target,stage);
                if (!shared) { frame->phase.store(pending); return; }
                const auto result = gpu_->request_shared_d3d12(gpu_->user,shared,frame->job->snapshot.render_width,frame->job->snapshot.render_height,
                    ANOMALY_GPU_TEXTURE_V1_FORCE_OPAQUE|ANOMALY_GPU_TEXTURE_V1_ALL_SHADER_STAGES,&next->texture);
                camera_capture::CloseSharedNative(shared);
                if (result.code != 0) throw std::runtime_error(capture_error_);
                imported_.store(next); imported = std::move(next);
            }
            frame->imported = std::move(imported);
            frame->phase.store(reading);
            Handle task{};
            if (scheduler_->schedule(scheduler_->user,0,ReadFrame,frame.get(),&task).code != 0) {
                throw std::runtime_error(capture_error_);
            }
        } catch (...) { Fail(frame->job,frame->capture_error); frame->phase.store(finished); }
    }
    void Cancel() noexcept {
        if (const auto job = current_.load()) {
            { std::scoped_lock lock(job->mutex); job->cancel = true; }
            job->ready.notify_all();
        }
    }
    // Game only. Retry restoring global detail CVars once a world becomes ready
    // again if an earlier restore happened during a world unload/transition.
    void RestorePendingDetails(Engine& engine,bool require_world) {
        if(saved_detail_.empty()) return;
        std::vector<std::pair<Engine::Detail,int>> remaining;
        for(const auto& [detail,original]:saved_detail_) {
            try {engine.SetDetail(detail,original,require_world);}
            catch(const std::exception& error){cleanup_error_=error.what();remaining.emplace_back(detail,original);}
            catch(...){cleanup_error_=localizer_->Text("photo.detail_failed","Could not verify the requested level of detail");remaining.emplace_back(detail,original);}
        }
        saved_detail_=std::move(remaining);
    }
    // Registered Game stop cleanup runs after scoped callbacks drain. A queued
    // readback may have been revoked without invoking its callback, so its
    // producer can now be retired without waiting for a frame acknowledgement.
    std::string StopGame(Engine& engine,Handle world,bool ready) {
        Cancel();
        frame_.store({});
        ClearScene(engine,ready && Same(world,capture_world_));
        RestorePendingDetails(engine,false);
        return cleanup_error_;
    }
    // Lifecycle only, after scoped callbacks drain. This joins only the private
    // encoding thread; no callback waits for Game or Render during plugin stop.
    void Stop() noexcept {
        Cancel();
        { std::scoped_lock lock(encoder_mutex_); stopping_ = true; }
        encoder_ready_.notify_all();
        if (encoder_thread_.joinable()) encoder_thread_.join();
        frame_.store({});
    }
private:
    static void Fail(const std::shared_ptr<Job>& job,std::string_view error) noexcept {
        {
            std::scoped_lock lock(job->mutex);
            if (job->done) return;
            job->failed = true;
            job->cancel = true;
            try { job->snapshot.error = error; } catch (...) {}
        }
        job->ready.notify_all();
    }
    static void ANOMALY_CALL ReadFrame(void* raw,Handle) noexcept {
        const auto frame = static_cast<Frame*>(raw)->shared_from_this();
        const auto job = frame->job;
        try {
            if (!job->cancel) {
                Pixels pixels;
                const auto render_width=job->snapshot.render_width,render_height=job->snapshot.render_height;
                pixels.rgba.resize(static_cast<std::size_t>(render_width)*render_height*4);
                std::uint32_t width{},height{};
                const auto status = frame->gpu->read_rgba8(frame->gpu->user,frame->imported->texture,
                    {pixels.rgba.data(),pixels.rgba.size()},&width,&height);
                if (status.code || width != render_width || height != render_height)
                    Fail(job,frame->capture_error);
                else if (!job->cancel) {
                    { std::scoped_lock lock(job->mutex); job->pixels = std::move(pixels); }
                    job->ready.notify_one();
                }
            }
        } catch (...) { Fail(job,frame->capture_error); }
        frame->phase.store(finished);
    }
    void EncodeLoop() noexcept {
        for (;;) {
            std::shared_ptr<Job> job;
            {
                std::unique_lock lock(encoder_mutex_);
                encoder_ready_.wait(lock,[&] { return stopping_ || next_job_; });
                if (stopping_) return;
                job = std::move(next_job_);
            }
            Encode(job);
        }
    }
    static void Encode(const std::shared_ptr<Job>& job) noexcept {
        bool finalized{};
        try {
            if (!job->cancel) {
                PhotoPng photo(job->photo);
                photo.Begin();
                { std::scoped_lock lock(job->mutex); job->snapshot.path=photo.OutputPath(); job->snapshot.state="recording"; }
                for(std::uint64_t i=0;!job->cancel && i<job->snapshot.total;++i) {
                    Pixels pixels;
                    {
                        std::unique_lock lock(job->mutex);
                        job->ready.wait(lock,[&] { return job->cancel || job->pixels.has_value(); });
                        if (job->cancel) break;
                        pixels = std::move(*job->pixels); job->pixels.reset();
                    }
                    if (job->cancel) break;
                    photo.Add(pixels.rgba,job->cancel);
                    {
                        std::scoped_lock lock(job->mutex);
                        if(!job->cancel || job->photo.settings.save_tiles) job->snapshot.frames=photo.Count();
                    }
                }
                {
                    std::unique_lock lock(job->mutex);
                    job->ready.wait(lock,[&]{return job->cancel || job->photo_checked;});
                }
                if (!job->cancel) {
                    { std::scoped_lock lock(job->mutex); job->snapshot.state = "finalizing"; }
                    photo.Finish();
                    finalized = true;
                }
            }
        } catch (...) { Fail(job,job->encode_error); }
        {
            std::scoped_lock lock(job->mutex);
            job->pixels.reset();
            job->snapshot.state = finalized ? "completed" : job->failed ? "failed" : "cancelled";
        }
        job->done = true;
    }
    void RestoreClock(Engine& engine,bool same_world) {
        if(clock_cleaned_) return;
        clock_cleaned_=true;
        if(same_world && previous_target_.id && anchor_.actor.id) {
            try {
                if(Same(engine.ViewTarget(controller_),anchor_.actor))
                    engine.ViewTarget(controller_,previous_target_);
            } catch(const std::exception& error){cleanup_error_=error.what();}
              catch(...){cleanup_error_=localizer_->Text("camera.player_unavailable","The player camera is unavailable");}
        }
        if(same_world && anchor_.actor.id) {
            try { engine.Destroy(anchor_); } catch(...) {}
        }
        anchor_={}; source_={}; stream_wait_=0; height_set_=false;
        previous_target_={};controller_={};camera_control_.Release();
        RestorePendingDetails(engine,same_world);
        try {game_clock_.Restore(engine,same_world);}
        catch(const std::exception& error){cleanup_error_=error.what();}
        catch(...){cleanup_error_=localizer_->Text("camera.time_restore_failed","The original game time settings could not be restored");}
        if(const auto job=current_.load()) {
            std::scoped_lock lock(job->mutex);
            job->snapshot.time_restored=!job->snapshot.time_sync || game_clock_.Restored();
            if(job->snapshot.error.empty() && !cleanup_error_.empty()) job->snapshot.error=cleanup_error_;
        }
    }
    void ClearScene(Engine& engine,bool same_world) {
        if(scene_cleaned_) return;
        RestoreClock(engine,same_world);
        imported_.store({});
        if (same_world) {
            try { if (anchor_.actor.id) engine.Destroy(anchor_); } catch (...) {}
            try { if (target_.id) engine.ReleaseSharedTarget(component_,target_); } catch (...) {}
            try { if (capture_.actor.id) engine.Destroy(capture_); } catch (...) {}
        }
        anchor_={}; source_={}; stream_wait_=0; height_set_=false;
        capture_ = {}; component_ = {}; target_ = {}; capture_world_ = {}; phase_ = 0;
        sample_prepared_=false;settle_remaining_=0;
        scene_cleaned_=true;
    }
    const AnomalySchedulerServiceV1* scheduler_{};
    const anomaly::sdk::Localizer* localizer_{};
    FrozenClock game_clock_;
    const AnomalyGpuTextureServiceV1* gpu_{};
    const AnomalyTextureServiceV1* textures_{};
    std::string unavailable_,busy_error_,capture_error_,photo_error_,photo_timeout_;
    std::uint32_t maximum_width_{2048},maximum_height_{2048};
    std::atomic<std::shared_ptr<Job>> current_;
    std::atomic<std::shared_ptr<Frame>> frame_;
    std::atomic<std::shared_ptr<ImportedTarget>> imported_;
    std::atomic<std::uint64_t> render_frame_{};
    LiveItem capture_,anchor_;
    const AnomalyNtePlayerServiceV1* player_{};
    anomaly::sdk::CameraControl camera_control_;
    Handle controller_{},previous_target_{};
    std::uint64_t control_deadline_{};
    std::vector<std::pair<Engine::Detail,int>> saved_detail_;
    Handle component_{},target_{},capture_world_{},source_{};
    std::uint64_t stream_wait_{};
    bool height_set_{};
    unsigned phase_{};
    bool sample_prepared_{};
    bool clock_cleaned_{true},scene_cleaned_{true};
    std::string cleanup_error_;
    std::uint32_t settle_remaining_{};
    std::uint64_t settle_ready_{},settle_deadline_{};
    std::mutex encoder_mutex_;
    std::condition_variable encoder_ready_;
    std::shared_ptr<Job> next_job_;
    bool stopping_{};
    std::thread encoder_thread_;
};
}
