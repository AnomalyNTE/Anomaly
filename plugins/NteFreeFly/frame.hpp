#pragma once
#include "motion.hpp"
#include <anomaly/sdk/cpp.hpp>

namespace character_flight {
inline bool SameHandle(AnomalyGenerationHandleV1 a,AnomalyGenerationHandleV1 b) {
    return a.id && a.id==b.id && a.generation==b.generation;
}
inline bool Fresh(uint32_t flags) {
    return (flags&ANOMALY_NTE_SNAPSHOT_V1_VALID) && !(flags&(ANOMALY_NTE_SNAPSHOT_V1_STALE|ANOMALY_NTE_SNAPSHOT_V1_PARTIAL));
}
inline bool CameraSnapshot(const AnomalyNtePlayerServiceV1* player,AnomalyGenerationHandleV1 world,Vector& rotation) {
    if (!player || !player->snapshot || !player->camera_snapshot) return false;
    AnomalyNtePlayerSnapshotV1 local{sizeof(local)};
    AnomalyNteCameraSnapshotV1 camera{sizeof(camera)};
    if (!anomaly::sdk::Succeeded(player->snapshot(player->user,&local)) || !Fresh(local.flags) ||
        !anomaly::sdk::Succeeded(player->camera_snapshot(player->user,&camera)) || !Fresh(camera.flags) ||
        !SameHandle(camera.world,world) || !SameHandle(camera.player,local.handle)) return false;
    Vector value{camera.rotation[0],camera.rotation[1],camera.rotation[2]};
    if (!Finite(value)) return false;
    rotation=value;return true;
}
// Slow status checks use elapsed time, while movement and lifecycle identity
// validation continue on every frame. A hitch does not queue catch-up work.
class StatusInterval {
    double remaining_{};
public:
    void Reset() {remaining_=0;}
    bool Due(double seconds) {
        if (!std::isfinite(seconds) || seconds<0) {Reset();return true;}
        remaining_-=seconds;
        if (remaining_>0) return false;
        remaining_=0.1;return true;
    }
};
}
