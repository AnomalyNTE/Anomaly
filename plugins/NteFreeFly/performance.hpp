#pragma once
#include <algorithm>
#include <cstdint>
#include <string>
namespace character_flight {
struct FrameTiming {
    uint64_t frames{},nanoseconds{},maximum{},events{},event_nanoseconds{};
    void Add(uint64_t elapsed,uint64_t calls,uint64_t event_time) {
        ++frames;nanoseconds+=elapsed;maximum=(std::max)(maximum,elapsed);events+=calls;event_nanoseconds+=event_time;
    }
    std::string Text(const char* name) const {
        if (!frames) return std::string(name)+": frames=0";
        return std::string(name)+": frames="+std::to_string(frames)+" update_avg_ms="+std::to_string(double(nanoseconds)/frames/1e6)+
            " update_max_ms="+std::to_string(double(maximum)/1e6)+" invoke_per_frame="+std::to_string(double(events)/frames)+
            " invoke_avg_ms="+std::to_string(double(event_nanoseconds)/frames/1e6);
    }
};
}
