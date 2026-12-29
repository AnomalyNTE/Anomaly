#pragma once

#include <abc/platform_host.hpp>
#include "anomaly/platform_host_page_provider.hpp"
#include "anomaly/structured_logger.hpp"
#include "anomaly/pattern_service.hpp"
#include "anomaly/hook_manager.hpp"
#include "anomaly/i18n.hpp"
#include "anomaly/platform_settings.hpp"
#include "anomaly/repository_coordinator.hpp"
#include "anomaly/service_graph.hpp"
#include "plugin_manager.hpp"
#include "config.hpp"

namespace ue5mem {

enum class PlatformUiPerformanceStage : std::uint8_t {
    SubmissionLockWait,
    OperationLockWait,
    WindowState,
    RefreshCatalog,
    RuntimePlugins,
    BuildSnapshot,
    RepositorySnapshot,
    ServiceGraphSnapshot,
    AdapterServicesSnapshot,
    NteCompatibilitySnapshot,
    ModelPublish,
    SettingsRefresh,
    RefreshTotal,
    FrameSetup,
    ManagementShell,
    Popups,
    WindowPersist,
    Count,
};

// Engine inputs and the legacy performance enum stay at the product boundary.
struct PlatformDiagnostics : abc::PlatformDiagnostics {
    std::function<anomaly::NteCompatibilitySnapshot()> nte_compatibility;
    std::function<void(PlatformUiPerformanceStage,
        std::chrono::steady_clock::duration)> performance_probe;
};

using PlatformWindowAppearance = abc::PlatformWindowAppearance;

[[nodiscard]] abc::PlatformDiagnostics ConvertProductPlatformDiagnostics(
    PlatformDiagnostics diagnostics, const std::shared_ptr<PluginManager>& plugin_owner);

inline void RunPlatform(
    const std::filesystem::path& root,
    const AnalyzerConfig& config,
    std::stop_token stop_token = {},
    anomaly::CoreMemoryServices memory_services = {},
    std::shared_ptr<anomaly::Ue5NteAdapter> adapter = {},
    PlatformDiagnostics diagnostics = {},
    std::shared_ptr<PluginManager> plugins = {},
    PlatformWindowAppearance appearance = {}) {
    auto common = ConvertProductPlatformDiagnostics(std::move(diagnostics), plugins);
    if (!common.game_tick_source)
        common.game_tick_source = anomaly::CreateProductGameTickSource(std::move(adapter));
    const abc::PlatformHostConfig host_config{config.platform_visible,
        config.platform_toggle_key, config.platform_hide_all_key,
        config.platform_attach_to_process_window};
    abc::RunPlatform(root, host_config, stop_token, std::move(memory_services),
        std::move(common), std::move(plugins), std::move(appearance));
}

// Implemented by the product renderer; its call boundary remains unchanged.
void RunEmbeddedPlatform(
    const std::filesystem::path& root,
    const AnalyzerConfig& config,
    std::stop_token stop_token = {},
    anomaly::CoreMemoryServices memory_services = {},
    std::shared_ptr<anomaly::Ue5NteAdapter> adapter = {},
    PlatformDiagnostics diagnostics = {},
    std::shared_ptr<PluginManager> plugins = {},
    std::shared_ptr<anomaly::HookManager> hooks = {});

[[nodiscard]] inline bool InitializePlatformUi(
    PluginManager& plugins, PlatformDiagnostics diagnostics,
    std::shared_ptr<PluginManager> plugin_owner) {
    auto common = ConvertProductPlatformDiagnostics(std::move(diagnostics), plugin_owner);
    return abc::InitializePlatformUi(plugins, std::move(common), std::move(plugin_owner));
}

using abc::RevealPlatformUi;
using abc::ApplyHostUiManagementExpansionRequest;
using abc::PreparePlatformUiResources;
using abc::DrawPlatformUi;
using abc::PlatformUiCapturingHotkey;
using abc::SyncPlatformPluginWindowRects;
using abc::FlushPlatformUiActions;
using abc::ShutdownPlatformUi;
using abc::QuarantinePlatformUi;
using abc::PlatformUiQuarantined;
using abc::StandaloneHostQuarantined;
[[nodiscard]] bool PlatformHostQuarantined(const PluginManager* owner = nullptr) noexcept;

}  // namespace ue5mem
