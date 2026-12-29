#pragma once
#include "anomaly/pak_mod_policy.hpp"
namespace anomaly {
inline bool PakModLayoutFolder(std::string_view name){return abc::ue5::PakModLayoutFolder(name,ProductPakModPolicy().layout);}
inline bool PakModShippedFile(std::string_view name){return abc::ue5::PakModShippedFile(name,ProductPakModPolicy().layout);}
using abc::ue5::PakModFolderName;
class PakModLayout final:public abc::ue5::PakModLayout {
public: PakModLayout():abc::ue5::PakModLayout(ProductPakModPolicy().layout){}
};
}
