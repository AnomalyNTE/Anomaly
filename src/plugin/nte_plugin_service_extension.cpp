#include "anomaly/nte_plugin_service_extension.hpp"
#include "anomaly/sdk/services/camera_control.h"
#include <abc/scoped_platform_services.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace anomaly {
struct NteEscMenuButtonRegistry final {
    struct Registration final {
        std::shared_ptr<abc::PluginScope> scope;
        abc::PluginExtensionOwner owner;
        std::uint64_t token{};
        std::uint64_t ledger_token{};
        std::uint64_t sequence{};
        std::string id;
        std::string label;
        std::uint32_t icon_format{};
        std::vector<std::uint8_t> icon_bytes;
        AnomalyNteEscMenuButtonCallbackV1 callback{};
        void* callback_user{};
        std::atomic_bool active{true};
    };

    std::mutex mutex;
    std::unordered_map<std::uint64_t, std::shared_ptr<Registration>> registrations;
    std::uint64_t next_handle_id{1};
    std::uint64_t next_sequence{1};
    std::function<void()> host_action;
};

namespace {

constexpr std::size_t kMaximumNteEscMenuButtonIconBytes = 1024U * 1024U;
constexpr std::array<std::uint8_t, 8> kPngSignature{
    0x89U, 0x50U, 0x4eU, 0x47U, 0x0dU, 0x0aU, 0x1aU, 0x0aU};

AnomalyStatusV1 StatusV1(std::uint32_t code, const char* message = nullptr) noexcept {
    return {code, 0, {message, message == nullptr ? 0 : std::strlen(message)}};
}

std::uint32_t ANOMALY_CALL ExpandAnomalyFromNteEscMenu(void*, AnomalyGenerationHandleV1) noexcept {
    return ANOMALY_NTE_ESC_MENU_BUTTON_RESULT_V1_EXPAND_ANOMALY;
}

struct GenerationContext final {
    NtePluginServiceExtension* extension{};
    abc::PluginExtensionOwner owner;
    std::shared_ptr<void> ue5;
    AnomalyCameraControlServiceV1 camera{};
    AnomalyNteEscMenuButtonServiceV1 menu{};
};

template<class Callback>
AnomalyStatusV1 InvokeService(void* user, Callback&& callback) noexcept {
    auto* context = static_cast<GenerationContext*>(user);
    try {
        if (context == nullptr || context->extension == nullptr || context->owner.scope == nullptr ||
            !context->owner.is_valid || !context->owner.is_valid())
            return StatusV1(ANOMALY_STATUS_V1_INVALID_ARGUMENT, "plugin service context is invalid");
        auto lease = context->owner.acquire_callback ? context->owner.acquire_callback() : abc::PluginScope::CallbackLease{};
        if (!lease) return StatusV1(ANOMALY_STATUS_V1_UNAVAILABLE, "plugin scope is stopping");
        return callback(*context);
    } catch (...) { return StatusV1(ANOMALY_STATUS_V1_FAILED, "scoped platform service failed"); }
}

AnomalyStatusV1 ANOMALY_CALL RequestCameraControlV1(void* user, std::uint32_t priority) noexcept {
    return InvokeService(user, [&](GenerationContext& context) {
        const auto& owner = context.owner;
        if (!owner.platform || !abc::ScopedPlatformServices::IsCurrentGameCallback(*owner.scope)) {
            return StatusV1(ANOMALY_STATUS_V1_UNAVAILABLE, "camera control requires a Game callback");
        }
        return owner.platform->RequestCameraControl(*owner.scope, priority);
    });
}

AnomalyStatusV1 ANOMALY_CALL RegisterNteEscMenuButtonV1(
    void* user, const AnomalyNteEscMenuButtonSpecV1* spec,
    AnomalyNteEscMenuButtonCallbackV1 callback, void* callback_user,
    AnomalyGenerationHandleV1* handle) noexcept {
    return InvokeService(user, [&](GenerationContext& context) {
        return context.extension->RegisterNteEscMenuButton(
            context.owner.scope, spec, callback, callback_user, handle, &context.owner);
    });
}

AnomalyStatusV1 ANOMALY_CALL UnregisterNteEscMenuButtonV1(
    void* user, AnomalyGenerationHandleV1 handle) noexcept {
    return InvokeService(user, [&](GenerationContext& context) {
        return context.extension->UnregisterNteEscMenuButton(context.owner.scope, handle);
    });
}

}  // namespace

NtePluginServiceExtension::NtePluginServiceExtension(std::shared_ptr<abc::ResourceLedger> ledger)
    : lifecycle_ledger_(ledger ? std::move(ledger) : std::make_shared<abc::ResourceLedger>()),
      nte_esc_menu_buttons_(std::make_shared<NteEscMenuButtonRegistry>()) {}

NtePluginServiceExtension::~NtePluginServiceExtension() {
    if (host_nte_esc_menu_scope_ != nullptr) {
        static_cast<void>(host_nte_esc_menu_scope_->BeginStop(std::chrono::seconds(1)));
        static_cast<void>(host_nte_esc_menu_scope_->RevokeAll());
        host_nte_esc_menu_button_ = {};
        host_nte_esc_menu_scope_.reset();
    }
}

std::shared_ptr<void> NtePluginServiceExtension::CreatePluginContext(const abc::PluginExtensionOwner& owner) {
    auto context = std::make_shared<GenerationContext>();
    context->extension = this;
    context->owner = owner;
    context->ue5 = Ue5PluginServiceExtension::CreatePluginContext(owner);
    context->camera = {sizeof(AnomalyCameraControlServiceV1), ANOMALY_CAMERA_CONTROL_SERVICE_V1_VERSION,
        context.get(), RequestCameraControlV1};
    context->menu = {sizeof(AnomalyNteEscMenuButtonServiceV1), ANOMALY_NTE_ESC_MENU_BUTTON_SERVICE_V1_VERSION,
        context.get(), RegisterNteEscMenuButtonV1, UnregisterNteEscMenuButtonV1};
    return context;
}

abc::abi::StatusV1 NtePluginServiceExtension::QueryService(
    void* user, std::string_view suffix, std::uint32_t minimum_version, const void** table) noexcept {
    if (table == nullptr) return StatusV1(ANOMALY_STATUS_V1_INVALID_ARGUMENT);
    *table = nullptr;
    auto* context = static_cast<GenerationContext*>(user);
    try {
        if (context == nullptr || !context->owner.is_valid || !context->owner.is_valid())
            return StatusV1(ANOMALY_STATUS_V1_INVALID_ARGUMENT);
        if (suffix == "camera-control") {
            if (minimum_version > context->camera.service_version)
                return StatusV1(ANOMALY_STATUS_V1_UNAVAILABLE);
            *table = &context->camera;
            return StatusV1(ANOMALY_STATUS_V1_OK);
        }
        if (suffix == "nte.esc-menu-button") {
            if (minimum_version > context->menu.service_version)
                return StatusV1(ANOMALY_STATUS_V1_UNAVAILABLE);
            *table = &context->menu;
            return StatusV1(ANOMALY_STATUS_V1_OK);
        }
        return Ue5PluginServiceExtension::QueryService(context->ue5.get(), suffix, minimum_version, table);
    } catch (...) { return StatusV1(ANOMALY_STATUS_V1_FAILED, "product service query failed"); }
}

std::vector<abc::PluginExtensionServiceView> NtePluginServiceExtension::Services() const {
    auto services = Ue5PluginServiceExtension::Services();
    services.push_back({ANOMALY_CAMERA_CONTROL_SERVICE_V1_ID,
        ANOMALY_CAMERA_CONTROL_SERVICE_V1_VERSION, true, true});
    services.push_back({ANOMALY_NTE_ESC_MENU_BUTTON_SERVICE_V1_ID,
        ANOMALY_NTE_ESC_MENU_BUTTON_SERVICE_V1_VERSION, true, true});
    return services;
}

void NtePluginServiceExtension::SetNteEscMenuHostAction(std::function<void()> action) noexcept {
    try {
        std::scoped_lock lock(nte_esc_menu_buttons_->mutex);
        // The previous callback can own a button. Destroy it after releasing
        // the registry lock so its cleanup can unregister that button.
        nte_esc_menu_buttons_->host_action.swap(action);
    } catch (...) {
    }
}

bool NtePluginServiceExtension::InstallDefaultNteEscMenuButton(
    const std::span<const std::uint8_t> png_bytes) noexcept {
    if (host_nte_esc_menu_scope_ != nullptr || png_bytes.empty() ||
        png_bytes.size() > kMaximumNteEscMenuButtonIconBytes ||
        png_bytes.size() < kPngSignature.size() ||
        !std::ranges::equal(kPngSignature, png_bytes.first(kPngSignature.size()))) {
        return false;
    }
    try {
        auto scope = std::make_shared<abc::PluginScope>(
            lifecycle_ledger_, "anomaly.host.nte-esc-menu", 1);
        const AnomalyNteEscMenuButtonSpecV1 spec{
            sizeof(spec), ANOMALY_NTE_ESC_MENU_BUTTON_V1_NONE,
            {"anomaly.management", std::string_view("anomaly.management").size()},
            {"Anomaly", std::string_view("Anomaly").size()},
            ANOMALY_NTE_ESC_MENU_BUTTON_ICON_V1_PNG, 0,
            {png_bytes.data(), png_bytes.size()}};
        AnomalyGenerationHandleV1 handle{};
        const AnomalyStatusV1 status = RegisterNteEscMenuButton(
            scope, &spec, ExpandAnomalyFromNteEscMenu, nullptr, &handle);
        if (status.code != ANOMALY_STATUS_V1_OK) {
            static_cast<void>(scope->BeginStop(std::chrono::milliseconds::zero()));
            static_cast<void>(scope->RevokeAll());
            return false;
        }
        host_nte_esc_menu_scope_ = std::move(scope);
        host_nte_esc_menu_button_ = handle;
        return true;
    } catch (...) {
        return false;
    }
}

AnomalyStatusV1 NtePluginServiceExtension::RegisterNteEscMenuButton(
    const std::shared_ptr<abc::PluginScope>& scope,
    const AnomalyNteEscMenuButtonSpecV1* spec,
    const AnomalyNteEscMenuButtonCallbackV1 callback, void* callback_user,
    AnomalyGenerationHandleV1* handle, const abc::PluginExtensionOwner* owner) noexcept {
    if (handle != nullptr) *handle = {};
    if (scope == nullptr || spec == nullptr || spec->struct_size < sizeof(*spec) ||
        spec->flags != ANOMALY_NTE_ESC_MENU_BUTTON_V1_NONE || callback == nullptr ||
        handle == nullptr || spec->id.data == nullptr || spec->id.size == 0 ||
        spec->id.size > 128 || spec->label.data == nullptr || spec->label.size == 0 ||
        spec->label.size > 256 || spec->reserved != 0 ||
        (spec->icon_format != ANOMALY_NTE_ESC_MENU_BUTTON_ICON_V1_NONE &&
            spec->icon_format != ANOMALY_NTE_ESC_MENU_BUTTON_ICON_V1_PNG) ||
        spec->icon_bytes.size > kMaximumNteEscMenuButtonIconBytes ||
        (spec->icon_format == ANOMALY_NTE_ESC_MENU_BUTTON_ICON_V1_NONE &&
            spec->icon_bytes.size != 0) ||
        (spec->icon_format == ANOMALY_NTE_ESC_MENU_BUTTON_ICON_V1_PNG &&
            (spec->icon_bytes.data == nullptr ||
                spec->icon_bytes.size < kPngSignature.size() ||
                !std::equal(
                    kPngSignature.begin(), kPngSignature.end(), spec->icon_bytes.data)))) {
        return StatusV1(ANOMALY_STATUS_V1_INVALID_ARGUMENT);
    }
    const std::string_view id(spec->id.data, spec->id.size);
    const std::string_view label(spec->label.data, spec->label.size);
    if (id.find('\0') != std::string_view::npos || label.find('\0') != std::string_view::npos) {
        return StatusV1(ANOMALY_STATUS_V1_INVALID_ARGUMENT);
    }
    try {
        auto registration = std::make_shared<NteEscMenuButtonRegistry::Registration>();
        registration->scope = scope;
        if (owner != nullptr) registration->owner = *owner;
        registration->id = std::string(id);
        registration->label = std::string(label);
        registration->icon_format = spec->icon_format;
        if (spec->icon_bytes.size != 0) {
            registration->icon_bytes.assign(
                spec->icon_bytes.data, spec->icon_bytes.data + spec->icon_bytes.size);
        }
        registration->callback = callback;
        registration->callback_user = callback_user;
        std::scoped_lock lock(nte_esc_menu_buttons_->mutex);
        const bool duplicate = std::ranges::any_of(
            nte_esc_menu_buttons_->registrations, [&](const auto& entry) {
                return entry.second != nullptr &&
                    entry.second->active.load(std::memory_order_acquire) &&
                    entry.second->scope->Owner() == scope->Owner() &&
                    entry.second->id == id;
            });
        if (duplicate) {
            return StatusV1(
                ANOMALY_STATUS_V1_CONFLICT,
                "NTE ESC menu button id is already registered");
        }
        registration->token = nte_esc_menu_buttons_->next_handle_id++;
        registration->sequence = nte_esc_menu_buttons_->next_sequence++;
        const std::weak_ptr<NteEscMenuButtonRegistry> weak_registry = nte_esc_menu_buttons_;
        const std::weak_ptr<NteEscMenuButtonRegistry::Registration> weak_registration =
            registration;
        registration->ledger_token = scope->Register(
            abc::PluginResourceKind::MenuItem,
            "nte-esc-menu-button:" + registration->id,
            [weak_registry, weak_registration] {
                const auto registration = weak_registration.lock();
                if (registration == nullptr) return;
                registration->active.store(false, std::memory_order_release);
                const auto registry = weak_registry.lock();
                if (registry == nullptr) return;
                std::scoped_lock registration_lock(registry->mutex);
                registry->registrations.erase(registration->token);
            });
        if (registration->ledger_token == 0) {
            return StatusV1(ANOMALY_STATUS_V1_UNAVAILABLE, "plugin scope is stopping");
        }
        nte_esc_menu_buttons_->registrations.emplace(registration->token, registration);
        *handle = {registration->token, scope->Generation()};
        return StatusV1(ANOMALY_STATUS_V1_OK);
    } catch (...) {
        return StatusV1(
            ANOMALY_STATUS_V1_FAILED,
            "NTE ESC menu button registration failed");
    }
}

AnomalyStatusV1 NtePluginServiceExtension::UnregisterNteEscMenuButton(
    const std::shared_ptr<abc::PluginScope>& scope,
    const AnomalyGenerationHandleV1 handle) noexcept try {
    if (scope == nullptr || handle.id == 0 || handle.generation != scope->Generation()) {
        return StatusV1(
            ANOMALY_STATUS_V1_NOT_FOUND,
            "NTE ESC menu button handle is stale");
    }
    std::shared_ptr<NteEscMenuButtonRegistry::Registration> registration;
    {
        std::scoped_lock lock(nte_esc_menu_buttons_->mutex);
        const auto found = nte_esc_menu_buttons_->registrations.find(handle.id);
        if (found != nte_esc_menu_buttons_->registrations.end()) registration = found->second;
    }
    if (registration == nullptr || registration->scope != scope) {
        return StatusV1(
            ANOMALY_STATUS_V1_NOT_FOUND,
            "NTE ESC menu button handle is stale");
    }
    return scope->Release(registration->ledger_token)
        ? StatusV1(ANOMALY_STATUS_V1_OK)
        : StatusV1(
              ANOMALY_STATUS_V1_NOT_FOUND,
              "NTE ESC menu button handle is stale");
} catch (...) { return StatusV1(ANOMALY_STATUS_V1_FAILED, "NTE ESC menu button operation failed"); }

std::vector<anomaly::NteEscMenuButtonSnapshot> NtePluginServiceExtension::NteEscMenuButtons() const {
    struct Entry final {
        anomaly::NteEscMenuButtonSnapshot snapshot;
        std::uint64_t sequence{};
    };
    std::vector<Entry> entries;
    {
        std::scoped_lock lock(nte_esc_menu_buttons_->mutex);
        entries.reserve(nte_esc_menu_buttons_->registrations.size());
        for (const auto& [token, registration] : nte_esc_menu_buttons_->registrations) {
            if (registration == nullptr ||
                !registration->active.load(std::memory_order_acquire)) {
                continue;
            }
            entries.push_back({{{token, registration->scope->Generation()},
                registration->id, registration->label, registration->icon_format,
                registration->icon_bytes}, registration->sequence});
        }
    }
    std::ranges::sort(entries, {}, &Entry::sequence);
    std::vector<anomaly::NteEscMenuButtonSnapshot> result;
    result.reserve(entries.size());
    for (auto& entry : entries) result.push_back(std::move(entry.snapshot));
    return result;
}

AnomalyStatusV1 NtePluginServiceExtension::InvokeNteEscMenuButton(
    const AnomalyGenerationHandleV1 handle) noexcept try {
    std::shared_ptr<NteEscMenuButtonRegistry::Registration> registration;
    {
        std::scoped_lock lock(nte_esc_menu_buttons_->mutex);
        const auto found = nte_esc_menu_buttons_->registrations.find(handle.id);
        if (found != nte_esc_menu_buttons_->registrations.end()) registration = found->second;
    }
    if (registration == nullptr ||
        handle.generation != registration->scope->Generation() ||
        !registration->active.load(std::memory_order_acquire)) {
        return StatusV1(
            ANOMALY_STATUS_V1_NOT_FOUND,
            "NTE ESC menu button handle is stale");
    }
    auto lease = registration->scope->AcquireCallback(handle.generation);
    if (!lease) {
        return StatusV1(
            ANOMALY_STATUS_V1_UNAVAILABLE,
            "NTE ESC menu button owner is stopping");
    }
    std::uint32_t result{};
    try {
        const auto invoke = [&] {
            result = registration->callback(registration->callback_user, handle);
        };
        if (registration->owner.invoke_callback) {
            const auto domain = registration->owner.thread_domain
                ? registration->owner.thread_domain() : abc::LogThreadDomain::Unknown;
            registration->owner.invoke_callback(domain, false, invoke);
        } else {
            invoke();
        }
    } catch (...) {
        return StatusV1(
            ANOMALY_STATUS_V1_FAILED,
            "NTE ESC menu button callback raised an exception");
    }
    if (result == ANOMALY_NTE_ESC_MENU_BUTTON_RESULT_V1_NONE) {
        return StatusV1(ANOMALY_STATUS_V1_OK);
    }
    if (result != ANOMALY_NTE_ESC_MENU_BUTTON_RESULT_V1_EXPAND_ANOMALY) {
        return StatusV1(
            ANOMALY_STATUS_V1_INVALID_ARGUMENT,
            "NTE ESC menu button returned an unknown result");
    }
    std::function<void()> host_action;
    {
        std::scoped_lock lock(nte_esc_menu_buttons_->mutex);
        host_action = nte_esc_menu_buttons_->host_action;
    }
    if (!host_action) {
        return StatusV1(
            ANOMALY_STATUS_V1_UNAVAILABLE,
            "Anomaly management UI is not ready");
    }
    try {
        host_action();
        return StatusV1(ANOMALY_STATUS_V1_OK);
    } catch (...) {
        return StatusV1(
            ANOMALY_STATUS_V1_FAILED,
            "Anomaly management UI action failed");
    }
} catch (...) { return StatusV1(ANOMALY_STATUS_V1_FAILED, "NTE ESC menu button operation failed"); }


}  // namespace anomaly
