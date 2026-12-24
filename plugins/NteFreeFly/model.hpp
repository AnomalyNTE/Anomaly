#pragma once
#include "flight_hotkey.hpp"
#include "motion.hpp"
namespace character_flight {
struct Settings {
    int speed{DefaultSpeed};
    Binding toggle{VK_F7,0};
    bool noclip{true},pitch{true};
    bool operator==(const Settings&) const = default;
};
inline bool Valid(const Settings& value) {
    return value.speed>=MinSpeed && value.speed<=MaxSpeed && (!value.toggle.key || Bindable(value.toggle.key)) &&
        !(value.toggle.modifiers&~Modifiers);
}
enum class Status {Off,Starting,Flying,Restoring,ChangingCharacter,NoPlayer,Driving,SceneChanged,CameraMissing,Incompatible,Failed,Blocked,NotFocused,InputCaptured,InputUnavailable};
} // namespace character_flight
