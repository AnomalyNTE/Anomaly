#pragma once
#include <anomaly/plugin_camera_capture.hpp>

namespace camera_director {
using camera_capture::Address;
using camera_capture::CaptureEngine;
using camera_capture::Handle;
using camera_capture::LiveItem;
using camera_capture::Parameters;
using camera_capture::Pose;
using camera_capture::Same;
using camera_capture::Vector;
class Engine final : public CaptureEngine {
public:
    using CaptureEngine::CaptureEngine;
    void Initialize(const AnomalyHostApiV1* host) {
        CaptureEngine::Initialize(host,"camera-director-v1");
    }
    void ConfigureSceneCapture(Address component,float fov) {
        constexpr std::wstring_view hidden[]{L"WidgetComponents",L"MotionBlur",L"DepthOfField",L"TemporalAA"};
        CaptureEngine::ConfigureSceneCapture(component,fov,hidden);
        WriteProperty(component,{"PostProcessBlendWeight","FloatProperty",4},0.0f);
    }
    Pose DrivingVehiclePose(Handle controller) {
        const auto pc=Resolve(controller);
        if (!IsA(pc,"HTPlayerController"))
            LocalizedStatus("camera.vehicle_unavailable","The player is not driving a wheeled vehicle");
        const char* current="/Script/HTGame.HTPlayerController:BP_GetCurrentDriveVehicle";
        const char* location="/Script/Engine.Actor:K2_GetActorLocation";
        const char* rotation="/Script/Engine.Actor:K2_GetActorRotation";
        Bind(current,{{"ReturnValue","ObjectProperty",sizeof(Address)}});
        const auto actor=Call(current,pc).Get<Address>("ReturnValue");
        if (!IsA(actor,"HTWheeledVehicleBase") || Call("/Script/Engine.Actor:IsActorBeingDestroyed",actor).Get<bool>("ReturnValue"))
            LocalizedStatus("camera.vehicle_unavailable","The player is not driving a wheeled vehicle");
        Bind(location,{{"ReturnValue","StructProperty",sizeof(Vector),"Vector"}});
        Bind(rotation,{{"ReturnValue","StructProperty",sizeof(Vector),"Rotator"}});
        Pose pose{Call(location,actor).Get<Vector>("ReturnValue"),Call(rotation,actor).Get<Vector>("ReturnValue")};
        if (!pose.Valid()) LocalizedStatus("error.pose","Position and angles must be finite");
        return pose;
    }
    bool EnsureFreeCamera() {
        if (!Find("/Script/Engine.CameraActor")) return false;
        const bool ok_set = TryBindOptional(view_target_set_state_, "/Script/Engine.PlayerController:SetViewTargetWithBlend", {
            {"NewViewTarget", "ObjectProperty", 8},
            {"BlendTime", "FloatProperty", 4},
            {"BlendFunc", "EnumProperty|ByteProperty", 1},
            {"BlendExp", "FloatProperty", 4},
            {"bLockOutgoing", "BoolProperty", 1}
        });
        if (!ok_set) return false;
        if (!TryBindOptional(view_target_get_state_, "/Script/Engine.Controller:GetViewTarget", {
            {"ReturnValue", "ObjectProperty", 8}
        })) {
            TryBindOptional(view_target_get_pc_state_, "/Script/Engine.PlayerController:GetViewTarget", {
                {"ReturnValue", "ObjectProperty", 8}
            });
        }
        return true;
    }
    LiveItem SpawnFreeCamera(const Pose& pose, float fov) {
        auto camera = SpawnAuxiliary("/Script/Engine.CameraActor", pose);
        try {
            const auto actor = Resolve(camera.actor);
            if (actor) {
                const auto component = ObjectField(actor, "CameraComponent");
                if (component) {
                    if (fov >= 20.0f && fov <= 150.0f) {
                        try { WriteProperty(component, {"FieldOfView", "FloatProperty", 4}, fov); } catch (...) {}
                    }
                    try {
                        if (TryBindOptional(set_bool_prop_state_, "/Script/Engine.KismetSystemLibrary:SetBoolPropertyByName", {
                            {"Object", "ObjectProperty", 8}, {"PropertyName", "NameProperty", 8}, {"Value", "BoolProperty", 1}
                        })) SetNamed(component, "bConstrainAspectRatio", "SetBoolPropertyByName", false);
                    } catch (...) {}
                }
            }
        } catch (...) { try { Destroy(camera); } catch (...) {} throw; }
        return camera;
    }
    void SetFreeCameraFov(const LiveItem& camera, float fov) {
        const auto actor = Resolve(camera.actor);
        const auto component = actor ? ObjectField(actor,"CameraComponent") : 0;
        if (!component || !IsA(component,"CameraComponent"))
            LocalizedStatus("error.free_cam", "Free camera could not be initialized in the current world");
        WriteProperty(component,{"FieldOfView","FloatProperty",4},fov);
    }
    Handle GetViewTarget(Handle controller) {
        if (!EnsureFreeCamera()) return {};
        const auto pc = Resolve(controller);
        if (!pc) return {};
        const char* fn = view_target_get_state_ > 0 ? "/Script/Engine.Controller:GetViewTarget"
            : (view_target_get_pc_state_ > 0 ? "/Script/Engine.PlayerController:GetViewTarget" : nullptr);
        if (!fn) return {};
        const auto target = Call(fn, pc).Get<Address>("ReturnValue");
        return target ? Pin(target) : Handle{};
    }
    bool SetViewTarget(Handle controller, Handle target) {
        if (!EnsureFreeCamera()) return false;
        const auto pc = Resolve(controller);
        const auto actor = Resolve(target);
        if (!pc || !actor) return false;
        Call("/Script/Engine.PlayerController:SetViewTargetWithBlend", pc, [&](Parameters& p) {
            p.Put("NewViewTarget", actor);
            p.Put("BlendTime", 0.0f);
            p.Put("BlendFunc", std::uint8_t{0});
            p.Put("BlendExp", 0.0f);
            p.Put("bLockOutgoing", false);
        });
        return true;
    }
private:
    std::int8_t view_target_set_state_{},view_target_get_state_{},view_target_get_pc_state_{},set_bool_prop_state_{};
};
}
