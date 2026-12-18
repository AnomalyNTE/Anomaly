#pragma once

#include "anomaly/plugin_manifest.hpp"
#include <abc/plugin_compatibility.hpp>

namespace anomaly {

using abc::AvailablePluginVersion;
using abc::AvailableServiceVersion;
using abc::PluginCompatibilityContext;
using abc::PluginCompatibilityIssueCode;
using abc::PluginCompatibilityIssue;
using abc::PluginCompatibilityResult;
using abc::EvaluatePluginCompatibility;

}  // namespace anomaly
