#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>

namespace camera_director {
// The capture target uses gamma 2.2. Average the four supersampled pixels in
// linear light so fine bright edges retain their energy. One instance per clip
// lives on the encoder thread; no image processing runs in Game or Present.
class VideoDownsample2x {
public:
    VideoDownsample2x():gamma_(65536) {
        for(std::size_t i=0;i<linear_.size();++i)
            linear_[i]=static_cast<std::uint32_t>(std::lround(std::pow(i/255.0,2.2)*65535));
        for(std::size_t i=0;i<gamma_.size();++i)
            gamma_[i]=static_cast<std::uint8_t>(std::lround(std::pow(i/65535.0,1/2.2)*255));
    }
    std::span<const std::uint8_t> Process(std::span<const std::uint8_t> input,std::uint32_t width,std::uint32_t height) {
        const auto stride=static_cast<std::size_t>(width)*2*4;
        if(input.size()!=stride*height*2) throw std::runtime_error("Invalid supersampled video frame size");
        output_.resize(static_cast<std::size_t>(width)*height*4);
        for(std::size_t y=0;y<height;++y) for(std::size_t x=0;x<width;++x) {
            const auto* a=input.data()+y*2*stride+x*8;
            const auto* b=a+stride;
            auto* out=output_.data()+(y*width+x)*4;
            for(std::size_t channel=0;channel<3;++channel) {
                const auto average=(linear_[a[channel]]+linear_[a[channel+4]]+linear_[b[channel]]+linear_[b[channel+4]]+2)/4;
                out[channel]=gamma_[average];
            }
            out[3]=255;
        }
        return output_;
    }
private:
    std::array<std::uint32_t,256> linear_{};
    std::vector<std::uint8_t> gamma_,output_;
};
}
