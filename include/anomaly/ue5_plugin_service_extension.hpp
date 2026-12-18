#pragma once
#include <abc/ue5/plugin_service_extension.hpp>
#include "anomaly/plugin_service_extension_policy.hpp"

namespace anomaly {
// The game-specific grants stay in the product composition boundary.
class Ue5PluginServiceExtension : public abc::ue5::Ue5PluginServiceExtension {
public:
    void RegisterCapabilities(abc::PluginCapabilityPolicyBuilder& builder) const override {
        RegisterProductPluginCapabilities(builder);
    }
};
} // namespace anomaly
