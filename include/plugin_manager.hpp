#pragma once

#include <abc/plugin_manager.hpp>
#include <abc/plugin_module_loader.hpp>
#include "anomaly/sdk/anomaly_sdk.h"
#include "anomaly/nte_plugin_service_extension.hpp"
#include "anomaly/plugin_ui_bridge.hpp"
#include "anomaly/ipc_registry.hpp"
#include "anomaly/input_service.hpp"
#include "anomaly/ui_resource_registry.hpp"
#include "anomaly/ui_resource_render_backend.hpp"

#include <utility>

namespace ue5mem {

using anomaly::NteEscMenuButtonRegistry;
using abc::PluginCacheOwnerLease;
using abc::UiResourceWorkerGate;
using abc::PluginUsageObservation;
using abc::CallbackMetricsView;
using abc::PluginServiceVersionView;
using abc::PluginResourceCountsView;
using abc::PluginScopedCallbackMetricsView;
using abc::PluginPlatformDiagnosticsView;
using abc::PluginView;
using abc::PluginRuntimeDiagnosticsSnapshot;
using abc::PluginCallbackBudgets;
using abc::PluginMaintenanceTiming;
using abc::PluginCallbackEvidenceKind;
using abc::PluginCallbackEvidence;
using abc::PluginStopDiagnostic;
using abc::UiResourceWorkerDispatcher;

// Product composition is intentionally local: the shared host contains no engine policy.
class PluginManager : public abc::PluginManager {
    struct ProductOptions final {
        abc::PluginHostOptions host;
        std::shared_ptr<anomaly::NtePluginServiceExtension> extension;
    };

    static ProductOptions ProductHostOptions(abc::PluginHostOptions options) {
        std::shared_ptr<anomaly::NtePluginServiceExtension> extension;
        for (const auto& entry : options.extensions) {
            extension = std::dynamic_pointer_cast<anomaly::NtePluginServiceExtension>(entry);
            if (extension) break;
        }
        if (!extension) {
            extension = std::make_shared<anomaly::NtePluginServiceExtension>();
            options.extensions.push_back(extension);
        }
        if (!options.module_loader)
            options.module_loader = std::make_shared<abc::Win32LoadLibraryPluginModuleLoader>();
        return {std::move(options), std::move(extension)};
    }

    PluginManager(ProductOptions product,
        std::filesystem::path root,
        std::filesystem::path plugin_directory,
        abc::CoreMemoryServices memory_services,
        PluginCallbackBudgets callback_budgets,
        std::shared_ptr<abc::StructuredLogger> logger,
        abc::HotkeyDispatcher input_dispatcher,
        UiResourceWorkerDispatcher ui_resource_worker_dispatcher,
        abc::IpcPost ipc_post,
        std::unique_ptr<abc::HookBackend> hook_backend,
        std::shared_ptr<abc::HookManager> hooks,
        abc::PluginUiServicesFactory ui_services_factory)
        : abc::PluginManager(
            std::move(root), std::move(plugin_directory), std::move(memory_services),
            callback_budgets, std::move(logger), std::move(input_dispatcher),
            std::move(ui_resource_worker_dispatcher), std::move(ipc_post),
            std::move(hook_backend), std::move(hooks), std::move(product.host),
            ui_services_factory ? std::move(ui_services_factory) :
                abc::PluginUiServicesFactory{anomaly::CreatePluginUiServices}),
          extension_(std::move(product.extension)) {}

public:
    void Draw(void* imgui_context) { abc::PluginManager::Draw(imgui_context); }
    void SetUiService(const AnomalyUiServiceV1* service) { abc::PluginManager::SetUiService(service); }

    PluginManager(
        std::filesystem::path root,
        std::filesystem::path plugin_directory,
        abc::CoreMemoryServices memory_services = {},
        PluginCallbackBudgets callback_budgets = {},
        std::shared_ptr<abc::StructuredLogger> logger = {},
        abc::HotkeyDispatcher input_dispatcher = {},
        UiResourceWorkerDispatcher ui_resource_worker_dispatcher = {},
        abc::IpcPost ipc_post = {},
        std::unique_ptr<abc::HookBackend> hook_backend = {},
        std::shared_ptr<abc::HookManager> hooks = {},
        abc::PluginHostOptions options = {},
        abc::PluginUiServicesFactory ui_services_factory = {})
        : PluginManager(ProductHostOptions(std::move(options)),
            std::move(root), std::move(plugin_directory), std::move(memory_services),
            callback_budgets, std::move(logger), std::move(input_dispatcher),
            std::move(ui_resource_worker_dispatcher), std::move(ipc_post),
            std::move(hook_backend), std::move(hooks), std::move(ui_services_factory)) {}

    [[nodiscard]] const std::shared_ptr<anomaly::NtePluginServiceExtension>& ServiceExtension() const noexcept {
        return extension_;
    }

    void SetNteEscMenuHostAction(std::function<void()> action) noexcept {
        extension_->SetNteEscMenuHostAction(std::move(action));
    }
    [[nodiscard]] bool InstallDefaultNteEscMenuButton(std::span<const std::uint8_t> png_bytes) noexcept {
        return extension_->InstallDefaultNteEscMenuButton(png_bytes);
    }
    [[nodiscard]] AnomalyStatusV1 RegisterNteEscMenuButton(
        const std::shared_ptr<abc::PluginScope>& scope, const AnomalyNteEscMenuButtonSpecV1* spec,
        AnomalyNteEscMenuButtonCallbackV1 callback, void* callback_user,
        AnomalyGenerationHandleV1* handle) noexcept {
        return extension_->RegisterNteEscMenuButton(scope, spec, callback, callback_user, handle);
    }
    [[nodiscard]] AnomalyStatusV1 UnregisterNteEscMenuButton(
        const std::shared_ptr<abc::PluginScope>& scope, AnomalyGenerationHandleV1 handle) noexcept {
        return extension_->UnregisterNteEscMenuButton(scope, handle);
    }
    [[nodiscard]] AnomalyStatusV1 InvokeNteEscMenuButton(AnomalyGenerationHandleV1 handle) noexcept {
        return extension_->InvokeNteEscMenuButton(handle);
    }
    [[nodiscard]] std::vector<anomaly::NteEscMenuButtonSnapshot> NteEscMenuButtons() const {
        return extension_->NteEscMenuButtons();
    }

private:
    std::shared_ptr<anomaly::NtePluginServiceExtension> extension_;
};

}  // namespace ue5mem
