#pragma once

#include "anomaly/semver.hpp"
#include <abc/plugin_manifest.hpp>

namespace anomaly {

using abc::PluginLoadPhase;
using abc::PluginAudience;
using abc::PluginApiCompatibility;
using abc::PluginDependencyManifest;
using abc::PluginServiceRequirement;
using abc::PluginManifest;
using abc::PluginManifestErrorCode;
using abc::PluginManifestDiagnostic;
using abc::PluginManifestParseResult;
using abc::kPluginManifestSchemaVersion;
using abc::kLatestPluginManifestSchemaVersion;
using abc::kMaximumPluginManifestBytes;
using abc::kMaximumPluginManifestNesting;
using abc::kMaximumPluginManifestNodes;
using abc::kMaximumPluginManifestDiagnostics;
using abc::kUnknownManifestOffset;
using abc::ParsePluginManifest;
using abc::PluginManifestSchemaJson;

}  // namespace anomaly
