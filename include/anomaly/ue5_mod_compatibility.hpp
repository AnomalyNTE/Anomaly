#pragma once

#include "anomaly/ue5_cooked_properties.hpp"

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
// ValidatedStartup is reserved for a previously inspected selection of the
// same game and mod files, before the first Game dispatch.
enum class Ue5ModCompatibilityPolicy { Hot, WorldReload, ValidatedStartup };

// Worker-side cooked data inspection. These callbacks use the running engine's
// registered codecs and keys; neither keys nor game addresses are stored on disk.
struct Ue5ContainerCodecs {
    std::function<bool(const std::array<std::uint8_t, 16>&, std::array<std::uint8_t, 32>&)> key;
    std::function<bool(std::string_view, std::span<const std::uint8_t>, std::span<std::uint8_t>)> decompress;
    // Select by the cooked class's native base before reading native metadata on Worker.
    // Return null for unrelated native bases. Throw if a required schema is unavailable.
    std::function<std::shared_ptr<const Ue5CookedSchemas>(std::string_view)> native_schemas;
    // Worker: canonical package names from a legacy pak directory index.
    // All legacy mod packages are seeds; IoStore referencers still come from their store.
    std::function<std::vector<std::string>(const std::filesystem::path&)> legacy_packages;
};

struct Ue5ModInspection {
    bool requires_world_reload{};
    bool checked_peers{};
    // Hot selection only: package-store edges keep consumers with a staged provider.
    std::vector<std::uint64_t> packages;
    std::vector<std::uint64_t> imports;
    // Other selected containers supplying non-game Blueprint ancestors.
    std::vector<std::filesystem::path> parent_sources;
};

class Ue5ModCompatibility final {
public:
    Ue5ModCompatibility();
    ~Ue5ModCompatibility();
    Ue5ModCompatibility(const Ue5ModCompatibility&) = delete;
    Ue5ModCompatibility& operator=(const Ue5ModCompatibility&) = delete;

    // Official containers must be in engine resolution order, highest first.
    // Hot and WorldReload validate native defaults. Hot also checks whether
    // changing live declarations must wait for the old world to be retired.
    Ue5ModInspection Inspect(const std::filesystem::path& candidate,
        const std::vector<std::filesystem::path>& official_containers, const Ue5ContainerCodecs& codecs,
        Ue5ModCompatibilityPolicy policy = Ue5ModCompatibilityPolicy::Hot,
        const std::vector<std::filesystem::path>& peers = {});

    // Worker: preserve package identities before a hot release. The unloaded file
    // may be removed or replaced before travel, while its UObjects remain resident.
    void RememberForWorldReload(const std::filesystem::path& file, const Ue5ContainerCodecs& codecs);

    // Worker: names the complete package-store referencer closure that must leave
    // the old world before exposing the new selection.
    std::vector<std::string> PackagesForWorldReload(const std::vector<std::filesystem::path>& candidates,
        const std::vector<std::filesystem::path>& official_containers, const Ue5ContainerCodecs& codecs);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace anomaly
