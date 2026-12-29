#pragma once

#include <abc/plugin_capability_policy.hpp>

namespace anomaly {

void RegisterProductPluginCapabilities(abc::PluginCapabilityPolicyBuilder& builder);
[[nodiscard]] std::shared_ptr<const abc::PluginCapabilityPolicy>
CreateProductPluginCapabilityPolicy();

}  // namespace anomaly
