#pragma once
#include <anomaly/sdk/cpp.hpp>

namespace camera_director {
template<class T> const T* Query(const AnomalyHostApiV1* host, const char* id, std::size_t minimum = sizeof(T)) {
    const auto* table = anomaly::sdk::Host(host).Query<T>(id).get();
    return table && table->struct_size >= minimum ? table : nullptr;
}
inline const AnomalyStorageServiceV1* QueryStorage(const AnomalyHostApiV1* host) {
    return Query<AnomalyStorageServiceV1>(host, ANOMALY_STORAGE_SERVICE_V1_ID,
        offsetof(AnomalyStorageServiceV1, write_atomic) + sizeof(AnomalyStorageServiceV1::write_atomic));
}
}
