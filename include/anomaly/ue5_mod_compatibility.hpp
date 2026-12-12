#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace anomaly {
class MemoryFileSet;
struct Ue5CookedPropertyMigration;
enum class Ue5ModCompatibilityPolicy { Hot, WorldReload };

// Worker-side cooked data inspection. These callbacks use the running engine's
// registered codecs and keys; neither keys nor game addresses are stored on disk.
struct Ue5ContainerCodecs {
    std::function<bool(const std::array<std::uint8_t, 16>&, std::array<std::uint8_t, 32>&)> key;
    std::function<bool(std::string_view, std::span<const std::uint8_t>, std::span<std::uint8_t>)> decompress;
    // Select by the cooked class's native base before reading native metadata on Worker.
    // Return null for unaffected bases; never used by engine callbacks.
    std::function<std::shared_ptr<const Ue5CookedPropertyMigration>(std::string_view)> property_migration;
    // Worker: canonical package names from a legacy pak directory index.
    // All legacy mod packages are seeds; IoStore referencers still come from their store.
    std::function<std::vector<std::string>(const std::filesystem::path&)> legacy_packages;
};

struct Ue5ModCompatibilityPlan {
    // Empty for a compatible container. Otherwise this is a generated container
    // containing converted defaults or the current game's incompatible dependency closure.
    std::filesystem::path overlay;
    std::vector<std::string> retained_packages;
    std::vector<std::string> converted_packages;
    std::shared_ptr<const MemoryFileSet> memory_files;
    bool checked_peers{};
};

class Ue5ModCompatibility final {
public:
    Ue5ModCompatibility();
    ~Ue5ModCompatibility();
    Ue5ModCompatibility(const Ue5ModCompatibility&) = delete;
    Ue5ModCompatibility& operator=(const Ue5ModCompatibility&) = delete;

    // Official containers must be in engine resolution order, highest first.
    // Inspection never loads a UObject from the candidate. Unsafe or unreadable
    // dependency closures fail before either container becomes visible to UE.
    // Codecs and the immutable property contract belong to this engine session.
    // WorldReload preserves mod definitions and only performs verified native-default
    // migrations; the caller must retire old packages at the world teardown boundary.
    Ue5ModCompatibilityPlan Prepare(const std::filesystem::path& candidate,
        const std::vector<std::filesystem::path>& official_containers,
        const std::filesystem::path& output_directory, const Ue5ContainerCodecs& codecs,
        Ue5ModCompatibilityPolicy policy = Ue5ModCompatibilityPolicy::Hot,
        const std::vector<std::filesystem::path>& peers = {});

    // Worker: preserve package identities before a hot release. The unloaded file
    // may be removed or replaced before travel, while its UObjects remain resident.
    void RememberForWorldReload(const std::filesystem::path& file, const Ue5ContainerCodecs& codecs);

    // Worker: names the complete package-store referencer closure that must leave
    // the old world before exposing original mod schemas. Does not convert scripts.
    std::vector<std::string> PackagesForWorldReload(const std::vector<std::filesystem::path>& candidates,
        const std::vector<std::filesystem::path>& official_containers, const Ue5ContainerCodecs& codecs);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace anomaly
