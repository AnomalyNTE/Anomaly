#pragma once
#include "engine.hpp"
#include <anomaly/plugin_capture_clock.hpp>
#include <exception>

namespace camera_director {
// Game only. World simulation advances once per output frame. Render warmup,
// readback and encoding all run at zero world dilation on the same sample.
class WorldFrameClock {
public:
    void Initialize(const AnomalyHostApiV1* host) {
        const auto table=anomaly::sdk::Host(host).Query<AnomalyUe5ProcessEventServiceV1>(ANOMALY_UE5_PROCESS_EVENT_SERVICE_V1_ID).get();
        events_=table && table->struct_size>=offsetof(AnomalyUe5ProcessEventServiceV1,unsubscribe)+sizeof(table->unsubscribe)?table:nullptr;
    }
    void Begin(Engine& engine,std::uint32_t fps,const anomaly::sdk::Localizer& localizer) {
        engine.TimePreflight();
        const auto settings=engine.WorldSettings();
        if(!engine.IsA(settings,"HTWorldSettings")) throw std::runtime_error(localizer.Text("camera.time_unavailable","This world does not support synchronized video export"));
        settings_=engine.Pin(settings);
        minimum_=engine.FloatProperty(settings,"MinUndilatedFrameTime");
        maximum_=engine.FloatProperty(settings,"MaxUndilatedFrameTime");
        dilation_=engine.FloatProperty(settings,"TimeDilation");
        minimum_dilation_=engine.FloatProperty(settings,"MinGlobalTimeDilation");
        start_=engine.GameSeconds();
        error_=localizer.Text("camera.time_step_failed","Game time did not advance by one output frame; export stopped");
        localizer_=&localizer;
        restore_error_=localizer.Text("camera.time_restore_failed","The original game time settings could not be restored");
        if(engine.GamePaused()) throw std::runtime_error(localizer.Text("camera.time_game_paused","Resume the game before synchronized video export"));
        if(!events_ || !events_->subscribe || !events_->unsubscribe) throw std::runtime_error(localizer.Text("camera.time_unavailable","This world does not support synchronized video export"));
        engine_=&engine;pending_error_.clear();
        step_=1.0/static_cast<double>(fps);frame_=0;seconds_=0;stepping_=false;
        if(!lease_.Acquire()) throw std::runtime_error(localizer.Text("camera.clock_busy","Another capture is controlling game time"));
        active_=true;restored_=false;
        try {
            const auto delta=static_cast<float>(step_);
            engine.WriteProperty(settings,{"MinUndilatedFrameTime","FloatProperty",4},delta);
            engine.WriteProperty(settings,{"MaxUndilatedFrameTime","FloatProperty",4},delta);
            engine.WriteProperty(settings,{"MinGlobalTimeDilation","FloatProperty",4},0.0f);
            engine.WorldDilation(settings,0.0f);
            if(events_->subscribe(events_->user,Observe,this,&subscription_).code) throw std::runtime_error(error_);
        } catch(...) { Restore(engine,true);throw; }
    }
    void Tick(Engine&) {
        if(!active_) return;
        if(!pending_error_.empty()) throw std::runtime_error(pending_error_);
        if(stepping_ && GetTickCount64()>step_deadline_) throw std::runtime_error(error_);
    }
    bool AtFrame(Engine& engine,std::uint64_t frame) {
        if(!active_ || frame_==frame) return true;
        if(!stepping_) {engine.WorldDilation(engine.Resolve(settings_),1.0f);stepping_=true;step_deadline_=GetTickCount64()+15000;}
        return false;
    }
    void Restore(Engine& engine,bool same_world) {
        if(!active_ && !subscription_.id) return;
        struct Reset {
            WorldFrameClock& clock;
            ~Reset() {clock.lease_.Release();clock.active_=false;clock.stepping_=false;clock.settings_={};clock.engine_=nullptr;clock.subscription_={};clock.pending_error_.clear();}
        } reset{*this};
        active_=false;stepping_=false;
        if(subscription_.id) {const auto subscription=subscription_;subscription_={};events_->unsubscribe(events_->user,subscription);}
        if(same_world) {
            const auto settings=engine.Resolve(settings_);
            if(!settings) throw std::runtime_error(restore_error_);
            std::exception_ptr failure;
            const auto attempt=[&](auto action){try{action();}catch(...){if(!failure) failure=std::current_exception();}};
            attempt([&]{engine.WriteProperty(settings,{"MinUndilatedFrameTime","FloatProperty",4},minimum_);});
            attempt([&]{engine.WriteProperty(settings,{"MaxUndilatedFrameTime","FloatProperty",4},maximum_);});
            attempt([&]{engine.WriteProperty(settings,{"MinGlobalTimeDilation","FloatProperty",4},minimum_dilation_);});
            attempt([&]{engine.WorldDilation(settings,dilation_);});
            if(failure) std::rethrow_exception(failure);
            if(engine.FloatProperty(settings,"TimeDilation")!=dilation_ || engine.FloatProperty(settings,"MinGlobalTimeDilation")!=minimum_dilation_ || engine.FloatProperty(settings,"MinUndilatedFrameTime")!=minimum_ || engine.FloatProperty(settings,"MaxUndilatedFrameTime")!=maximum_)
                throw std::runtime_error(restore_error_);
            restored_=true;
        }
    }
    double Seconds() const {return seconds_;}
    bool Active() const {return active_;}
    bool Restored() const {return restored_;}
    std::uint64_t Frame() const {return frame_;}
private:
    // Observe on the actual UE Game thread, before the optional plugin Update
    // admission gate. Holding zero dilation here prevents a skipped Update from
    // allowing a second simulation tick. Nested native calls use the same thread.
    static void ANOMALY_CALL Observe(void* raw,Address,Address,void*) noexcept {
        auto& self=*static_cast<WorldFrameClock*>(raw);
        if(!self.active_ || !self.stepping_ || self.observing_ || !self.pending_error_.empty()) return;
        self.observing_=true;
        try {self.ObserveStep();}
        catch(const std::exception& error){self.pending_error_=error.what();}
        catch(...){self.pending_error_=self.error_;}
        self.observing_=false;
    }
    void ObserveStep() {
        const auto actual=engine_->GameSeconds()-start_;
        if(actual<seconds_+step_*0.5) return;
        engine_->WorldDilation(engine_->Resolve(settings_),0.0f);
        stepping_=false;++frame_;seconds_=actual;
        if(std::abs(seconds_-frame_*step_)>0.0002) {
            const auto observed=std::to_string(seconds_),expected=std::to_string(frame_*step_);
            const std::array args{std::string_view(observed),std::string_view(expected)};
            throw std::runtime_error(localizer_->Format("camera.time_step_mismatch","Game time {0} s does not match output time {1} s",args));
        }
    }
    camera_capture::ClockLease lease_;
    Engine* engine_{};
    const AnomalyUe5ProcessEventServiceV1* events_{};
    Handle subscription_{};
    Handle settings_{};
    float minimum_{},maximum_{},dilation_{},minimum_dilation_{};
    bool active_{},stepping_{},restored_{},observing_{};
    std::uint64_t frame_{};
    std::uint64_t step_deadline_{};
    double start_{},seconds_{},step_{};
    std::string error_,restore_error_;
    const anomaly::sdk::Localizer* localizer_{};
    std::string pending_error_;
};
}
