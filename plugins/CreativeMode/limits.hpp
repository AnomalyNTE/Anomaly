#pragma once
#include <cstddef>
#include <cstdint>
#include <limits>

namespace creative_mode {
// Runtime capacity, request budgets and storage constraints are independent.
// Changing scene capacity does not change the blueprint's 32-bit wire fields.
struct Limits {
    static constexpr std::uint32_t DefaultSceneItems = 100000;
    static constexpr std::uint32_t MaximumSceneItems = std::numeric_limits<std::uint32_t>::max();
    static constexpr std::uint32_t GroupId = std::numeric_limits<std::uint32_t>::max();
    static constexpr std::size_t HierarchyDepth = 1024;
    static constexpr std::size_t SpawnBatch = 1024;
    static constexpr std::size_t ScenePage = 16;
    static constexpr std::size_t SourceLightingCacheEntries = 1024;
    // Uncompressed scene payload. Dense terrain and large instance sets share
    // this budget; each individual storage request remains capped at 4 MiB.
    static constexpr std::size_t LayoutBytes = 128*1024*1024;
    static constexpr std::size_t ConfigBytes = 1024*1024;
    static constexpr std::size_t StorageEntryBytes = 4*1024*1024;
    static constexpr std::size_t StorageChunkBytes = StorageEntryBytes*3/4;
};
inline constexpr auto MaximumGroups = Limits::GroupId;
}
