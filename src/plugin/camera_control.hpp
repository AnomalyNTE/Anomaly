#pragma once

#include "anomaly/plugin_scope.hpp"
#include "anomaly/sdk/services/camera_control.h"

#include <algorithm>
#include <memory>
#include <mutex>
#include <vector>

namespace anomaly {

// Participants update serially on Game. Scope teardown can also remove a
// request on Lifecycle, including one waiting behind the current owner.
class CameraControlRegistry final {
    struct Entry {
        PluginScope* scope;
        std::uint32_t priority;
        std::uint64_t token;
    };
    struct State {
        std::mutex mutex;
        std::vector<Entry> requests;
        PluginScope* owner{};
    };
    std::shared_ptr<State> state_ = std::make_shared<State>();

public:
    std::uint32_t Request(PluginScope& scope, std::uint32_t priority) {
        std::unique_lock lock(state_->mutex);
        auto& requests = state_->requests;
        const auto found = std::find_if(requests.begin(), requests.end(),
            [&](const Entry& entry) { return entry.scope == &scope; });
        if (!priority) {
            if (found != requests.end()) {
                const auto token = found->token;
                lock.unlock();
                scope.Release(token);
            }
            return ANOMALY_STATUS_V1_OK;
        }
        if (found == requests.end()) {
            requests.reserve(requests.size() + 1);
            const auto token = scope.Register(PluginResourceKind::CameraControl, "camera-control",
                [state = state_, key = &scope] {
                    std::scoped_lock guard(state->mutex);
                    if (state->owner == key) state->owner = nullptr;
                    std::erase_if(state->requests, [key](const Entry& entry) { return entry.scope == key; });
                });
            if (!token) return ANOMALY_STATUS_V1_UNAVAILABLE;
            requests.push_back({&scope, priority, token});
        } else {
            found->priority = priority;
        }

        // Preserve registration order on ties. Only the outgoing owner can
        // acknowledge preemption. The next Game callback can then take over
        // without overlapping writes, even when the higher priority ran first.
        const auto best = std::max_element(requests.begin(), requests.end(),
            [](const Entry& a, const Entry& b) { return a.priority < b.priority; });
        if (best->scope != &scope) {
            if (state_->owner == &scope) state_->owner = nullptr;
            return ANOMALY_STATUS_V1_CONFLICT;
        }
        if (state_->owner && state_->owner != &scope) return ANOMALY_STATUS_V1_CONFLICT;
        state_->owner = &scope;
        return ANOMALY_STATUS_V1_OK;
    }
};

} // namespace anomaly
