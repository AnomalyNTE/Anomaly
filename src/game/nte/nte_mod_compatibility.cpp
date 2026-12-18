#include "anomaly/nte_mod_compatibility.hpp"
#include "anomaly/ue5_assets.hpp"

#include <limits>
#include <stdexcept>

namespace anomaly {
Ue5CookedSchemas ReadNteVehicleSchemas(
    const BuildProfile& profile, const ProfileResolutionSnapshot& resolution,
    const SymbolMemory& memory, const Ue5ObjectLookup& lookup) {
    const auto value = [&](std::string_view key) -> std::uint32_t {
        const auto found = profile.layout.find(key);
        if (found == profile.layout.end() || found->second < 0 || found->second > (std::numeric_limits<std::uint32_t>::max)())
            throw std::runtime_error("vehicle cooked contract unavailable: " + std::string(key));
        return static_cast<std::uint32_t>(found->second);
    };
    const auto* names = resolution.FindSymbol("ue5.FNamePool");
    if (!names || !names->Available() || !lookup) throw std::runtime_error("vehicle schema lookup unavailable");
    const auto root = lookup(L"/Script/HTGame.HTWheeledVehicleDrivable");
    if (!root) throw std::runtime_error("native vehicle metadata is not ready");
    const Ue5AssetNamePool pool{names->address + value("names.blocksOffset"), value("names.blockBits"),
        value("names.entryStride"), value("names.headerLengthShift")};
    return SnapshotUe5CookedSchemas(profile, memory, root,
        [&](std::uint32_t id) { return ReadUe5AssetName(pool, memory, {id, 0}); });
}
} // namespace anomaly
