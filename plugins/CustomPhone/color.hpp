// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "model.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <vector>

namespace phone {
inline std::uint8_t DarkenSrgb(std::uint8_t value,float brightness) noexcept {
    const double srgb=double(value)/255.0;
    const double linear=srgb<=0.04045?srgb/12.92:std::pow((srgb+0.055)/1.055,2.4);
    const double scaled=linear*std::clamp(double(brightness),0.0,1.0);
    const double encoded=scaled<=0.0031308?12.92*scaled:1.055*std::pow(scaled,1.0/2.4)-0.055;
    return static_cast<std::uint8_t>(std::clamp(std::lround(encoded*255.0),0L,255L));
}

inline std::vector<Color> BrightnessColors(const std::vector<Color>& source,std::size_t count,float brightness) {
    std::vector<Color> result(count);
    for(std::size_t i=0;i<count;++i) {
        const Color input=i<source.size()?source[i]:Color{};
        result[i]={DarkenSrgb(input.b,brightness),DarkenSrgb(input.g,brightness),DarkenSrgb(input.r,brightness),input.a};
    }
    return result;
}
}
