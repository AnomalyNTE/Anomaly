#pragma once
#include <mutex>
#include <utility>

namespace anomaly {
// Game ingress must keep pumping while Lifecycle/Worker owns the plugin gate.
// In particular a stop cleanup queued to Game cannot wait behind that same gate.
template<class F> bool TryGameUpdate(std::mutex& gate, F&& update) {
    std::unique_lock lock(gate, std::try_to_lock);
    if (!lock.owns_lock()) return false;
    std::forward<F>(update)();
    return true;
}
}
