#pragma once
#include <abc/ui_resource_decoder.hpp>

namespace anomaly {
using abc::UiImageDecodeLimits;
using abc::UiImageDecodeResult;
using abc::UiResourceAllocationAdmission;
using abc::UiResourceAllocationAdmissionCallback;
using abc::UiResourceDecodeError;
using abc::UiResourceReadResult;
using abc::UiRgba8Image;
using abc::kDefaultUiResourceDecodedByteLimit;
using abc::kDefaultUiResourceEncodedByteLimit;
using abc::kDefaultUiResourceImageDimensionLimit;
using abc::ReadUiResourceBytes;
using abc::ReadUiResourceBytesFromFileHandle;
using abc::DecodeUiImageRgba8;
}  // namespace anomaly
