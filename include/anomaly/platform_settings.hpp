#pragma once
#include <abc/platform_settings.hpp>
#include "anomaly/i18n.hpp"
#include "anomaly/platform_ui_theme.hpp"

namespace anomaly {
using abc::PlatformInputCapturePolicy;
using abc::PlatformInputCapturePolicyName;
using abc::PlatformMinimumLogLevel;
using abc::PlatformMinimumLogLevelName;
using abc::PlatformSettingsApplyCode;
using abc::PlatformSettingsApplyRequest;
using abc::PlatformSettingsApplyResult;
using abc::PlatformSettingsSnapshot;
using abc::PlatformSettingsStore;
using abc::PlatformSettingsValidationError;
using abc::PlatformSettingsValues;
using abc::PlatformUpdateChannel;
using abc::PlatformUpdateChannelName;
using abc::ValidatePlatformSettings;
using abc::kPlatformInterfaceScaleDefaultPercent;
using abc::kPlatformInterfaceScaleMaximumPercent;
using abc::kPlatformInterfaceScaleMinimumPercent;
using abc::kPlatformInterfaceScaleStepPercent;
using abc::kPlatformNoticeVersion;
}  // namespace anomaly
