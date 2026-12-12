#pragma once

#include <memory>

namespace anomaly {
class UiResourceRenderBackend;
}

namespace ue5mem::embedded {

struct EmbeddedState;

// Both embedded backends share the same resource registry. Its result crosses into
// PluginManager only through the backend-neutral internal interface.
[[nodiscard]] std::shared_ptr<anomaly::UiResourceRenderBackend>
CreateEmbeddedUiResourceRenderBackend(EmbeddedState& state) noexcept;

}  // namespace ue5mem::embedded
