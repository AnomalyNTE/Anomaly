#pragma once

#include "guidance.hpp"
// Share the existing Profile-backed, read-only UE reflection validator.
// All driving commands use normal game UFunctions on the local driver's car.
#include "plugins/VehicleFlight/engine.hpp"
#include "plugins/NteVehicle/local_world.hpp"

namespace auto_drive {

using Handle = AnomalyGenerationHandleV1;
using vehicle_flight::Bound;
using vehicle_flight::Engine;
using vehicle_flight::Ref;

inline bool Same(Handle a, Handle b) {
    return a.id == b.id && a.generation == b.generation;
}

struct Sample {
    Ref movement;
    Point position{}, rotation{};
    float speed_kmh{};
};

class Vehicle {
public:
    Engine engine;
    const AnomalyNtePlayerServiceV1* player{};
    const char* unavailable{};
    uint32_t outer{};
    bool local_world{};

    bool Observe(Sample& sample) {
        sample = {};
        local_world = false;
        if (!Bind()) return false;
        Handle pawn{}, controller{};
        if (player->get_object_handles(player->user, &pawn, &controller).code) return false;
        const Ref driver = engine.Resolve(controller);
        if (!engine.IsA(driver, "HTPlayerController") || !LocalWorld(engine.Resolve(pawn))) return false;
        local_world = true;
        const Ref car = Returned(driver, current_);
        if (!engine.IsA(car, "HTWheeledVehicleBase")) return false;
        const Ref movement = Returned(car, movement_);
        if (!engine.IsA(movement, "HTVehicleMovementComponent") ||
            !engine.IsA(movement, "ChaosVehicleMovementComponent")) return false;
        if (!Read(car, location_, sample.position) || !Read(car, rotation_, sample.rotation) ||
            !Read(movement, speed_, sample.speed_kmh)) return false;
        if (!std::isfinite(sample.speed_kmh) || !Finite(sample.position) || !Finite(sample.rotation)) return false;
        sample.movement = movement;
        return true;
    }

    bool Apply(Ref movement, Inputs input) {
        return engine.Call(movement, steer_, &input.steering, sizeof(float)) &&
               engine.Call(movement, throttle_, &input.throttle, sizeof(float)) &&
               engine.Call(movement, brake_, &input.brake, sizeof(float));
    }

    bool Clear(Handle movement) {
        const auto component = engine.Resolve(movement);
        return !component || engine.Call(component, clear_, nullptr, 0);
    }

private:
    struct LocalParams {
        uintptr_t context{};
        uint8_t result{};
    };
    static constexpr auto local_size = offsetof(LocalParams, result) + sizeof(uint8_t);

    // Match NteVehicle: require both the local hybrid-world flag and a
    // known solo racing mode. A room change need not change the world ID.
    bool LocalWorld(Ref pawn) {
        uintptr_t level{}, world{}, state{};
        uint8_t mode{};
        if (!pawn || !engine.Read(pawn.address + outer, level) || !level ||
            !engine.Read(level + outer, world) || !engine.IsA(engine.Reference(world), "World") ||
            !engine.Read(world + game_state_, state) || !engine.IsA(engine.Reference(state), "HTGameState") ||
            !engine.Read(state + racing_mode_, mode) || !nte_vehicle::IsLocalRacingMode(mode)) return false;
        LocalParams params{world};
        return engine.Call(utility_, local_, &params, local_size) && params.result == 1;
    }

    static bool Finite(const Point& p) {
        return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
    }

    template<class T>
    bool Read(Ref receiver, Bound function, T& value) {
        return engine.Call(receiver, function, &value, sizeof(value));
    }

    Ref Returned(Ref receiver, Bound function) {
        uintptr_t result{};
        return Read(receiver, function, result) ? engine.Reference(result) : Ref{};
    }

    bool Bind() {
        const auto generation = engine.registry ? engine.objects->generation(engine.objects->user) : 0;
        if (!generation) {
            bound_generation_ = 0;
            unavailable = "Objects";
            return false;
        }
        if (bound_generation_ == generation) return true;
        const auto world = engine.Find("/Script/Engine.World");
        const auto state = engine.Find("/Script/HTGame.HTGameState");
        utility_ = engine.Find("/Script/HTGame.Default__HTUtil");
        local_ = engine.Bind("HTGame", "HTUtil", "IsHybridMode_ClientOrStandalone", 2, local_size,
            {{"WorldContextObject", offsetof(LocalParams, context), sizeof(uintptr_t), "ObjectProperty"},
             {"ReturnValue", offsetof(LocalParams, result), sizeof(uint8_t), "BoolProperty"}});
        game_state_ = engine.Field(world.address, "GameState", sizeof(uintptr_t), "ObjectProperty");
        racing_mode_ = engine.Field(state.address, "CurrentRacingGameMode", 1, "ByteProperty");
        if (!outer || outer % alignof(uintptr_t) || !engine.IsA(utility_, "HTUtil") ||
            !local_.function || game_state_ <= 0 || game_state_ % alignof(uintptr_t) || racing_mode_ <= 0) {
            unavailable = "local_world";
            return false;
        }
        const auto returning = [&](Bound& target, const char* package, const char* owner,
                                   const char* name, int size, const char* type) {
            target = engine.Bind(package, owner, name, 1, static_cast<uint16_t>(size),
                                 {{"ReturnValue", 0, size, type}});
            if (!target.function) unavailable = name;
            return bool(target.function);
        };
        const auto axis = [&](Bound& target, const char* name, const char* arg) {
            target = engine.Bind("ChaosVehicles", "ChaosVehicleMovementComponent", name, 1, sizeof(float),
                                 {{arg, 0, sizeof(float), "FloatProperty"}});
            if (!target.function) unavailable = name;
            return bool(target.function);
        };
        if (!returning(current_, "HTGame", "HTPlayerController", "BP_GetCurrentDriveVehicle", sizeof(uintptr_t), "ObjectProperty") ||
            !returning(movement_, "HTGame", "HTWheeledVehicleBase", "GetWheeledVehicleMovement", sizeof(uintptr_t), "ObjectProperty") ||
            !returning(location_, "Engine", "Actor", "K2_GetActorLocation", sizeof(Point), "StructProperty") ||
            !returning(rotation_, "Engine", "Actor", "K2_GetActorRotation", sizeof(Point), "StructProperty") ||
            !returning(speed_, "HTGame", "HTVehicleMovementComponent", "GetForwardSpeedKmH", sizeof(float), "FloatProperty") ||
            !axis(steer_, "SetSteeringInput", "Steering") ||
            !axis(throttle_, "SetThrottleInput", "Throttle") ||
            !axis(brake_, "SetBrakeInput", "Brake")) return false;
        clear_ = engine.Bind("HTGame", "HTVehicleMovementComponent", "ClearAllInputs", 0, 0, {});
        if (!clear_.function) {
            unavailable = "ClearAllInputs";
            return false;
        }
        unavailable = nullptr;
        bound_generation_ = generation;
        return true;
    }

    Bound current_, movement_, location_, rotation_, speed_, steer_, throttle_, brake_, clear_;
    Bound local_;
    Ref utility_;
    int game_state_{}, racing_mode_{};
    uint64_t bound_generation_{};
};
} // namespace auto_drive
