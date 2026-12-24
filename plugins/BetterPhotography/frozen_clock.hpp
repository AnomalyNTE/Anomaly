#pragma once
#include "engine.hpp"
#include <anomaly/plugin_capture_clock.hpp>
#include <exception>

namespace better_photography {
// Game only. Never pause the process or the render callbacks used for readback.
class FrozenClock {
public:
    void Begin(Engine& engine,const anomaly::sdk::Localizer& localizer) {
        engine.TimePreflight();
        const auto settings=engine.WorldSettings();
        if(!engine.IsA(settings,"HTWorldSettings"))
            throw std::runtime_error(localizer.Text("camera.time_unavailable","This world does not support freezing game time"));
        settings_=engine.Pin(settings);
        dilation_=engine.FloatProperty(settings,"TimeDilation");
        minimum_dilation_=engine.FloatProperty(settings,"MinGlobalTimeDilation");
        start_=engine.GameSeconds();
        seconds_=0;
        restored_=false;
        moved_=localizer.Text("photo.clock_moved","Game time advanced during capture. The photo was discarded.");
        restore_error_=localizer.Text("camera.time_restore_failed","The original game time settings could not be restored");
        if(!lease_.Acquire()) throw std::runtime_error(localizer.Text("camera.clock_busy","Another capture is controlling game time"));
        active_=true;
        try {
            engine.WriteProperty(settings,{"MinGlobalTimeDilation","FloatProperty",4},0.0f);
            engine.WorldDilation(settings,0.0f);
        } catch(...) {Restore(engine,true);throw;}
    }
    void Tick(Engine& engine) {
        if(!active_) return;
        seconds_=engine.GameSeconds()-start_;
        const auto settings=engine.Resolve(settings_);
        if(seconds_!=0. || !settings || engine.FloatProperty(settings,"TimeDilation")!=0.f)
            throw std::runtime_error(moved_);
    }
    void Restore(Engine& engine,bool same_world) {
        if(!active_) return;
        active_=false;
        struct Release { camera_capture::ClockLease& lease; ~Release(){lease.Release();} } release{lease_};
        // Only the saved, generation-checked settings can be restored when a
        // level transition invalidates the current world.
        const auto settings=engine.Resolve(settings_);
        if(!settings) {
            if(same_world) throw std::runtime_error(restore_error_);
            return;
        }
        std::exception_ptr failure;
        try {engine.WriteProperty(settings,{"MinGlobalTimeDilation","FloatProperty",4},minimum_dilation_);}
        catch(...) {failure=std::current_exception();}
        engine.WorldDilation(settings,dilation_);
        if(failure) std::rethrow_exception(failure);
        if(engine.FloatProperty(settings,"TimeDilation")!=dilation_ ||
            engine.FloatProperty(settings,"MinGlobalTimeDilation")!=minimum_dilation_)
            throw std::runtime_error(restore_error_);
        restored_=true;
    }
    double Seconds() const {return seconds_;}
    bool Restored() const {return restored_;}
private:
    camera_capture::ClockLease lease_;
    Handle settings_{};
    float dilation_{},minimum_dilation_{};
    double start_{},seconds_{};
    bool active_{},restored_{};
    std::string moved_,restore_error_;
};
}
