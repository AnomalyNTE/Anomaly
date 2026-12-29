#pragma once

#include <abc/scoped_platform_services.hpp>
#include "anomaly/pattern_service.hpp"
#include "anomaly/plugin_scope.hpp"
#include "anomaly/hook_manager.hpp"

namespace anomaly {
using abc::ScopedPluginServiceOwner;
using abc::ScopedPlatformResourceCounts;
using abc::ScopedPlatformDiagnosticsView;
using abc::ScopedPlatformRevokePhase;
using abc::ScopedGameStopCleanup;
using abc::ScopedPlatformServices;
}
