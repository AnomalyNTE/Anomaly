#pragma once
#include <anomaly/sdk/localization.hpp>
#include <string>

namespace anomaly::plugins::outfit {
inline std::string PartLabel(const anomaly::sdk::Localizer& localizer, std::string name) {
    auto lower=name;
    for (auto& c:lower) if (c>='A' && c<='Z') c=static_cast<char>(c-'A'+'a');
    if (lower.find("chestbow")!=std::string::npos) return localizer.Text("parts.bow","Chest bow");
    if (lower.find("ribbon")!=std::string::npos) return localizer.Text("parts.ribbon","Ribbon");
    if (lower.find("_hat")!=std::string::npos) return localizer.Text("parts.hat","Hat");
    if (lower.find("_hair")!=std::string::npos) return localizer.Text("parts.hair","Hair");
    if (lower.find("glasses")!=std::string::npos) return localizer.Text("parts.glasses","Glasses");
    if (lower.ends_with("_skin")) name.resize(name.size()-5);
    return name;
}
} // namespace anomaly::plugins::outfit
