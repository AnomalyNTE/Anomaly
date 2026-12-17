#pragma once
#include "camera_path.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace camera_director {
// Include both route endpoints and distribute camera samples evenly. Capture
// throughput controls export wall time, never which route frames are omitted.
inline std::uint64_t CameraVideoFrameCount(const CameraPath& path,const CameraVideoSettings& video) {
    return std::max<std::uint64_t>(2,static_cast<std::uint64_t>(
        std::ceil(CameraPathDuration(path)/path.playback_rate*video.fps)));
}
inline double CameraVideoRouteTime(const CameraPath& path,std::uint64_t frame,std::uint64_t total) {
    return CameraPathDuration(path)*static_cast<double>(std::min(frame,total-1))/static_cast<double>(total-1);
}
inline double CameraVideoCaptureInterval(const CameraPath& path,const CameraVideoSettings& video) {
    return std::max(1.0/video.capture_fps,path.timelapse?path.sample_interval:0.0);
}
inline std::uint32_t CameraVideoRenderWidth(const CameraVideoSettings& video) { return video.width*video.render_scale; }
inline std::uint32_t CameraVideoRenderHeight(const CameraVideoSettings& video) { return video.height*video.render_scale; }
}
