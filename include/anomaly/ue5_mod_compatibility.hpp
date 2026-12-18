#pragma once
#include <abc/ue5/mod_compatibility.hpp>
#include "anomaly/memory_files.hpp"
namespace anomaly {
using abc::ue5::Ue5ContainerCodecs;
using abc::ue5::Ue5CookedPropertyMigration;
using abc::ue5::Ue5ModCompatibilityPlan;
using abc::ue5::Ue5ModCompatibilityPolicy;
class Ue5ModCompatibility final {
public:
    Ue5ModCompatibility() : implementation_({true,true}) {}
    Ue5ModCompatibilityPlan Prepare(const std::filesystem::path& candidate,
        const std::vector<std::filesystem::path>& official_containers,
        const std::filesystem::path& output_directory, const Ue5ContainerCodecs& codecs,
        Ue5ModCompatibilityPolicy policy = Ue5ModCompatibilityPolicy::Hot,
        const std::vector<std::filesystem::path>& peers = {}) {
        return implementation_.Prepare(candidate,official_containers,output_directory,codecs,policy,peers);
    }
    void RememberForWorldReload(const std::filesystem::path& file, const Ue5ContainerCodecs& codecs) {
        implementation_.RememberForWorldReload(file,codecs);
    }
    std::vector<std::string> PackagesForWorldReload(const std::vector<std::filesystem::path>& candidates,
        const std::vector<std::filesystem::path>& official_containers, const Ue5ContainerCodecs& codecs) {
        return implementation_.PackagesForWorldReload(candidates,official_containers,codecs);
    }
private:
    abc::ue5::Ue5ModCompatibility implementation_;
};
}
