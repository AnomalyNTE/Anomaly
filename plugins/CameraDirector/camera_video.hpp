#pragma once
#include "camera_video_timing.hpp"
#include "engine.hpp"
#include <anomaly/sdk/cpp.hpp>
#include "video_encoder.hpp"
#include "video_downsample.hpp"
#include "world_frame_clock.hpp"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace camera_director {
struct CameraVideoSnapshot {
    std::string state{"idle"},path,error;
    std::uint64_t frames{},total{};
    double route_time{};
    std::uint32_t render_width{},render_height{},settled{},settle_total{};
    double game_seconds{};
    bool time_sync{};
    bool time_restored{};
    std::uint64_t game_step_frames{};
};

// Game owns capture actors. Render only imports the target and submits scoped
// readback work. The encoder thread owns COM/MF and disk I/O, and never calls a
// host service. Only one frame can be in flight, so long exports remain bounded.
class CameraVideoCapture final {
    struct Pixels { std::vector<std::uint8_t> rgba; };
    struct ImportedTarget {
        Handle texture{};
        const AnomalyTextureServiceV1* service{};
        ~ImportedTarget() { if (texture.id) service->release(service->user,texture); }
    };
    struct Job {
        Handle world{};
        CameraPath route;
        CameraVideoSettings video;
        mutable std::mutex mutex;
        std::condition_variable ready;
        std::optional<Pixels> pixels;
        CameraVideoSnapshot snapshot;
        std::atomic_bool cancel{},done{};
        bool failed{};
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
    // Game callback: return false until external scene changes for this exact
    // frame have completed. No frame is skipped while the IPC provider works.
    std::function<bool(std::uint64_t,std::uint64_t)> before_frame;
    // Resolve once per output pose on Game, after the simulation has advanced.
    std::function<CameraKeyframe(CameraKeyframe)> resolve_sample;
    ~CameraVideoCapture() { Stop(); }
    void Initialize(const AnomalyHostApiV1* host,const anomaly::sdk::Localizer& localizer) {
        localizer_=&localizer;
        game_clock_.Initialize(host);
        const anomaly::sdk::Host services(host);
        scheduler_ = services.QuerySized<AnomalySchedulerServiceV1>(ANOMALY_SCHEDULER_SERVICE_V1_ID);
        gpu_ = services.QuerySized<AnomalyGpuTextureServiceV1>(ANOMALY_GPU_TEXTURE_SERVICE_V1_ID,
            offsetof(AnomalyGpuTextureServiceV1,read_rgba8)+sizeof(AnomalyGpuTextureServiceV1::read_rgba8));
        if(gpu_ && gpu_->struct_size>=offsetof(AnomalyGpuTextureServiceV1,maximum_readback_height)+sizeof(gpu_->maximum_readback_height)) {
            maximum_width_=gpu_->maximum_readback_width;maximum_height_=gpu_->maximum_readback_height;
        }
        resolution_error_=localizer.Text("camera.video_resolution_limit","This render size exceeds the running host limit; restart with the updated core for 4K supersampling");
        textures_ = services.QuerySized<AnomalyTextureServiceV1>(ANOMALY_TEXTURE_SERVICE_V1_ID);
        unavailable_ = localizer.Text("camera.video_unavailable","Video capture services are unavailable; restart with the updated D3D12 host");
        busy_error_ = localizer.Text("camera.video_busy","A video export is already running");
        arguments_error_ = localizer.Text("camera.video_arguments","A valid camera route and video settings are required");
        capture_error_ = localizer.Text("camera.video_capture_failed","Video frame capture failed");
        encode_error_ = localizer.Text("camera.video_encode_failed","Video encoding failed; check the output path and H.264 encoder");
        timeout_error_ = localizer.Text("camera.video_timeout","Video frame capture timed out");
        if (Available() && !encoder_thread_.joinable()) encoder_thread_ = std::thread([this] { EncodeLoop(); });
    }
    bool Available() const {
        return scheduler_ && scheduler_->schedule && gpu_ &&
            gpu_->struct_size >= offsetof(AnomalyGpuTextureServiceV1,read_rgba8)+sizeof(gpu_->read_rgba8) &&
            gpu_->request_shared_d3d12 && gpu_->read_rgba8 && textures_ && textures_->release;
    }
    std::uint32_t MaximumWidth() const {return maximum_width_;}
    std::uint32_t MaximumHeight() const {return maximum_height_;}
    std::shared_ptr<const CameraVideoSnapshot> State() const {
        const auto job = current_.load();
        if (!job) return std::make_shared<const CameraVideoSnapshot>();
        std::scoped_lock lock(job->mutex);
        return std::make_shared<const CameraVideoSnapshot>(job->snapshot);
    }
    // Game only. The current camera pose stays fixed during settle and readback.
    const Pose* AppliedPose() const noexcept { return capture_.actor.id ? &capture_.item.pose : nullptr; }
    bool Busy() const {
        const auto job = current_.load();
        const auto frame = frame_.load();
        return (job && !job->done) || (frame && frame->phase.load() != finished);
    }
    // Cancellation can leave readback work draining without another shot.
    bool Capturing() const {
        const auto job = current_.load();
        return job && !job->cancel && !job->done;
    }
    // Game only. File creation and codec initialization happen asynchronously.
    void Start(Engine& engine,Handle world,CameraPath path,CameraVideoSettings video) {
        if (!Available() || !encoder_thread_.joinable()) throw std::runtime_error(unavailable_);
        if (Busy()) throw std::runtime_error(busy_error_);
        if (!world.id || !ValidCameraPath(path) || path.keyframes.size() < 2 ||
            !ValidCameraVideoSettings(video) || (!path.world.empty() && path.world != engine.Path(engine.World())))
            throw std::runtime_error(arguments_error_);
        if(CameraVideoRenderWidth(video)>maximum_width_ || CameraVideoRenderHeight(video)>maximum_height_) throw std::runtime_error(resolution_error_);
        ClearScene(engine,Same(world,capture_world_));
        auto job = std::make_shared<Job>();
        job->world = world; job->route = std::move(path); job->video = std::move(video);
        job->encode_error = encode_error_;
        job->snapshot.state = "preparing"; job->snapshot.path = job->video.path;
        job->snapshot.total = CameraVideoFrameCount(job->route,job->video);
        job->snapshot.render_width=CameraVideoRenderWidth(job->video);
        job->snapshot.render_height=CameraVideoRenderHeight(job->video);
        job->snapshot.settle_total=video.settle_frames;
        job->snapshot.time_sync=job->video.sync_game_time;
        cleanup_error_.clear();clock_cleaned_=scene_cleaned_=false;
        try {if(job->video.sync_game_time) game_clock_.Begin(engine,job->video.fps,*localizer_);}
        catch(...) {clock_cleaned_=scene_cleaned_=true;throw;}
        current_.store(job);
        capture_world_ = world; phase_ = 0; clock_started_ = false; last_capture_ = {};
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
            if(job->video.sync_game_time) {
                std::scoped_lock lock(job->mutex);job->snapshot.game_seconds=game_clock_.Seconds();job->snapshot.game_step_frames=game_clock_.Frame();
            }
            if (capture_.actor.id) engine.Renew(capture_);
            if (frame) {
                if (GetTickCount64() > frame->deadline) { Fail(job,timeout_error_); return; }
                if (frame->phase.load() != finished) return;
                std::uint64_t encoded{};
                { std::scoped_lock lock(job->mutex); encoded = job->snapshot.frames; }
                if (encoded <= frame->index) return;
                frame_.store({}); frame.reset();
            }
            const auto sample_pose = [&](double time) {
                const auto key=SampleCameraPath(job->route,time);
                return resolve_sample ? resolve_sample(key) : key;
            };
            switch (phase_) {
            case 0: {
                engine.PreviewPreflight();
                const auto first = sample_pose(0);
                Pose pose; pose.position = first.position; pose.rotation = first.rotation;
                capture_ = engine.SpawnAuxiliary("/Script/Engine.SceneCapture2D",pose);
                const auto component = engine.ObjectField(engine.Resolve(capture_.actor),"CaptureComponent2D");
                if (!engine.IsA(component,"SceneCaptureComponent2D")) throw std::runtime_error(capture_error_);
                component_ = engine.Pin(component);
                engine.ConfigureSceneCapture(component,static_cast<float>(first.fov));
                phase_ = 1; break;
            }
            case 1:
                target_ = engine.CreateSharedTarget(engine.Resolve(component_),CameraVideoRenderWidth(job->video),CameraVideoRenderHeight(job->video));
                phase_ = 2; break;
            case 2: case 3: case 4:
                // Let the new target and its persistent scene-view state
                // render before starting the clip's wall-clock timeline.
                engine.CaptureScene(component_); ++phase_; break;
            default: {
                std::uint64_t encoded{},total{};
                { std::scoped_lock lock(job->mutex); encoded = job->snapshot.frames; total = job->snapshot.total; }
                if (encoded >= total) return;
                if(sample_prepared_) {
                    if(GetTickCount64()>settle_deadline_) { Fail(job,timeout_error_); return; }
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
                const auto now = std::chrono::steady_clock::now();
                const auto interval = CameraVideoCaptureInterval(job->route,job->video);
                if (clock_started_ && std::chrono::duration<double>(now-last_capture_).count() < interval) return;
                // Every encoded frame gets its own evenly spaced route sample.
                // A slow readback extends the export instead of skipping camera
                // positions and padding the movie with repeated images.
                const std::uint64_t index = encoded;
                if (before_frame && !before_frame(index,total)) return;
                if(!game_clock_.AtFrame(engine,index)) return;
                const double route_time = CameraVideoRouteTime(job->route,index,total);
                const auto sample = sample_pose(route_time);
                Pose pose; pose.position = sample.position; pose.rotation = sample.rotation;
                engine.Move(capture_,pose,false);
                engine.WriteProperty(engine.Resolve(component_),{"FOVAngle","FloatProperty",4},static_cast<float>(sample.fov));
                { std::scoped_lock lock(job->mutex); job->snapshot.route_time = route_time; job->snapshot.settled=0; }
                engine.CaptureScene(component_);
                clock_started_ = true;
                last_capture_ = now;
                sample_prepared_=true;settle_remaining_=job->video.settle_frames-1;
                settle_ready_=render_frame_.load()+2;settle_deadline_=GetTickCount64()+15000;
                break;
            }
            }
        } catch (const std::exception& error) { Fail(job,error.what()); }
          catch (...) { Fail(job,capture_error_); }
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
                const auto result = gpu_->request_shared_d3d12(gpu_->user,shared,CameraVideoRenderWidth(frame->job->video),CameraVideoRenderHeight(frame->job->video),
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
        } catch (...) { Fail(frame->job,capture_error_); frame->phase.store(finished); }
    }
    void Cancel() noexcept {
        if (const auto job = current_.load()) { job->cancel = true; job->ready.notify_all(); }
    }
    // Registered Game stop cleanup runs after scoped callbacks drain. A queued
    // readback may have been revoked without invoking its callback, so its
    // producer can now be retired without waiting for a frame acknowledgement.
    std::string StopGame(Engine& engine,Handle world,bool ready) {
        Cancel();
        frame_.store({});
        ClearScene(engine,ready && Same(world,capture_world_));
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
    static void Fail(const std::shared_ptr<Job>& job,const std::string& error) {
        { std::scoped_lock lock(job->mutex); if (job->done) return; job->failed = true; job->snapshot.error = error; }
        job->cancel = true; job->ready.notify_all();
    }
    static void ANOMALY_CALL ReadFrame(void* raw,Handle) noexcept {
        const auto frame = static_cast<Frame*>(raw)->shared_from_this();
        const auto job = frame->job;
        try {
            if (!job->cancel) {
                Pixels pixels;
                const auto render_width=CameraVideoRenderWidth(job->video),render_height=CameraVideoRenderHeight(job->video);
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
        VideoEncoder encoder;
        std::unique_ptr<VideoDownsample2x> downsample;
        bool finalized{};
        try {
            if (!job->cancel) {
                encoder.Begin(job->video.path,job->video.width,job->video.height,job->video.fps,job->video.bitrate);
                if(job->video.render_scale==2) downsample=std::make_unique<VideoDownsample2x>();
                { std::scoped_lock lock(job->mutex); job->snapshot.path = encoder.OutputPath(); job->snapshot.state = "recording"; }
                while (!job->cancel && encoder.Frames() < job->snapshot.total) {
                    Pixels pixels;
                    {
                        std::unique_lock lock(job->mutex);
                        job->ready.wait(lock,[&] { return job->cancel || job->pixels.has_value(); });
                        if (job->cancel) break;
                        pixels = std::move(*job->pixels); job->pixels.reset();
                    }
                    if (job->cancel) break;
                    if(downsample) encoder.WriteFrame(downsample->Process(pixels.rgba,job->video.width,job->video.height));
                    else encoder.WriteFrame(pixels.rgba);
                    {
                        std::scoped_lock lock(job->mutex);
                        job->snapshot.frames = encoder.Frames();
                    }
                }
                if (!job->cancel) {
                    { std::scoped_lock lock(job->mutex); job->snapshot.state = "finalizing"; }
                    encoder.Finish();
                    finalized = true;
                }
            }
        } catch (...) { Fail(job,job->encode_error); }
        if (job->cancel && !finalized) encoder.Cancel();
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
        try {game_clock_.Restore(engine,same_world);}
        catch(const std::exception& error){cleanup_error_=error.what();}
        catch(...){cleanup_error_=localizer_->Text("camera.time_restore_failed","The original game time settings could not be restored");}
        if(const auto job=current_.load()) {
            std::scoped_lock lock(job->mutex);
            job->snapshot.time_restored=!job->video.sync_game_time || game_clock_.Restored();
            if(job->snapshot.error.empty() && !cleanup_error_.empty()) job->snapshot.error=cleanup_error_;
        }
    }
    void ClearScene(Engine& engine,bool same_world) {
        if(scene_cleaned_) return;
        RestoreClock(engine,same_world);
        imported_.store({});
        if (same_world) {
            try { if (target_.id) engine.ReleaseSharedTarget(component_,target_); } catch (...) {}
            try { if (capture_.actor.id) engine.Destroy(capture_); } catch (...) {}
        }
        capture_ = {}; component_ = {}; target_ = {}; capture_world_ = {}; phase_ = 0;
        sample_prepared_=false;settle_remaining_=0;
        scene_cleaned_=true;
    }
    const AnomalySchedulerServiceV1* scheduler_{};
    const anomaly::sdk::Localizer* localizer_{};
    WorldFrameClock game_clock_;
    const AnomalyGpuTextureServiceV1* gpu_{};
    const AnomalyTextureServiceV1* textures_{};
    std::string unavailable_,busy_error_,arguments_error_,capture_error_,encode_error_,timeout_error_,resolution_error_;
    std::uint32_t maximum_width_{2048},maximum_height_{2048};
    std::atomic<std::shared_ptr<Job>> current_;
    std::atomic<std::shared_ptr<Frame>> frame_;
    std::atomic<std::shared_ptr<ImportedTarget>> imported_;
    std::atomic<std::uint64_t> render_frame_{};
    LiveItem capture_;
    Handle component_{},target_{},capture_world_{};
    unsigned phase_{};
    bool clock_started_{};
    bool sample_prepared_{};
    bool clock_cleaned_{true},scene_cleaned_{true};
    std::string cleanup_error_;
    std::uint32_t settle_remaining_{};
    std::uint64_t settle_ready_{},settle_deadline_{};
    std::chrono::steady_clock::time_point last_capture_;
    std::mutex encoder_mutex_;
    std::condition_variable encoder_ready_;
    std::shared_ptr<Job> next_job_;
    bool stopping_{};
    std::thread encoder_thread_;
};
}
