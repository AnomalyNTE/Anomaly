#pragma once

#include <abc/platform_host_page_provider.hpp>
#include "anomaly/platform_ui_model.hpp"

namespace anomaly {
class Ue5NteAdapter;
class NtePluginServiceExtension;

[[nodiscard]] std::shared_ptr<abc::IPlatformHostPageProvider> CreateProductPlatformHostPageProvider(
    std::function<NteCompatibilitySnapshot()> compatibility = {}, std::weak_ptr<NtePluginServiceExtension> menu_extension = {});
[[nodiscard]] abc::PlatformHostGameTickSource CreateProductGameTickSource(std::shared_ptr<Ue5NteAdapter> adapter);

}  // namespace anomaly
