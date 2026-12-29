#pragma once

#include "anomaly/plugin_manifest.hpp"
#include <abc/product_plugin_compatibility.hpp>

namespace anomaly {

using abc::AvailablePluginVersion;
using abc::AvailableServiceVersion;
struct PluginCompatibilityTag;
using PluginCompatibilityContext = abc::ProductPluginCompatibilityContext<PluginCompatibilityTag>;
using abc::PluginCompatibilityIssueCode;
using abc::PluginCompatibilityIssue;
using abc::PluginCompatibilityResult;
[[nodiscard]] inline PluginCompatibilityResult EvaluatePluginCompatibility(
    const PluginManifest& manifest, const PluginCompatibilityContext& context) {
    return abc::detail::EvaluateCompatibilityView(manifest, {context, context.load_policy});
}

}  // namespace anomaly
