#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace anomaly::plugins::face {

// The first eight controls keep their original positions in saved layouts.
enum Channel : unsigned {
    Blink, SmileEyes, Brows, Smile, Open, Pucker, Left, Right,
    Up, Down, Raised, Pressed, Angry, Sad, Frown, Blush, VowelU, VowelO, WideEyes, WideLips, Count
};
using Values = std::array<float, Count>;

// Fixed looks from EK::Face::look, expressed as percentages. The NTE rig
// approximates iris contraction with wide eyes and lip narrowing with pucker.
struct Look {
    float lids{}, lower{}, brows{}, furrow{}, gaze{}, iris{}, flush{};
    float open{}, round{}, corner{}, width{}, jaw{};

    constexpr Values Resolve(std::uint32_t supported) const {
        Values result{};
        const auto has = [supported](Channel channel) { return (supported & (1u << channel)) != 0; };
        const auto put = [&](Channel channel, float weight) {
            if (has(channel)) result[channel] = weight;
        };
        const float smileEyes = has(SmileEyes) ? lower * 0.8f : 0.f;
        const float closure = (std::max)(100.f, lids + smileEyes);
        put(Blink, lids * 100 / closure);
        put(SmileEyes, smileEyes * 100 / closure);
        put(gaze < 0 ? Down : Up, gaze < 0 ? -gaze : gaze);
        put(WideEyes, iris);
        put(Blush, flush);
        put(furrow < 0 ? Sad : Angry, furrow < 0 ? -furrow : furrow);
        if (brows < 0) put(Pressed, -brows);
        else put(has(Raised) ? Raised : Brows, brows);

        // The stage adapter blends the U and O vowels as the jaw opens.
        const float gap = open + 0.3f * jaw;
        const float t = std::clamp((gap - 43) / 45, 0.f, 1.f);
        const float mix = t * t * (3 - 2 * t);
        const bool vowels = has(VowelU) && has(VowelO);
        put(Open, vowels ? gap * (1 - round / 100) : gap);
        if (vowels) {
            put(VowelU, round * (1 - mix) * (std::min)(1.f, gap / 43));
            put(VowelO, round * mix * (std::min)(1.f, gap / 94));
        }
        const float secondary = 1 - (result[Open] + result[VowelU] + result[VowelO]) / 200;
        put(corner < 0 ? Frown : Smile, (corner < 0 ? -corner : corner) * secondary);
        put(WideLips, (std::max)(0.f, width) * secondary);
        put(Pucker, (std::max)(vowels ? 0.f : round, -width * secondary));
        return result;
    }
};

struct Preset {
    const char *key;
    const char *label;
    Look look;
};

inline constexpr std::array presets{
    Preset{"look.natural", "Natural", {}},
    Preset{"look.smile", "Soft smile", {.lids=8, .lower=23, .flush=13, .corner=48, .width=12}},
    Preset{"look.laugh", "Laugh", {.lids=94, .lower=22, .flush=24, .open=21, .corner=54}},
    Preset{"look.surprised", "Surprised", {.brows=64, .iris=34, .open=57, .round=84, .width=-16, .jaw=12}},
    Preset{"look.shy", "Shy", {.lids=28, .furrow=-32, .gaze=-38, .flush=57, .corner=23}},
    Preset{"look.serious", "Serious", {.lids=13, .lower=21, .brows=-14, .furrow=67, .corner=-37}},
    Preset{"look.relaxed", "Relaxed", {.lids=50, .lower=11, .furrow=-18, .gaze=22, .flush=26, .open=25, .round=32}},
    Preset{"look.closed", "Eyes closed", {.lids=100, .lower=12, .brows=-4, .open=5}}
};

} // namespace anomaly::plugins::face
