#pragma once
#include <abc/ui_resource_registry.hpp>
#include "anomaly/plugin_scope.hpp"

namespace anomaly {
using abc::PluginScope;
using abc::UiFontRequest;
using abc::UiFontSnapshot;
using abc::UiGlyphRange;
using abc::UiResourceHandle;
using abc::UiResourceKind;
using abc::UiResourceSnapshot;
using abc::UiResourceStagingReservation;
using abc::UiResourceState;
using abc::UiTextureFormat;
using abc::UiTextureRequest;
using abc::UiTextureSnapshot;
using abc::UiWindowConstraints;
using abc::UiWindowGroupState;
using abc::UiWindowPersistentState;
using abc::UiWindowRequest;
using abc::UiWindowSnapshot;
using abc::kDefaultUiResourceStagingByteBudget;
using abc::UiResourceRegistry;
using abc::UiResourceRegistryOptions;
}  // namespace anomaly
