#pragma once
#include <abc/platform_ui_model.hpp>
#include "anomaly/plugin_catalog.hpp"
#include "anomaly/plugin_dependency_resolver.hpp"
#include "anomaly/plugin_enablement.hpp"
#include "anomaly/repository_coordinator.hpp"
#include "plugin_manager.hpp"
#include "anomaly/symbol_resolver.hpp"

namespace anomaly {
using abc::AvailableServiceVersion;
using abc::AffectedPlugin;
using abc::AffectedSetPreflight;
using abc::BuildPlatformUiSnapshot;
using abc::ClassifyPluginState;
using abc::CountFilteredPlugins;
using abc::FilterAndSortPlugins;
using abc::FilteredPluginIds;
using abc::FinalizeOperation;
using abc::InstalledPluginView;
using abc::IsMutationIntent;
using abc::MakeSubmittedOperation;
using abc::MatchesPluginFilter;
using abc::MatchesPluginSearch;
using abc::OperationResult;
using abc::PlatformDiagnosticsSummary;
using abc::PlatformRuntimeSummary;
using abc::PlatformUiAffectedSetPreflight;
using abc::PlatformUiDiagnosticsTab;
using abc::PlatformUiIntent;
using abc::PlatformUiIntentKind;
using abc::PlatformUiIntentSubmission;
using abc::PlatformUiIntentValidation;
using abc::PlatformUiModel;
using abc::PlatformUiOperationResult;
using abc::PlatformUiOperationResultCode;
using abc::PlatformUiOperationState;
using abc::PlatformUiPluginFilter;
using abc::PlatformUiPluginFilterCounts;
using abc::PlatformUiPluginMutation;
using abc::PlatformUiPluginSort;
using abc::PlatformUiPluginState;
using abc::PlatformUiPluginTab;
using abc::PlatformUiPreflightDecision;
using abc::PlatformUiResultCode;
using abc::PlatformUiRoute;
using abc::PlatformUiSnapshot;
using abc::PlatformUiState;
using abc::PluginDescriptionMap;
using abc::PluginDisplayNameMap;
using abc::PluginFilter;
using abc::PluginOperationOutcome;
using abc::PluginOperationReason;
using abc::PluginOperationResult;
using abc::PluginSort;
using abc::PluginTab;
using abc::PluginUiState;
using abc::PreflightPluginMutation;
using abc::ReconcilePluginSelection;
using abc::ReconcileUiStateSelection;
using abc::RepositoryPluginInstallState;
using abc::ResolvePlatformUiMutation;
using abc::ResolveRepositoryPluginInstallState;
using abc::ToString;
using abc::ValidatePlatformUiIntent;

using NteCompatibilityLevel = abc::CompatibilityLevel;
using NteFeatureSnapshot = abc::EngineFeatureSnapshot;
using NteCompatibilitySnapshot = abc::EngineCompatibilitySnapshot;
[[nodiscard]] NteCompatibilitySnapshot BuildNteCompatibilitySnapshot(
    std::optional<BuildFingerprint> fingerprint,
    std::optional<BuildProfile> profile,
    std::optional<ProfileResolutionSnapshot> resolution,
    std::vector<AvailableServiceVersion> services = {});
}  // namespace anomaly
