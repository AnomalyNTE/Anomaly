// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <string>
#include <vector>

namespace phone {
inline constexpr std::size_t kPresetLimit=16;
inline constexpr std::size_t kPresetNameLimit=32;

struct Preset {
    std::string name,model;
    std::array<float,3> position{},rotation{};
    float scale{1},brightness{.42f};
    bool enabled{true},has_enabled{};
};

inline bool ValidPresetName(const std::string& name) noexcept {
    return !name.empty()&&name.size()<=kPresetNameLimit&&
        name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 _-")==std::string::npos;
}

inline bool SavePreset(std::vector<Preset>& presets,Preset value) {
    if(!ValidPresetName(value.name)||value.model.empty())return false;
    const auto existing=std::find_if(presets.begin(),presets.end(),[&](const auto& preset){return preset.name==value.name;});
    if(existing!=presets.end()){*existing=std::move(value);return true;}
    if(presets.size()>=kPresetLimit)return false;
    presets.push_back(std::move(value));return true;
}

inline bool DeletePreset(std::vector<Preset>& presets,const std::string& name) {
    const auto existing=std::find_if(presets.begin(),presets.end(),[&](const auto& preset){return preset.name==name;});
    if(existing==presets.end())return false;
    presets.erase(existing);return true;
}

inline bool EnabledForPreset(bool current,const Preset& preset) noexcept {
    return preset.has_enabled?preset.enabled:current;
}
}
