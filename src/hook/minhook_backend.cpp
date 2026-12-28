#include "anomaly/hook_manager.hpp"

#include <MinHook.h>

#include <cstdint>
#include <memory>
#include <mutex>

namespace anomaly {
namespace {

// MinHook keeps one process-global hook table, while every HookManager owns its
// own backend. Uninitializing on the first backend teardown would disable and
// free the hooks still owned by the other backends, so lifetime is refcounted
// and only the backend that performed MH_Initialize releases it.
std::mutex g_minhook_mutex;
std::uint32_t g_minhook_users{};
bool g_minhook_owned{};

bool AcquireMinHook() noexcept {
    std::scoped_lock lock(g_minhook_mutex);
    const MH_STATUS status = MH_Initialize();
    if (status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED) return false;
    if (status == MH_OK) g_minhook_owned = true;
    ++g_minhook_users;
    return true;
}

void ReleaseMinHook() noexcept {
    std::scoped_lock lock(g_minhook_mutex);
    if (g_minhook_users == 0) return;
    --g_minhook_users;
    if (g_minhook_users == 0 && g_minhook_owned) {
        static_cast<void>(MH_Uninitialize());
        g_minhook_owned = false;
    }
}

class MinHookBackend final : public HookBackend {
public:
    bool Initialize() noexcept override {
        if (initialized_) return true;
        if (!AcquireMinHook()) return false;
        initialized_ = true;
        return true;
    }
    void Uninitialize() noexcept override {
        if (!initialized_) return;
        initialized_ = false;
        ReleaseMinHook();
    }
    bool Create(void* target, void* detour, void** original) noexcept override {
        return initialized_ && MH_CreateHook(target, detour, original) == MH_OK;
    }
    bool Enable(void* target) noexcept override { return MH_EnableHook(target) == MH_OK; }
    bool Disable(void* target) noexcept override {
        const MH_STATUS status = MH_DisableHook(target);
        return status == MH_OK || status == MH_ERROR_DISABLED;
    }
    bool Remove(void* target) noexcept override { return MH_RemoveHook(target) == MH_OK; }
    bool QueueEnable(void* target) noexcept override {
        const MH_STATUS status = MH_QueueEnableHook(target);
        return status == MH_OK || status == MH_ERROR_ENABLED;
    }
    bool QueueDisable(void* target) noexcept override {
        const MH_STATUS status = MH_QueueDisableHook(target);
        return status == MH_OK || status == MH_ERROR_DISABLED;
    }
    bool ApplyQueued() noexcept override { return MH_ApplyQueued() == MH_OK; }

private:
    bool initialized_{};
};

}  // namespace

std::unique_ptr<HookBackend> CreateMinHookBackend() {
    return std::make_unique<MinHookBackend>();
}

}  // namespace anomaly
