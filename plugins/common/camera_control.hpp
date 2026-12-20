#pragma once

#include <anomaly/sdk/cpp.hpp>
#include <cstdint>

namespace anomaly::plugins {

// Editing and explicit playback take precedence over automatic transitions.
enum class CameraPriority : std::uint32_t { Tools = 1, Pose, Teleport, Creative, Director };

class CameraControl final {
public:
    bool Initialize(const AnomalyHostApiV1* host) noexcept {
        service_ = sdk::Host(host).Query<AnomalyCameraControlServiceV1>(
            ANOMALY_CAMERA_CONTROL_SERVICE_V1_ID).get();
        return service_ && service_->struct_size >= sizeof(*service_) && service_->request;
    }

    // Game only. A pending request must stay registered until the previous
    // owner has had a chance to remove its hook or restore its view target.
    [[nodiscard]] bool Request(CameraPriority priority) noexcept {
        const auto status = service_->request(service_->user, static_cast<std::uint32_t>(priority));
        requested_ = sdk::Succeeded(status) || status.code == ANOMALY_STATUS_V1_CONFLICT;
        return sdk::Succeeded(status);
    }

    void Release() noexcept {
        if (requested_) {
            service_->request(service_->user, 0);
            requested_ = false;
        }
    }

private:
    const AnomalyCameraControlServiceV1* service_{};
    bool requested_{};
};

} // namespace anomaly::plugins
