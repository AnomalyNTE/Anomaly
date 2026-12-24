#pragma once
#include <anomaly/sdk/cpp.hpp>

namespace creative_mode {
inline const AnomalyStorageServiceV1* QueryStorage(const AnomalyHostApiV1* host) {
    return anomaly::sdk::Host(host).QuerySized<AnomalyStorageServiceV1>(ANOMALY_STORAGE_SERVICE_V1_ID,
        offsetof(AnomalyStorageServiceV1, write_atomic) + sizeof(AnomalyStorageServiceV1::write_atomic));
}
}
