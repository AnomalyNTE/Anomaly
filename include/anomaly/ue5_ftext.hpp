#pragma once
#include <abc/ue5/ftext.hpp>
#include "anomaly/symbol_resolver.hpp"
#include "anomaly/ue5_engine_policy.hpp"
namespace anomaly {
using abc::ue5::kUe5FTextDisplayGetter;
using abc::ue5::kUe5FTextFeature;
using abc::ue5::kUe5FTextTableGetter;
using abc::ue5::kUe5FTextValidator;
using abc::ue5::kUe5StringTableRegistry;
inline void RegisterUe5FTextValidator(FeatureLayoutValidatorRegistry& validators) { abc::ue5::RegisterUe5FTextValidator(validators, CreateUe5EnginePolicy()); }
inline std::string ReadUe5FTextUtf8(const BuildProfile& profile, const ProfileResolutionSnapshot& resolution, const SymbolMemory& memory, const std::array<std::uint8_t,16>& text) noexcept { return abc::ue5::ReadUe5FTextUtf8(profile,resolution,memory,text,abc::ue5::Ue5FTextReadPolicy::LegacyName32); }
inline std::string ReadUe5FTextUtf8(const BuildProfile& profile, const ProfileResolutionSnapshot& resolution, const SymbolMemory& memory, std::uintptr_t address) noexcept { return abc::ue5::ReadUe5FTextUtf8(profile,resolution,memory,address,abc::ue5::Ue5FTextReadPolicy::LegacyName32); }
}
