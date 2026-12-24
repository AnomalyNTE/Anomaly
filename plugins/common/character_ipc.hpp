#pragma once

#include <anomaly/sdk/services/ipc.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace anomaly::plugins::character_ipc {

// Shared Windows x64 payloads. Endpoint IDs and schema bytes are part of
// the published v1 contract, including the original "duet-" spelling.
using Actor = AnomalyGenerationHandleV1;
static_assert(sizeof(Actor) == 16);

struct Endpoint {
    const char* id;
    std::uint8_t contract;
    std::uint32_t request_bytes, response_bytes;

    AnomalyIpcEndpointSelectorV1 Selector() const noexcept {
        AnomalyIpcEndpointSelectorV1 value{};
        value.struct_size = sizeof(value);
        value.endpoint_id = {id, std::strlen(id)};
        value.major_version = 1;
        value.request_schema = {{0x44, 0x55, 0x45, 0x54, contract, 1, 1}};
        value.response_schema = {{0x44, 0x55, 0x45, 0x54, contract, 2, 1}};
        return value;
    }
};

template<class T>
bool Read(AnomalyByteSpanV1 request, T& value) noexcept {
    static_assert(std::is_trivially_copyable_v<T>);
    if (request.size != sizeof(value) || !request.data) return false;
    std::memcpy(&value, request.data, sizeof(value));
    return true;
}

template<class T>
AnomalyStatusV1 Write(AnomalyMutableByteSpanV1 response, std::size_t* size,
                      const T& value) noexcept {
    static_assert(std::is_trivially_copyable_v<T>);
    if (!size) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    *size = sizeof(value);
    if (!response.data || response.size < sizeof(value))
        return {ANOMALY_STATUS_V1_BUFFER_TOO_SMALL, 0, {}};
    std::memcpy(response.data, &value, sizeof(value));
    return {ANOMALY_STATUS_V1_OK, 0, {}};
}

inline bool Available(const AnomalyIpcServiceV1* ipc) noexcept {
    return ipc && ipc->register_endpoint && ipc->unregister_endpoint;
}

inline bool Register(const AnomalyIpcServiceV1& ipc, Endpoint endpoint,
                     AnomalyIpcRequestHandlerV1 callback, void* context,
                     AnomalyGenerationHandleV1& handle) noexcept {
    const auto selector = endpoint.Selector();
    AnomalyIpcEndpointDescriptorV1 descriptor{};
    descriptor.struct_size = sizeof(descriptor);
    descriptor.endpoint_id = selector.endpoint_id;
    descriptor.major_version = selector.major_version;
    descriptor.request_schema = selector.request_schema;
    descriptor.response_schema = selector.response_schema;
    descriptor.modes = ANOMALY_IPC_MODE_V1_ASYNC_REQUEST;
    descriptor.affinity = ANOMALY_IPC_AFFINITY_V1_GAME;
    descriptor.timeout_milliseconds = 2000;
    descriptor.reentrancy = ANOMALY_IPC_REENTRANCY_V1_REJECT;
    descriptor.maximum_request_bytes = endpoint.request_bytes;
    descriptor.maximum_response_bytes = endpoint.response_bytes;
    descriptor.maximum_queue_depth = 4;
    return ipc.register_endpoint(ipc.user, &descriptor, callback, context, &handle).code ==
           ANOMALY_STATUS_V1_OK;
}

inline void Unregister(const AnomalyIpcServiceV1* ipc,
                       AnomalyGenerationHandleV1& handle) noexcept {
    if (handle.id) {
        static_cast<void>(ipc->unregister_endpoint(ipc->user, handle));
        handle = {};
    }
}

struct Binding {
    Endpoint endpoint;
    AnomalyIpcRequestHandlerV1 handler;
};

// Publish each provider as a unit. A missing optional service or a failed
// registration leaves the plugin usable through its own UI.
template<std::size_t Count>
class EndpointSet {
public:
    void Start(const AnomalyIpcServiceV1* service, void* context,
               const Binding (&bindings)[Count]) noexcept {
        if (!Available(service)) return;
        service_ = service;
        for (const auto& binding : bindings) {
            if (!Register(*service_, binding.endpoint, binding.handler, context, handles_[registered_])) {
                Stop();
                return;
            }
            ++registered_;
        }
    }

    void Stop() noexcept {
        while (registered_) Unregister(service_, handles_[--registered_]);
        service_ = nullptr;
    }

    std::uint64_t Generation() const noexcept { return handles_.front().generation; }

private:
    const AnomalyIpcServiceV1* service_{};
    std::array<AnomalyGenerationHandleV1, Count> handles_{};
    std::size_t registered_{};
};

} // namespace anomaly::plugins::character_ipc
