#pragma once

#include <array>
#include <string_view>

namespace abc_product {
inline constexpr std::array<std::string_view, 7> required_features{
    "ue5.framework", "ue5.world", "ue5.names", "ue5.objects",
    "nte.session", "nte.player", "nte.entities"};
}  // namespace abc_product
