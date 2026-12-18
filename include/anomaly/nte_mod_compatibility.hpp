#pragma once

#include "anomaly/ue5_cooked_properties.hpp"
#include "anomaly/ue5_object_lookup.hpp"

#include <string_view>

namespace anomaly {

inline constexpr std::string_view kNteVehicleCookedNativePath = "/Script/HTGame/HTWheeledVehicleDrivable";

// On Worker, resolve the native class on Game and snapshot its current declarations.
Ue5CookedSchemas ReadNteVehicleSchemas(
    const BuildProfile& profile, const ProfileResolutionSnapshot& resolution,
    const SymbolMemory& memory, const Ue5ObjectLookup& lookup);

} // namespace anomaly
