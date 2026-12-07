#pragma once

#include "anomaly/plugin_scope.hpp"

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace anomaly {

class HookBackend {
public:
    virtual ~HookBackend() = default;
    virtual bool Initialize() noexcept = 0;
    virtual void Uninitialize() noexcept = 0;
    virtual bool Create(void* target, void* detour, void** original) noexcept = 0;
    virtual bool Enable(void* target) noexcept = 0;
    virtual bool Disable(void* target) noexcept = 0;
    virtual bool Remove(void* target) noexcept = 0;
    // Batch operations: Queue* defers the work and ApplyQueued performs all of
    // it under a single thread suspension. The default performs each operation
    // immediately, so a backend without batching keeps the same semantics with
    // one suspension per call.
    virtual bool QueueEnable(void* target) noexcept { return Enable(target); }
    virtual bool QueueDisable(void* target) noexcept { return Disable(target); }
    virtual bool ApplyQueued() noexcept { return true; }
};

[[nodiscard]] std::unique_ptr<HookBackend> CreateMinHookBackend();

struct HookRecordView {
    std::string owner;
    std::uint64_t generation{};
    std::string label;
    void* target{};
    bool enabled{};
};

class HookManager final {
public:
    HookManager(
        std::unique_ptr<HookBackend> backend,
        std::shared_ptr<ResourceLedger> ledger = std::make_shared<ResourceLedger>());
    ~HookManager();

    HookManager(const HookManager&) = delete;
    HookManager& operator=(const HookManager&) = delete;

    bool Create(
        std::string owner, std::uint64_t generation, std::string label,
        void* target, void* detour, void** original);
    bool Enable(std::string_view owner, std::uint64_t generation, void* target) noexcept;
    bool EnableOwner(std::string_view owner, std::uint64_t generation) noexcept;
    bool DisableOwner(std::string_view owner, std::uint64_t generation) noexcept;
    bool Remove(
        std::string_view owner, std::uint64_t generation, void* target,
        std::chrono::milliseconds callback_timeout = std::chrono::milliseconds(5000)) noexcept;
    bool RemoveOwner(
        std::string_view owner, std::uint64_t generation,
        std::chrono::milliseconds callback_timeout = std::chrono::milliseconds(5000)) noexcept;
    [[nodiscard]] PluginScope::CallbackLease AcquireCallback(
        std::string_view owner, std::uint64_t generation) noexcept;
    [[nodiscard]] PluginScope::CallbackLease AcquireCallback(
        std::string_view owner, std::uint64_t generation, void* target) noexcept;
    [[nodiscard]] std::shared_ptr<PluginScope> FindOwnerScope(
        std::string_view owner, std::uint64_t generation) const noexcept;
    [[nodiscard]] std::vector<HookRecordView> Snapshot() const;

private:
    struct HookRecord;
    struct OwnerGroup;
    struct OwnerKey {
        std::string owner;
        std::uint64_t generation{};
        bool operator==(const OwnerKey&) const noexcept = default;
    };
    struct OwnerKeyView {
        std::string_view owner;
        std::uint64_t generation{};
    };
    struct OwnerKeyHash {
        using is_transparent = void;
        std::size_t operator()(const OwnerKey& key) const noexcept {
            return Hash(key.owner, key.generation);
        }
        std::size_t operator()(const OwnerKeyView& key) const noexcept {
            return Hash(key.owner, key.generation);
        }
        static std::size_t Hash(std::string_view owner, std::uint64_t generation) noexcept {
            std::size_t h = std::hash<std::string_view>{}(owner);
            h ^= std::hash<std::uint64_t>{}(generation) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
            return h;
        }
    };
    struct OwnerKeyEqual {
        using is_transparent = void;
        bool operator()(const OwnerKey& a, const OwnerKey& b) const noexcept {
            return a.generation == b.generation && a.owner == b.owner;
        }
        bool operator()(const OwnerKey& a, const OwnerKeyView& b) const noexcept {
            return a.generation == b.generation && a.owner == b.owner;
        }
        bool operator()(const OwnerKeyView& a, const OwnerKey& b) const noexcept {
            return a.generation == b.generation && a.owner == b.owner;
        }
    };

    std::unique_ptr<HookBackend> backend_;
    std::shared_ptr<ResourceLedger> ledger_;
    mutable std::mutex mutex_;
    std::unordered_map<OwnerKey, OwnerGroup, OwnerKeyHash, OwnerKeyEqual> groups_;
    std::unordered_map<void*, OwnerKey> targets_;
    bool initialized_{};
};

}  // namespace anomaly
