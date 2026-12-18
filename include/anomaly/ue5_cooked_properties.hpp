#pragma once

#include "anomaly/symbol_resolver.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace anomaly {

struct Ue5CookedType {
    std::string kind;
    std::string structure;
    std::uint32_t enum_size{};
    std::vector<Ue5CookedType> inner;
    bool operator==(const Ue5CookedType&) const = default;
};

struct Ue5CookedProperty {
    std::string name;
    std::uint32_t array_index{};
    Ue5CookedType type;
    bool operator==(const Ue5CookedProperty&) const = default;
};

struct Ue5CookedStruct {
    bool native_serializer{};
    std::vector<Ue5CookedProperty> properties;
};
using Ue5CookedSchemas = std::map<std::string, Ue5CookedStruct, std::less<>>;

// Native reflected metadata is immutable after registration. The caller looks
// up the native root on Game; this copies its metadata on Worker without retaining
// any engine pointers. Every memory layout comes from the active Profile.
Ue5CookedSchemas SnapshotUe5CookedSchemas(const BuildProfile& profile,
    const SymbolMemory& memory, std::uintptr_t root,
    const std::function<std::string(std::uint32_t)>& resolve_name);

// Validate the original CDO stream and its null sparse-class-data reference
// against the current declarations. Never reinterpret or rewrite field indices.
bool ValidateUe5CookedDefault(std::span<const std::uint8_t> bytes,
    std::span<const Ue5CookedProperty> properties, const Ue5CookedSchemas& schemas,
    std::size_t name_count, std::size_t import_count, std::size_t export_count);

} // namespace anomaly
