#pragma once

#include "anomaly/plugin_catalog.hpp"
#include <abc/plugin_shadow_store.hpp>

namespace anomaly {

using abc::PluginCacheReclaimResult;
using abc::PluginShadowGeneration;
using abc::PluginShadowResult;
using abc::PluginShadowStoreOptions;
using abc::PluginShadowStore;
using abc::CreatePluginCacheDirectory;
using abc::RemovePluginCacheTree;
using abc::ReclaimStalePluginCaches;

}  // namespace anomaly
