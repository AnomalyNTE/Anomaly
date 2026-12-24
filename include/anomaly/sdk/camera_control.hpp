#pragma once

#include <anomaly/sdk/cpp.hpp>
#include <cstdint>

namespace anomaly::sdk {

class CameraControl final {
public:
    bool Initialize(const AnomalyHostApiV1* host) noexcept {
        const auto* service = Host(host).QuerySized<AnomalyCameraControlServiceV1>(
            ANOMALY_CAMERA_CONTROL_SERVICE_V1_ID);
        if (!service || !service->request) return false;
        service_ = service;
        return true;
    }

    // Game only. A pending request must stay registered until the previous
    // owner has had a chance to remove its hook or restore its view target.
    [[nodiscard]] bool Request(std::uint32_t priority) noexcept {
        if (!service_) return false;
        if (!priority) {
            Release();
            return false;
        }
        const auto status = service_->request(service_->user, priority);
        requested_ = Succeeded(status) || status.code == ANOMALY_STATUS_V1_CONFLICT;
        return Succeeded(status);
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

} // namespace anomaly::sdk
