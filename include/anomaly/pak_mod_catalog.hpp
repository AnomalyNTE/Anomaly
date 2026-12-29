#pragma once
#include "anomaly/pak_mod_policy.hpp"
#include "anomaly/pak_mod_settings.hpp"
namespace anomaly {
using abc::ue5::PakModGroupName;using abc::ue5::ParsePakModGroup;using abc::ue5::PakModCatalogEntry;using abc::ue5::PakModsConflict;
inline auto ReadModContainerIndex(const std::filesystem::path& file){return abc::ue5::ReadModContainerIndex(file,ProductPakModPolicy());}
inline auto ReadModContainerPackages(const std::filesystem::path& file){return abc::ue5::ReadModContainerPackages(file,ProductPakModPolicy());}
inline auto ReadPakModCatalog(const std::filesystem::path& dir,const nlohmann::json& settings){return abc::ue5::ReadPakModCatalog(dir,settings,ProductPakModPolicy());}
inline bool PakModNameRestricted(std::string_view name){return abc::ue5::PakModNameRestricted(name,ProductPakModPolicy());}
inline bool PakModFileRestricted(const std::filesystem::path& file){return abc::ue5::PakModFileRestricted(file,ProductPakModPolicy());}
inline void DisableRestrictedPakMods(const std::filesystem::path& dir){abc::ue5::DisableRestrictedPakMods(dir,ProductPakModPolicy());}
inline void SelectPakMod(nlohmann::json& settings,const std::vector<PakModCatalogEntry>& rows,std::string_view key,bool enabled){abc::ue5::SelectPakMod(settings,rows,key,enabled,ProductPakModPolicy());}
inline void UpdatePakModSettings(const std::vector<std::filesystem::path>& paths,const std::function<void(nlohmann::json&)>& update){abc::ue5::UpdatePakModSettings(paths,update,ProductPakModPolicy());}
class PakModCatalogCache final:public abc::ue5::PakModCatalogCache {
public: PakModCatalogCache():abc::ue5::PakModCatalogCache(ProductPakModPolicy()){}
};
}
