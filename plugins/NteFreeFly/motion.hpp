#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace character_flight {
using Vector = std::array<double,3>;
inline constexpr int MinSpeed=1,DefaultSpeed=12,MaxSpeed=1000;
enum Keys : unsigned { Forward=1,Back=2,Left=4,Right=8,Up=16,Down=32,Boost=64 };
inline bool Finite(const Vector& v) {return std::ranges::all_of(v,[](double n){return std::isfinite(n);});}
inline double Length(const Vector& v) {return std::hypot(v[0],v[1],v[2]);}
inline Vector FlightTarget(const Vector& observed,const Vector& anchor,const Vector& delta) {
    // Moving follows the engine's latest accepted position; hover alone holds
    // the previous anchor. Replaying an old moving anchor fights native settling.
    Vector target=Length(delta)>0 ? observed : anchor;
    for (size_t i=0;i<target.size();++i) target[i]+=delta[i];
    return target;
}
inline Vector Direction(unsigned keys,const Vector& rotation,bool pitch) {
    if ((keys & 15) && !Finite(rotation)) return {};
    const double yaw=rotation[1]*std::numbers::pi/180.0;
    const double angle=pitch ? rotation[0]*std::numbers::pi/180.0 : 0;
    const double forward=int(bool(keys&Forward))-int(bool(keys&Back));
    const double side=int(bool(keys&Right))-int(bool(keys&Left));
    Vector result{};
    if (keys&15) result={forward*std::cos(angle)*std::cos(yaw)-side*std::sin(yaw),
        forward*std::cos(angle)*std::sin(yaw)+side*std::cos(yaw),forward*std::sin(angle)};
    result[2]+=int(bool(keys&Up))-int(bool(keys&Down));
    const auto length=Length(result);
    if (!std::isfinite(length) || length<=0.0001) return {};
    for (auto& axis:result) axis/=length;
    return result;
}
inline Vector Step(unsigned keys,const Vector& rotation,bool pitch,int meters_per_second,double seconds) {
    if (!std::isfinite(seconds) || seconds<=0 || meters_per_second<MinSpeed || meters_per_second>MaxSpeed) return {};
    auto direction=Direction(keys,rotation,pitch);
    const double scale=meters_per_second*100.0*(keys&Boost ? 3.0 : 1.0)*(std::min)(seconds,0.1);
    for (auto& axis:direction) axis*=scale;
    return direction;
}
class SmoothMotion {
    Vector velocity_{};
public:
    static constexpr double ResponseSeconds=0.035;
    void Reset() {velocity_={};}
    Vector Advance(unsigned keys,const Vector& rotation,bool pitch,int speed,double seconds) {
        if (!std::isfinite(seconds) || seconds<=0 || speed<MinSpeed || speed>MaxSpeed) {Reset();return {};}
        const auto direction=Direction(keys,rotation,pitch);
        // Releasing movement stops immediately, including when a menu captures
        // input. Smooth only transitions between requested movement velocities.
        if (Length(direction)==0) {Reset();return {};}
        const double dt=(std::min)(seconds,0.1),blend=-std::expm1(-dt/ResponseSeconds);
        Vector delta{};
        for (size_t i=0;i<3;++i) {
            const double desired=direction[i]*speed*100.0*(keys&Boost ? 3.0 : 1.0);
            delta[i]=desired*dt+(velocity_[i]-desired)*ResponseSeconds*blend;
            velocity_[i]+=(desired-velocity_[i])*blend;
        }
        return delta;
    }
};
} // namespace character_flight
