#include "anomaly/plugin_service_extension_policy.hpp"
#include <abc/ue5/plugin_capabilities.hpp>

namespace anomaly {
void RegisterProductPluginCapabilities(abc::PluginCapabilityPolicyBuilder& builder) {
    abc::ue5::RegisterUe5PluginCapabilities(builder);
    builder.AddCapability("nte-actor-snapshot");
    builder.AddCapability("nte-build");
    builder.AddCapability("nte-combat-read");
    builder.AddCapability("nte-account-read");
    builder.AddCapability("nte-entity-snapshot");
    builder.AddCapability("nte-esc-menu-button");
    builder.AddCapability("nte-player-hold");
    builder.AddCapability("nte-player-snapshot");
    builder.AddCapability("nte-player-teleport");
    builder.AddCapability("nte-map-landmarks");
    builder.AddCapability("nte-navigation");
    builder.AddCapability("nte-pickup");
    builder.AddCapability("nte-ui-buttons");
    builder.AddCapability("nte-skill-invocation");
    builder.AddCapability("nte-skills-read");
    builder.AddCapability("nte-session-snapshot");
    builder.AddCapability("nte-snapshot-metrics");
    builder.MapService("camera-control", "game-events");
    builder.MapService("nte.build", "nte-build");
    builder.MapService("nte.session", "nte-session-snapshot");
    builder.MapService("nte.metrics", "nte-snapshot-metrics");
    builder.MapService("nte.player", "nte-player-snapshot");
    builder.MapService("nte.player-teleport", "nte-player-teleport");
    builder.MapService("nte.player-hold", "nte-player-hold");
    builder.MapService("nte.map-landmarks", "nte-map-landmarks");
    builder.MapService("nte.navigation", "nte-navigation");
    builder.MapService("nte.pickup", "nte-pickup");
    builder.MapService("nte.ui-buttons", "nte-ui-buttons");
    builder.MapService("nte.entities", "nte-entity-snapshot");
    builder.MapService("nte.combat", "nte-combat-read");
    builder.MapService("nte.account", "nte-account-read");
    builder.MapService("nte.skills", "nte-skills-read");
    builder.MapService("nte.skill-invocation", "nte-skill-invocation");
    builder.MapService("nte.esc-menu-button", "nte-esc-menu-button");
    builder.MapService("nte.actors", "nte-actor-snapshot");
}

std::shared_ptr<const abc::PluginCapabilityPolicy> CreateProductPluginCapabilityPolicy() {
    abc::PluginCapabilityPolicyBuilder builder;
    RegisterProductPluginCapabilities(builder);
    return builder.Build();
}
} // namespace anomaly
