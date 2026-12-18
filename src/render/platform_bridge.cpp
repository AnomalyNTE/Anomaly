#include "platform_host.hpp"
#include <abc/render/embedded_host.hpp>
#include <abc/render/dx11/backend.hpp>
#include <abc/render/dx12/renderer.hpp>
#include <abc/render_config.hpp>
#include "anomaly/nte_esc_menu_bridge.hpp"
#include "anomaly/ue5_nte_adapter.hpp"
#if ABC_RENDER_ENABLE_FRAME_AUX
#include "anomaly/render_frame_aux_config.hpp"
#endif

namespace ue5mem {
void RunEmbeddedPlatform(const std::filesystem::path &root, const AnalyzerConfig &config,
                         std::stop_token stop_token, anomaly::CoreMemoryServices memory_services,
                         std::shared_ptr<anomaly::Ue5NteAdapter> adapter,
                         PlatformDiagnostics diagnostics, std::shared_ptr<PluginManager> plugins,
                         std::shared_ptr<anomaly::HookManager> hooks) {
    if (!plugins)
        return;
    auto common = ConvertProductPlatformDiagnostics(std::move(diagnostics), plugins);
    if (!common.game_tick_source)
        common.game_tick_source = anomaly::CreateProductGameTickSource(adapter);
    if (hooks)
        common.hook_manager = hooks;
    else
        hooks = common.hook_manager;
    if (!hooks) {
        hooks = std::make_shared<anomaly::HookManager>(anomaly::CreateMinHookBackend());
        common.hook_manager = hooks;
    }
    abc::render::EmbeddedHostExtension extension;
    if (adapter) {
        const auto logger = common.logger;
        auto bridge = std::make_shared<anomaly::NteEscMenuBridge>(
            memory_services, adapter->Resolution(),
            [weak = std::weak_ptr<PluginManager>(plugins)] {
                const auto current = weak.lock();
                return current ? current->NteEscMenuButtons()
                               : std::vector<anomaly::NteEscMenuButtonSnapshot>{};
            },
            [weak = std::weak_ptr<PluginManager>(plugins)](AnomalyGenerationHandleV1 handle) {
                if (const auto current = weak.lock())
                    static_cast<void>(current->InvokeNteEscMenuButton(handle));
            },
            [logger](std::uint32_t level, std::string message) {
                if (!logger)
                    return;
                anomaly::LogLevel mapped = anomaly::LogLevel::Info;
                if (level >= ANOMALY_CORE_LOG_LEVEL_V1_ERROR)
                    mapped = anomaly::LogLevel::Error;
                else if (level >= ANOMALY_CORE_LOG_LEVEL_V1_WARNING)
                    mapped = anomaly::LogLevel::Warning;
                else if (level == ANOMALY_CORE_LOG_LEVEL_V1_TRACE)
                    mapped = anomaly::LogLevel::Trace;
                anomaly::LogDetails details;
                details.thread_domain = anomaly::LogThreadDomain::Game;
                details.event_id = "nte.esc-menu-bridge";
                static_cast<void>(
                    logger->Log(mapped, "nte.esc-menu", std::move(message), std::move(details)));
            },
            hooks);
        extension.prepare = [bridge] { static_cast<void>(bridge->Start()); };
        extension.game_tick = [bridge](double delta) {
            if (bridge->Started())
                bridge->Update(delta);
        };
        extension.stop = [bridge](std::chrono::milliseconds timeout) {
            return bridge->Stop(timeout);
        };
    }
    abc::render::dx12::RendererOptions options;
    options.render_on_submission = true;
#if ABC_RENDER_ENABLE_FRAME_AUX
    options.preserve_queue_on_plain_resize = false;
    options.auxiliary =
        abc::render::dx12::frame_aux::CreateChannel(anomaly::CreateProductFrameAuxOptions());
    options.auxiliary_key = [adapter] {
        return adapter ? adapter->AccountKey() : std::optional<std::string>{};
    };
#endif
    const abc::PlatformHostConfig host_config{config.platform_visible, config.platform_toggle_key,
                                              config.platform_hide_all_key,
                                              config.platform_attach_to_process_window};
    auto backend = abc::render::CreateAutomaticEmbeddedRenderer(
        abc::render::dx11::CreateDx11EmbeddedRenderer(),
        abc::render::dx12::CreateRenderer(std::move(options)));
    abc::render::RunEmbeddedPlatform(root, host_config, stop_token, std::move(common),
                                     std::move(plugins), std::move(backend), std::move(extension));
}
bool PlatformHostQuarantined(const PluginManager *owner) noexcept {
    return abc::render::PlatformHostQuarantined(owner);
}
} // namespace ue5mem
