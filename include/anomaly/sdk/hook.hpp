/* AUTO-GENERATED from ABCFramework/sdk/templates/hook.hpp.in - DO NOT EDIT DIRECTLY */
#pragma once

#include "anomaly/sdk/cpp.hpp"
#include <atomic>
#include <utility>

namespace anomaly::sdk {

struct HookOptions final {
    std::int32_t priority{ANOMALY_HOOK_PRIORITY_V2_NORMAL};
    std::uint32_t flags{ANOMALY_HOOK_FLAG_V2_NONE};
};

namespace detail {
inline constexpr AnomalyStatusV1 HookUnavailable() noexcept {
    return {ANOMALY_STATUS_V1_UNAVAILABLE,0,{nullptr,0}};
}
class HookCallbackGuard final {
public:
    HookCallbackGuard() = default;
    template<class Service>
    HookCallbackGuard(const Service* service,AnomalyGenerationHandleV1 hook) noexcept {
        if (service && hook.id && Succeeded(service->begin_callback(service->user,hook,&lease_))) {
            user_ = service->user; end_ = service->end_callback;
        }
    }
    ~HookCallbackGuard() { Reset(); }
    HookCallbackGuard(const HookCallbackGuard&) = delete;
    HookCallbackGuard& operator=(const HookCallbackGuard&) = delete;
    HookCallbackGuard(HookCallbackGuard&& other) noexcept
        : user_(other.user_),end_(std::exchange(other.end_,nullptr)),lease_(other.lease_) {}
    HookCallbackGuard& operator=(HookCallbackGuard&& other) noexcept {
        if (this != &other) { Reset(); user_=other.user_; end_=std::exchange(other.end_,nullptr); lease_=other.lease_; }
        return *this;
    }
    explicit operator bool() const noexcept { return end_ != nullptr; }
    AnomalyGenerationHandleV1 Handle() const noexcept { return end_ ? lease_ : AnomalyGenerationHandleV1{}; }
private:
    void Reset() noexcept { if (end_) { end_(user_,lease_); end_=nullptr; } }
    void* user_{};
    AnomalyStatusV1 (ANOMALY_CALL *end_)(void*,AnomalyGenerationHandleV1){};
    AnomalyGenerationHandleV1 lease_{};
};

template<class Service>
class HookStorage {
public:
    using CallbackGuard = HookCallbackGuard;
    HookStorage() = default;
    ~HookStorage() { static_cast<void>(Release()); }
    HookStorage(const HookStorage&) = delete;
    HookStorage& operator=(const HookStorage&) = delete;
    // Stable storage is required by a detour. Use Reset on a constructed object;
    // factories return prvalues through C++20 guaranteed copy elision.
    HookStorage(HookStorage&&) = delete;
    HookStorage& operator=(HookStorage&&) = delete;
    bool IsCreated() const noexcept { return id_.load(std::memory_order_acquire) != 0; }
    AnomalyGenerationHandleV1 Handle() const noexcept {
        return {id_.load(std::memory_order_acquire),generation_.load(std::memory_order_relaxed)};
    }
    std::uintptr_t Address() const noexcept { return address_.load(std::memory_order_acquire); }
    AnomalyStatusV1 LastStatus() const noexcept { return status_; }
    AnomalyStatusV1 Enable() noexcept {
        if (!IsCreated()) return status_=HookUnavailable();
        status_=service_->enable(service_->user,Handle());
        if (Succeeded(status_)) enabled_.store(true,std::memory_order_release);
        return status_;
    }
    AnomalyStatusV1 Disable() noexcept {
        if (!IsCreated()) return status_=HookUnavailable();
        status_=service_->disable(service_->user,Handle());
        if (Succeeded(status_)) enabled_.store(false,std::memory_order_release);
        return status_;
    }
    AnomalyStatusV1 Release() noexcept {
        if (!IsCreated()) return Ok();
        status_=service_->release(service_->user,Handle());
        if (Succeeded(status_) || status_.code == ANOMALY_STATUS_V1_NOT_FOUND) {
            id_.store(0,std::memory_order_release);
            enabled_.store(false,std::memory_order_release);
        }
        // Keep OriginalDisposeSafe's immutable host stub, including after release.
        return status_;
    }
    CallbackGuard EnterCallback() const noexcept { return CallbackGuard(service_,Handle()); }
protected:
    bool Prepare(const Service* service) noexcept {
        const auto released = Release();
        if (!Succeeded(released) && released.code != ANOMALY_STATUS_V1_NOT_FOUND) return false;
        if (!service || service->struct_size < sizeof(Service) || service->service_version < 2 ||
            !service->create_v2 || !service->enable || !service->disable || !service->release ||
            !service->begin_callback || !service->end_callback) {
            status_=HookUnavailable(); return false;
        }
        service_=service;
        return true;
    }
    void Adopt(std::uintptr_t original_address,std::uintptr_t target,AnomalyGenerationHandleV1 handle,bool enabled) noexcept {
        original_.store(original_address,std::memory_order_release);
        address_.store(target,std::memory_order_release);
        generation_.store(handle.generation,std::memory_order_relaxed);
        id_.store(handle.id,std::memory_order_release);
        enabled_.store(enabled,std::memory_order_release);
    }
    const Service* service_{};
    AnomalyStatusV1 status_{Ok()};
    std::atomic<std::uintptr_t> original_{};
    std::atomic<std::uintptr_t> address_{};
    std::atomic<std::uint64_t> id_{},generation_{};
    std::atomic<bool> enabled_{};
};
}

template<class Signature> class Hook;
template<class Ret,class... Args>
class Hook<Ret(Args...)> final : public detail::HookStorage<AnomalyHookServiceV2> {
public:
    using Function = Ret(ANOMALY_CALL *)(Args...);
    Hook() = default;
    Hook(const AnomalyHookServiceV2* service,const AnomalyHookSpecV2& spec) noexcept { Reset(service,spec); }
    AnomalyStatusV1 Reset(const AnomalyHookServiceV2* service,const AnomalyHookSpecV2& spec) noexcept {
        if (!Prepare(service)) return status_;
        AnomalyHookInfoV2 info{sizeof(info)};
        // Publish this object's fields before enabling, even for START_ENABLED.
        auto disabled=spec; disabled.flags &= ~ANOMALY_HOOK_FLAG_V2_START_ENABLED;
        status_=service_->create_v2(service_->user,&disabled,&info);
        if (!Succeeded(status_)) return status_;
        Adopt(info.original,info.resolved_target,info.handle,false);
        return spec.flags & ANOMALY_HOOK_FLAG_V2_START_ENABLED ? Enable() : status_;
    }
    bool IsEnabled() const noexcept {
        AnomalyHookStateV2 state{sizeof(state)};
        return IsCreated() && service_->state && Succeeded(service_->state(service_->user,Handle(),&state)) && state.enabled;
    }
    Function Original() const noexcept { return reinterpret_cast<Function>(original_.load(std::memory_order_acquire)); }
    Function OriginalDisposeSafe() const noexcept { return Original(); }
};

class HookProvider final {
public:
    HookProvider() = default;
    explicit HookProvider(const AnomalyHostApiV1* host) noexcept
        : HookProvider(Host(host).Query<AnomalyHookServiceV2>(ANOMALY_HOOK_SERVICE_V2_ID,2).get()) {}
    explicit HookProvider(const AnomalyHookServiceV2* service) noexcept {
        if (service && service->struct_size >= sizeof(*service) && service->service_version >= 2 &&
            service->create_v2 && service->enable && service->disable && service->state &&
            service->release && service->begin_callback && service->end_callback) service_=service;
    }
    const AnomalyHookServiceV2* Service() const noexcept { return service_; }
    explicit operator bool() const noexcept { return service_ != nullptr; }

    template<class Sig> Hook<Sig> FromAddress(std::uintptr_t target,typename Hook<Sig>::Function detour,
        std::string_view label,HookOptions options={}) const noexcept {
        auto spec=Spec(ANOMALY_HOOK_V2_FUNCTION,detour,label,options); spec.target=target;
        return Hook<Sig>(service_,spec);
    }
    template<class Sig> AnomalyStatusV1 FromAddress(Hook<Sig>& hook,std::uintptr_t target,typename Hook<Sig>::Function detour,
        std::string_view label,HookOptions options={}) const noexcept {
        auto spec=Spec(ANOMALY_HOOK_V2_FUNCTION,detour,label,options); spec.target=target;
        return hook.Reset(service_,spec);
    }
    template<class Sig> Hook<Sig> FromSymbol(std::string_view module,std::string_view symbol,
        typename Hook<Sig>::Function detour,std::string_view label,HookOptions options={}) const noexcept {
        auto spec=Spec(ANOMALY_HOOK_V2_EXPORT,detour,label,options); spec.module_name=StringView(module); spec.symbol_or_pattern=StringView(symbol);
        return Hook<Sig>(service_,spec);
    }
    template<class Sig> AnomalyStatusV1 FromSymbol(Hook<Sig>& hook,std::string_view module,std::string_view symbol,
        typename Hook<Sig>::Function detour,std::string_view label,HookOptions options={}) const noexcept {
        auto spec=Spec(ANOMALY_HOOK_V2_EXPORT,detour,label,options); spec.module_name=StringView(module); spec.symbol_or_pattern=StringView(symbol);
        return hook.Reset(service_,spec);
    }
    template<class Sig> Hook<Sig> FromImport(std::string_view module,std::string_view imported,std::string_view symbol,
        typename Hook<Sig>::Function detour,std::string_view label,HookOptions options={},std::uint32_t ordinal=0) const noexcept {
        auto spec=Spec(ANOMALY_HOOK_V2_IAT,detour,label,options); spec.module_name=StringView(module);
        spec.secondary_name=StringView(imported); spec.symbol_or_pattern=StringView(symbol); spec.ordinal_or_index=ordinal;
        return Hook<Sig>(service_,spec);
    }
    template<class Sig> AnomalyStatusV1 FromImport(Hook<Sig>& hook,std::string_view module,std::string_view imported,std::string_view symbol,
        typename Hook<Sig>::Function detour,std::string_view label,HookOptions options={},std::uint32_t ordinal=0) const noexcept {
        auto spec=Spec(ANOMALY_HOOK_V2_IAT,detour,label,options); spec.module_name=StringView(module);
        spec.secondary_name=StringView(imported); spec.symbol_or_pattern=StringView(symbol); spec.ordinal_or_index=ordinal;
        return hook.Reset(service_,spec);
    }
    template<class Sig> Hook<Sig> FromFunctionPointer(void* slot,typename Hook<Sig>::Function detour,
        std::string_view label,HookOptions options={}) const noexcept {
        auto spec=Spec(ANOMALY_HOOK_V2_VTABLE_SLOT,detour,label,options); spec.target=reinterpret_cast<std::uintptr_t>(slot);
        return Hook<Sig>(service_,spec);
    }
    template<class Sig> AnomalyStatusV1 FromFunctionPointer(Hook<Sig>& hook,void* slot,typename Hook<Sig>::Function detour,
        std::string_view label,HookOptions options={}) const noexcept {
        auto spec=Spec(ANOMALY_HOOK_V2_VTABLE_SLOT,detour,label,options); spec.target=reinterpret_cast<std::uintptr_t>(slot);
        return hook.Reset(service_,spec);
    }
    template<class Sig> Hook<Sig> FromObjectVTable(void* object,std::uint32_t index,std::uint32_t count,
        typename Hook<Sig>::Function detour,std::string_view label,HookOptions options={}) const noexcept {
        auto spec=Spec(ANOMALY_HOOK_V2_OBJECT_VTABLE,detour,label,options); spec.target=reinterpret_cast<std::uintptr_t>(object);
        spec.ordinal_or_index=index; spec.vtable_method_count=count; return Hook<Sig>(service_,spec);
    }
    template<class Sig> AnomalyStatusV1 FromObjectVTable(Hook<Sig>& hook,void* object,std::uint32_t index,std::uint32_t count,
        typename Hook<Sig>::Function detour,std::string_view label,HookOptions options={}) const noexcept {
        auto spec=Spec(ANOMALY_HOOK_V2_OBJECT_VTABLE,detour,label,options); spec.target=reinterpret_cast<std::uintptr_t>(object);
        spec.ordinal_or_index=index; spec.vtable_method_count=count; return hook.Reset(service_,spec);
    }
    template<class Sig> Hook<Sig> FromSignature(std::string_view module,std::string_view section,std::string_view pattern,
        typename Hook<Sig>::Function detour,std::string_view label,HookOptions options={}) const noexcept {
        auto spec=Spec(ANOMALY_HOOK_V2_SIGNATURE,detour,label,options); spec.module_name=StringView(module);
        spec.secondary_name=StringView(section); spec.symbol_or_pattern=StringView(pattern); return Hook<Sig>(service_,spec);
    }
    template<class Sig> AnomalyStatusV1 FromSignature(Hook<Sig>& hook,std::string_view module,std::string_view section,std::string_view pattern,
        typename Hook<Sig>::Function detour,std::string_view label,HookOptions options={}) const noexcept {
        auto spec=Spec(ANOMALY_HOOK_V2_SIGNATURE,detour,label,options); spec.module_name=StringView(module);
        spec.secondary_name=StringView(section); spec.symbol_or_pattern=StringView(pattern); return hook.Reset(service_,spec);
    }
private:
    template<class Function> static AnomalyHookSpecV2 Spec(std::uint32_t kind,Function detour,
        std::string_view label,HookOptions options) noexcept {
        return {sizeof(AnomalyHookSpecV2),kind,options.flags,options.priority,0,reinterpret_cast<void*>(detour),StringView(label)};
    }
    const AnomalyHookServiceV2* service_{};
};

#if 0
template<class Signature> class UnityMethodHook;
template<class Ret,class... Args>
class UnityMethodHook<Ret(Args...)> final : public detail::HookStorage<AnomalyUnityMethodHookServiceV2> {
public:
    using Function = Ret(ANOMALY_CALL *)(Args...);
    UnityMethodHook() = default;
    UnityMethodHook(const AnomalyUnityMethodHookServiceV2* service,const AnomalyUnityMethodHookSpecV2& spec) noexcept { Reset(service,spec); }
    UnityMethodHook(const AnomalyHostApiV1* host,const AnomalyUnityMethodHookSpecV2& spec) noexcept { Reset(host,spec); }
    AnomalyStatusV1 Reset(const AnomalyHostApiV1* host,const AnomalyUnityMethodHookSpecV2& spec) noexcept {
        return Reset(Host(host).Query<AnomalyUnityMethodHookServiceV2>(ANOMALY_UNITY_METHOD_HOOK_SERVICE_V2_ID,2).get(),spec);
    }
    AnomalyStatusV1 Reset(const AnomalyUnityMethodHookServiceV2* service,const AnomalyUnityMethodHookSpecV2& spec) noexcept {
        if (!Prepare(service)) return status_;
        if (!service->refresh || !service->with_runtime) return status_=detail::HookUnavailable();
        AnomalyUnityMethodHookInfoV2 info{sizeof(info)};
        auto disabled=spec; disabled.flags &= ~ANOMALY_HOOK_FLAG_V2_START_ENABLED;
        status_=service_->create_v2(service_->user,&disabled,&info);
        if (!Succeeded(status_)) return status_;
        flags_=info.flags;
        Adopt(info.original,info.resolved_target,info.handle,false);
        return spec.flags & ANOMALY_HOOK_FLAG_V2_START_ENABLED ? Enable() : status_;
    }
    bool IsEnabled() const noexcept { return IsCreated() && enabled_.load(std::memory_order_acquire); }
    bool MatchesMethod(const AnomalyMethodInfoV1* actual) const noexcept {
        return !(flags_ & ANOMALY_UNITY_METHOD_HOOK_V1_INTERPRETED) || reinterpret_cast<std::uintptr_t>(actual)==Address();
    }
    AnomalyStatusV1 Refresh() noexcept {
        return status_=IsCreated() ? service_->refresh(service_->user,Handle()) : detail::HookUnavailable();
    }
    AnomalyStatusV1 WithRuntime(const CallbackGuard& guard,AnomalyIl2CppCallbackV2 callback,void* user) const noexcept {
        return guard && service_ ? service_->with_runtime(service_->user,guard.Handle(),callback,user) : detail::HookUnavailable();
    }
    Function Original() const noexcept { return reinterpret_cast<Function>(original_.load(std::memory_order_acquire)); }
    Function OriginalDisposeSafe() const noexcept { return Original(); }
private:
    std::uint32_t flags_{};
};
#endif
} // namespace anomaly::sdk
