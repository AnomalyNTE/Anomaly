#pragma once

#include "anomaly/plugin_manifest.hpp"
#include <abc/plugin_capability_policy.hpp>
#include <utility>

namespace anomaly {

using abc::PluginCapabilityAuditCode;
using abc::PluginCapabilityAudit;
using abc::PluginServiceAuthorization;
using abc::PluginCapabilityPolicy;
using abc::PluginCapabilityPolicyBuilder;
using abc::PluginCapabilityGrant;

[[nodiscard]] std::shared_ptr<const abc::PluginCapabilityPolicy> CreateProductPluginCapabilityPolicy();
using abc::ResolvePluginCapabilityGrant;
[[nodiscard]] inline PluginCapabilityGrant ResolvePluginCapabilityGrant(const PluginManifest* manifest) {
    return abc::ResolvePluginCapabilityGrant(manifest, CreateProductPluginCapabilityPolicy());
}

}  // namespace anomaly
