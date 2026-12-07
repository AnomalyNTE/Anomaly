#include "anomaly/plugin_scope.hpp"

#include <algorithm>
#include <atomic>
#include <utility>

namespace anomaly {

struct PluginScope::BarrierState {
    // Packed atomic state eliminates mutex locks and WakeAllConditionVariable
    // syscalls on every AcquireCallback/CallbackLease::Reset hot path:
    //   bits [0..59]: in_flight callback count
    //   bit 60: accepting new callbacks
    //   bit 61: lifecycle_allowed (set once BeginStop drains in_flight to 0)
    //   bit 62: waiter present in BeginStop
    static constexpr std::uint64_t kAcceptingBit = 1ULL << 60;
    static constexpr std::uint64_t kLifecycleBit = 1ULL << 61;
    static constexpr std::uint64_t kWaiterBit = 1ULL << 62;
    static constexpr std::uint64_t kCountMask = kAcceptingBit - 1ULL;

    std::atomic<std::uint64_t> packed{kAcceptingBit};
    std::mutex mutex;
    std::condition_variable condition;
};

std::uint64_t ResourceLedger::Register(
    std::string owner, std::uint64_t generation,
    PluginResourceKind kind, std::string label, Revoker revoker) {
    std::scoped_lock lock(mutex_);
    const std::uint64_t token = next_token_++;
    entries_.emplace(token, Entry{
        PluginResourceRecord{token, std::move(owner), generation, kind, std::move(label)},
        std::move(revoker)});
    return token;
}

bool ResourceLedger::Release(std::uint64_t token) noexcept {
    Revoker revoker;
    {
        std::scoped_lock lock(mutex_);
        const auto found = entries_.find(token);
        if (found == entries_.end()) return false;
        revoker = std::move(found->second.revoker);
        entries_.erase(found);
    }
    if (revoker) {
        try { revoker(); } catch (...) {}
    }
    return true;
}

std::size_t ResourceLedger::Revoke(std::string_view owner, std::uint64_t generation) noexcept {
    std::vector<Entry> revoked;
    {
        std::scoped_lock lock(mutex_);
        for (auto iterator = entries_.begin(); iterator != entries_.end();) {
            if (iterator->second.record.owner == owner &&
                iterator->second.record.generation == generation) {
                revoked.push_back(std::move(iterator->second));
                iterator = entries_.erase(iterator);
            } else {
                ++iterator;
            }
        }
    }
    std::sort(revoked.begin(), revoked.end(), [](const Entry& left, const Entry& right) {
        return left.record.token > right.record.token;
    });
    for (Entry& entry : revoked) {
        if (!entry.revoker) continue;
        try { entry.revoker(); } catch (...) {}
    }
    return revoked.size();
}

std::size_t ResourceLedger::RevokeExcept(
    const std::string_view owner, const std::uint64_t generation,
    const PluginResourceKind preserved_kind) noexcept {
    std::vector<Entry> revoked;
    {
        std::scoped_lock lock(mutex_);
        for (auto iterator = entries_.begin(); iterator != entries_.end();) {
            if (iterator->second.record.owner == owner &&
                iterator->second.record.generation == generation &&
                iterator->second.record.kind != preserved_kind) {
                revoked.push_back(std::move(iterator->second));
                iterator = entries_.erase(iterator);
            } else {
                ++iterator;
            }
        }
    }
    std::sort(revoked.begin(), revoked.end(), [](const Entry& left, const Entry& right) {
        return left.record.token > right.record.token;
    });
    for (Entry& entry : revoked) {
        if (!entry.revoker) continue;
        try { entry.revoker(); } catch (...) {}
    }
    return revoked.size();
}

std::vector<PluginResourceRecord> ResourceLedger::Snapshot(
    std::optional<std::string_view> owner) const {
    std::vector<PluginResourceRecord> result;
    std::scoped_lock lock(mutex_);
    result.reserve(entries_.size());
    for (const auto& [token, entry] : entries_) {
        if (!owner || entry.record.owner == *owner) result.push_back(entry.record);
    }
    std::sort(result.begin(), result.end(),
        [](const PluginResourceRecord& left, const PluginResourceRecord& right) {
            return left.token < right.token;
        });
    return result;
}

PluginScope::CallbackLease::~CallbackLease() { Reset(); }

PluginScope::CallbackLease::CallbackLease(CallbackLease&& other) noexcept
    : state_(std::move(other.state_)) {}

PluginScope::CallbackLease& PluginScope::CallbackLease::operator=(CallbackLease&& other) noexcept {
    if (this != &other) {
        Reset();
        state_ = std::move(other.state_);
    }
    return *this;
}

void PluginScope::CallbackLease::Reset() noexcept {
    if (!state_) return;
    const std::uint64_t prev = state_->packed.fetch_sub(1ULL, std::memory_order_acq_rel);
    const std::uint64_t prev_count = prev & BarrierState::kCountMask;
    if (prev_count == 1ULL && (prev & BarrierState::kWaiterBit) != 0) {
        std::scoped_lock lock(state_->mutex);
        state_->condition.notify_all();
    }
    state_.reset();
}

PluginScope::PluginScope(
    std::shared_ptr<ResourceLedger> ledger, std::string owner, std::uint64_t generation)
    : ledger_(std::move(ledger)), owner_(std::move(owner)), generation_(generation),
      barrier_(std::make_shared<BarrierState>()) {}

std::uint64_t PluginScope::Register(
    PluginResourceKind kind, std::string label, ResourceLedger::Revoker revoker) {
    std::scoped_lock barrier_lock(barrier_->mutex);
    if ((barrier_->packed.load(std::memory_order_acquire) & BarrierState::kAcceptingBit) == 0) {
        return 0;
    }
    return ledger_->Register(owner_, generation_, kind, std::move(label), std::move(revoker));
}

bool PluginScope::Release(std::uint64_t token) noexcept { return ledger_->Release(token); }

PluginScope::CallbackLease PluginScope::AcquireCallback(std::uint64_t generation) noexcept {
    if (generation != generation_) return {};
    std::uint64_t current = barrier_->packed.load(std::memory_order_acquire);
    while ((current & BarrierState::kAcceptingBit) != 0) {
        if (barrier_->packed.compare_exchange_weak(
                current, current + 1ULL,
                std::memory_order_acq_rel, std::memory_order_acquire)) {
            return CallbackLease(barrier_);
        }
    }
    return {};
}

bool PluginScope::FreezeCallbackSources() noexcept {
    std::scoped_lock lock(barrier_->mutex);
    const std::uint64_t prev =
        barrier_->packed.fetch_and(~BarrierState::kAcceptingBit, std::memory_order_acq_rel);
    return (prev & BarrierState::kAcceptingBit) != 0;
}

PluginScope::CallbackLease PluginScope::AcquireLifecycleLease(
    std::uint64_t generation) noexcept {
    if (generation != generation_) return {};
    std::uint64_t current = barrier_->packed.load(std::memory_order_acquire);
    while ((current & BarrierState::kLifecycleBit) != 0) {
        if (barrier_->packed.compare_exchange_weak(
                current, current + 1ULL,
                std::memory_order_acq_rel, std::memory_order_acquire)) {
            return CallbackLease(barrier_);
        }
    }
    return {};
}

bool PluginScope::BeginStop(std::chrono::milliseconds timeout) noexcept {
    std::unique_lock lock(barrier_->mutex);
    std::uint64_t current = barrier_->packed.load(std::memory_order_acquire);
    while (true) {
        const std::uint64_t next =
            (current & ~BarrierState::kAcceptingBit) | BarrierState::kWaiterBit;
        if (barrier_->packed.compare_exchange_weak(
                current, next, std::memory_order_acq_rel, std::memory_order_acquire)) {
            break;
        }
    }
    const auto is_drained = [&] {
        return (barrier_->packed.load(std::memory_order_acquire) & BarrierState::kCountMask) == 0;
    };
    bool drained{};
    if (timeout == std::chrono::milliseconds::max()) {
        barrier_->condition.wait(lock, is_drained);
        drained = true;
    } else {
        drained = barrier_->condition.wait_for(lock, timeout, is_drained);
    }
    current = barrier_->packed.load(std::memory_order_acquire);
    while (true) {
        std::uint64_t next = current & ~BarrierState::kWaiterBit;
        if (drained) next |= BarrierState::kLifecycleBit;
        if (barrier_->packed.compare_exchange_weak(
                current, next, std::memory_order_acq_rel, std::memory_order_acquire)) {
            break;
        }
    }
    return drained;
}

std::size_t PluginScope::RevokeAllExcept(const PluginResourceKind preserved_kind) noexcept {
    return ledger_->RevokeExcept(owner_, generation_, preserved_kind);
}

std::size_t PluginScope::RevokeAll() noexcept { return ledger_->Revoke(owner_, generation_); }

std::vector<PluginResourceRecord> PluginScope::Resources() const {
    std::vector<PluginResourceRecord> resources = ledger_->Snapshot(owner_);
    resources.erase(std::remove_if(resources.begin(), resources.end(), [&](const auto& record) {
        return record.generation != generation_;
    }), resources.end());
    return resources;
}

PluginScopeSnapshot PluginScope::Snapshot() const {
    PluginScopeSnapshot result;
    result.owner = owner_;
    result.generation = generation_;
    const std::uint64_t state = barrier_->packed.load(std::memory_order_acquire);
    result.accepting_callbacks = (state & BarrierState::kAcceptingBit) != 0;
    result.lifecycle_allowed = (state & BarrierState::kLifecycleBit) != 0;
    result.in_flight_callbacks = static_cast<std::size_t>(state & BarrierState::kCountMask);
    result.resources = Resources().size();
    return result;
}

std::size_t PluginScope::InFlightCallbacks() const noexcept {
    return static_cast<std::size_t>(
        barrier_->packed.load(std::memory_order_acquire) & BarrierState::kCountMask);
}

bool PluginScope::SourcesFrozen() const noexcept {
    return (barrier_->packed.load(std::memory_order_acquire) & BarrierState::kAcceptingBit) == 0;
}

}  // namespace anomaly
