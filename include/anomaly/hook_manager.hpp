#pragma once

#include "anomaly/plugin_scope.hpp"
#include <abc/hook_manager.hpp>

namespace anomaly {

using abc::HookBackendError;
using abc::HookBackend;
using abc::InlineHookBackend;
using abc::CreateMinHookBackend;
using abc::HookTargetKind;
using abc::TargetKey;
using abc::PhysicalHookStrategy;
using abc::HookOptions;
using abc::HookCreateInfo;
using abc::HookAnchorInfo;
using abc::HookRecordView;
using abc::HookRemoveResult;
using abc::HookManager;

}  // namespace anomaly
