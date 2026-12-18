#include "platform_host.hpp"
#include "anomaly/embedded_artwork.hpp"
#include "anomaly/platform_host_page_provider.hpp"
#include "anomaly/adapter_service_registry.hpp"
#include "anomaly/ue5_nte_adapter.hpp"
#include "anomaly/platform_notice.hpp"
#include <abc/platform_notice.hpp>
#include "anomaly/nte_plugin_service_extension.hpp"
#include "anomaly/host_ui_service.hpp"

#include <abc/ue5/platform_host_page_provider.hpp>
#include <array>
#include <utility>

namespace anomaly {
namespace {
constexpr std::array<std::string_view, 7> kRequiredFeatures{"ue5.framework", "ue5.world", "ue5.names", "ue5.objects", "nte.session", "nte.player", "nte.entities"};
}

NteCompatibilitySnapshot BuildNteCompatibilitySnapshot(
    std::optional<BuildFingerprint> fingerprint, std::optional<BuildProfile> profile,
    std::optional<ProfileResolutionSnapshot> resolution,
    std::vector<AvailableServiceVersion> services) {
    return abc::ue5::BuildCompatibilitySnapshot(std::move(fingerprint), std::move(profile),
        std::move(resolution), std::move(services), kRequiredFeatures);
}

std::shared_ptr<abc::IPlatformHostPageProvider> CreateProductPlatformHostPageProvider(
    std::function<NteCompatibilitySnapshot()> compatibility, std::weak_ptr<NtePluginServiceExtension> menu_extension) {
    abc::ue5::CompatibilityPageOptions options;
    options.labels = {MessageId::ShellRouteNteCompatibility, MessageId::DeveloperPanelNteProfile,
        {MessageId::CommonUnknown, MessageId::NteLevelCoreOnly,
            MessageId::NteLevelPartial, MessageId::NteLevelSupported}};
    for (const auto feature : kRequiredFeatures) options.required_features.emplace_back(feature);
    options.missing_provider_reason = "NTE compatibility provider is not published by this host";
    options.features_table_id = "PlatformNteFeatures";
    options.build_table_id = "PlatformNteBuild";
    options.columns_table_id = "PlatformDeveloperNteColumns";
    options.compatibility = std::move(compatibility);
    options.host_services_published = [menu_extension](abc::PluginManager&) {
        if (const auto extension = menu_extension.lock())
            extension->SetNteEscMenuHostAction(RequestHostUiManagementExpansion);
    };
    options.host_services_revoked = [menu_extension](abc::PluginManager&) {
        if (const auto extension = menu_extension.lock()) extension->SetNteEscMenuHostAction({});
    };
    return abc::ue5::CreateUe5PlatformHostPageProvider(std::move(options));
}

abc::PlatformHostGameTickSource CreateProductGameTickSource(std::shared_ptr<Ue5NteAdapter> adapter) {
    if (!adapter) return {};
    return {[adapter](std::function<void(double)> callback) { adapter->SetTickCallback(std::move(callback)); },
        [adapter](std::chrono::milliseconds timeout) { return adapter->ClearTickCallback(timeout); }};
}

abc::NoticeSourceConfig CreateProductNoticeSource() {
    return {"https://raw.githubusercontent.com/AnomalyNTE/Anomaly/refs/heads/main/notices/", L"Anomaly/1.0", {}};
}

}  // namespace anomaly

namespace ue5mem {

abc::PlatformDiagnostics ConvertProductPlatformDiagnostics(
    PlatformDiagnostics diagnostics, const std::shared_ptr<PluginManager>& plugin_owner) {
    static_assert(static_cast<unsigned>(PlatformUiPerformanceStage::Count) ==
        static_cast<unsigned>(abc::PlatformUiPerformanceStage::Count));
    auto compatibility = std::move(diagnostics.nte_compatibility);
    auto performance_probe = std::move(diagnostics.performance_probe);
    abc::PlatformDiagnostics common = std::move(diagnostics);
    if (!common.page_provider)
        common.page_provider = anomaly::CreateProductPlatformHostPageProvider(
            std::move(compatibility),
            plugin_owner ? plugin_owner->ServiceExtension() : std::weak_ptr<anomaly::NtePluginServiceExtension>{});
    if (common.logo_bytes.empty()) common.logo_bytes = anomaly::artwork::kPlatformLogo;
    if (common.notice_source.remote_base_url.empty())
        common.notice_source = anomaly::CreateProductNoticeSource();
    common.features.notice_behavior = abc::PlatformHostNoticeBehavior::PersistentAcceptance;
    common.features.fill_standalone_client = false;
    common.features.plugin_window_occlusion = false;
    if (performance_probe) {
        common.performance_probe = [probe = std::move(performance_probe)](
            abc::PlatformUiPerformanceStage stage, std::chrono::steady_clock::duration elapsed) {
            probe(static_cast<PlatformUiPerformanceStage>(stage), elapsed);
        };
    }
    return common;
}

}  // namespace ue5mem
