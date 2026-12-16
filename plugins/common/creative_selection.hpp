#pragma once
#include <anomaly/sdk/cpp.hpp>

namespace anomaly::plugins::selection {
// Optional lightweight selection bridge between CreativeMode and ObjectInspector.
// Empty request reads the current CreativeMode selection state, controls, and
// actor/component GObjects indices (or a FastGeo selection snapshot). A JSON edit
// names a CreativeMode field (position/rotation/scale/slot/collision/hidden) and
// selection revision. ObjectInspector performs all UE5 reflection locally.
inline constexpr auto Endpoint = sdk::StringView("anomaly.creative-mode.selection");
inline constexpr AnomalyIpcSchemaHashV1 Request{{0x43,0x4d,0x01,0x0b}};
inline constexpr AnomalyIpcSchemaHashV1 Response{{0x43,0x4d,0x02,0x0b}};
inline constexpr unsigned PageSize = 64;
inline constexpr unsigned PropsPageSize = 400;
inline constexpr unsigned MethodsPageSize = 200;
inline constexpr unsigned SearchPageSize = 100;
inline constexpr unsigned ArrayPageSize = 64;
inline constexpr unsigned MaxPinnedObjects = 64;
inline constexpr unsigned MaxRefDepth = 16;
inline constexpr unsigned MaxEditBytes = 4096;
inline constexpr unsigned MaxBytes = 64 * 1024;
}
