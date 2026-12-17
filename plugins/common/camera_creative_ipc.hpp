#pragma once
#include <anomaly/sdk/cpp.hpp>

namespace anomaly::plugins::camera_creative {
// Version 1 JSON request/reply, async Game affinity. No UObject or private C++
// types cross the boundary. Completion runs on Worker; copy the reply there.
// status -> world, selection origin, object count, preview owner
// acquire/release -> suspend/resume CreativeMode editor camera ownership
// heartbeat -> renew acquired ownership; read-only status never renews a lease
// build.begin {order: height|groups, selected_only: bool} -> total
// build.step {visible: uint} -> visible,total,settled (max 128 changes per call)
// build.end -> restore the original visibility of this capture's objects
inline constexpr auto Endpoint=sdk::StringView("anomaly.creative-mode.camera");
inline constexpr AnomalyIpcSchemaHashV1 Request{{0x43,0x41,0x4d,0x01,0x01}};
inline constexpr AnomalyIpcSchemaHashV1 Response{{0x43,0x41,0x4d,0x02,0x01}};
inline constexpr std::size_t MaximumBytes=4096;
inline AnomalyIpcEndpointSelectorV1 Selector() {
    AnomalyIpcEndpointSelectorV1 selector{sizeof(selector)};
    selector.endpoint_id=Endpoint; selector.major_version=1;
    selector.request_schema=Request; selector.response_schema=Response;
    return selector;
}
}
