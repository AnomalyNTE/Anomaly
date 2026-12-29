#pragma once
#include "anomaly/pak_mod_policy.hpp"
namespace anomaly {
using abc::ue5::PakModCompatibilityMode;
using abc::ue5::PakModNormalizedPath;
using abc::ue5::ValidatePakModLocation;
using abc::ue5::ReadPakModSettings;
using abc::ue5::ReadGamePakModSettings;
using abc::ue5::NormalizePakModKey;
using abc::ue5::ValidatePakModStates;
using abc::ue5::PakModForceLoad;
using abc::ue5::PakModSelectionName;
using abc::ue5::PakModSelectionApplied;
using abc::ue5::PakModInheritedSelection;
using abc::ue5::PakModEnabled;
using abc::ue5::PakModSelections;
using abc::ue5::SetPakModEnabled;
inline auto ResolvePakModDirectory(const nlohmann::json& settings,const std::filesystem::path& path){return abc::ue5::ResolvePakModDirectory(settings,path,ProductPakModPolicy().settings);}
inline auto PakModLibraryKey(const nlohmann::json& settings){return abc::ue5::PakModLibraryKey(settings,ProductPakModPolicy().settings);}
inline auto ReadPakModStates(const nlohmann::json& settings){return abc::ue5::ReadPakModStates(settings,ProductPakModPolicy().settings);}
inline nlohmann::json& EditPakModStates(nlohmann::json& settings){return abc::ue5::EditPakModStates(settings,ProductPakModPolicy().settings);}
}
