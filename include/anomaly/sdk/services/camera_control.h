#pragma once
#include "anomaly/sdk/base.h"

#define ANOMALY_CAMERA_CONTROL_SERVICE_V1_ID "anomaly.camera-control"
#define ANOMALY_CAMERA_CONTROL_SERVICE_V1_VERSION 1u

#ifdef __cplusplus
extern "C" {
#endif

/* Game thread only. Each plugin generation has one request. Call on every
 * update while interested, using a positive priority. Highest priority wins,
 * with earlier requests first on ties. Only OK at a positive priority grants
 * camera control. CONFLICT keeps the request pending. A displaced owner must
 * stop overriding the view and release its camera resources in that callback
 * before another participant takes over. Pass zero to withdraw a request.
 * Scope teardown withdraws it automatically. */
typedef struct AnomalyCameraControlServiceV1 {
    uint32_t struct_size;
    uint32_t service_version;
    void* user;
    AnomalyStatusV1 (ANOMALY_CALL *request)(void* user, uint32_t priority);
} AnomalyCameraControlServiceV1;

#ifdef __cplusplus
}
#endif
