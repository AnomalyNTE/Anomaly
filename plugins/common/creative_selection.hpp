#pragma once
#include <anomaly/sdk/cpp.hpp>

namespace anomaly::plugins::selection {
// Empty request reads the selection. A JSON edit names a field and selection revision.
// The UTF-8 JSON response contains a state and an optional array of
// named nodes containing [field, type, value] rows. No live handles cross IPC.
inline constexpr auto Endpoint = sdk::StringView("anomaly.creative-mode.selection");
inline constexpr AnomalyIpcSchemaHashV1 Request{{0x43,0x4d,0x01,0x0a}};
inline constexpr AnomalyIpcSchemaHashV1 Response{{0x43,0x4d,0x02,0x0a}};
// node selects a component by class/name, page selects a slice of the component list,
// path follows ObjectProperty/struct/array hops, tab selects properties or methods,
// objectToken inspects a server-pinned UObject independent of CreativeMode selection.
inline constexpr unsigned PageSize = 64;
inline constexpr unsigned PropsPageSize = 400;
inline constexpr unsigned MethodsPageSize = 200;
inline constexpr unsigned SearchPageSize = 100;
inline constexpr unsigned ArrayPageSize = 64;
inline constexpr unsigned MaxPinnedObjects = 64;
inline constexpr unsigned MaxRefDepth = 16;
inline constexpr unsigned MaxEditBytes = 4096;
inline constexpr unsigned MaxBytes = 256 * 1024;
}
