#pragma once
#include <anomaly/plugin_camera_capture.hpp>
#include "photo_plan.hpp"

namespace better_photography {
using camera_capture::Address;
using camera_capture::CaptureEngine;
using camera_capture::Handle;
using camera_capture::LiveItem;
using camera_capture::Same;
class Engine final : public CaptureEngine {
public:
    using CaptureEngine::CaptureEngine;
    void Initialize(const AnomalyHostApiV1* host) {
        CaptureEngine::Initialize(host,"better-photography-v1");
    }
    // MCP can start a shot while the plugin window is closed.
    Viewport PlayerViewport(Handle controller) {
        const char* path="/Script/Engine.PlayerController:GetViewportSize";
        Bind(path,{{"SizeX","IntProperty",4},{"SizeY","IntProperty",4}});
        const auto size=Call(path,Resolve(controller));
        return {size.Get<std::uint32_t>("SizeX"),size.Get<std::uint32_t>("SizeY")};
    }
    void ConfigurePhoto(Address component,const PhotoPlan& plan) {
        // Only this temporary component's lens is changed. Leave the player's
        // post-process volumes, exposure and gameplay camera alone.
        const auto type=Require("/Script/Engine.PostProcessSettings");
        const auto size=Member<std::int32_t>(type,"struct.size");
        if(size<=0 || size>65536) LocalizedStatus("error.preview_api","Camera capture interfaces are unavailable");
        const auto field=Property(Class(component),{"PostProcessSettings","StructProperty",static_cast<std::size_t>(size),"PostProcessSettings"});
        const auto flag=Property(type,{"bOverride_VignetteIntensity","BoolProperty",1},false);
        const auto value=Property(type,{"VignetteIntensity","FloatProperty",4});
        const auto component_size=Member<std::int32_t>(Class(component),"struct.size");
        if(component_size<=0 || field.offset+field.size>static_cast<std::size_t>(component_size) ||
            flag.offset+flag.size>field.size || value.offset+value.size>field.size)
            LocalizedStatus("error.preview_api","Camera capture interfaces are unavailable");
        const auto base=component+field.offset;
        const auto address=base+flag.offset+flag.bool_byte;
        const auto bits=static_cast<std::uint8_t>(Read<std::uint8_t>(address)|flag.bool_mask);
        constexpr float zero=0;
        if(core_.write_memory(core_.user,address,{&bits,1}).code ||
            core_.write_memory(core_.user,base+value.offset,{reinterpret_cast<const std::uint8_t*>(&zero),sizeof(zero)}).code)
            LocalizedStatus("error.property","Engine field contract mismatch: {0}","VignetteIntensity");
        WriteProperty(component,{"PostProcessBlendWeight","FloatProperty",4},1.f);
        if(plan.settings.top_down) {
            WriteProperty(component,{"ProjectionType","EnumProperty|ByteProperty",1},std::uint8_t{1});
            WriteProperty(component,{"OrthoWidth","FloatProperty",4},static_cast<float>(plan.OrthoWidth()));
        } else {
            // Ask for closer mesh detail at the original eye. Translating the
            // camera between exposures would misalign objects at different depths.
            if(plan.settings.view_scale)
                WriteProperty(component,{"LODDistanceFactor","FloatProperty",4},1.f/plan.settings.view_scale);
            SetNamed(component,"bUseCustomProjectionMatrix","SetBoolPropertyByName",true);
            SetPhotoProjection(component,plan,0);
        }
    }
    void SetPhotoProjection(Address component,const PhotoPlan& plan,std::uint32_t tile) {
        WriteProperty(component,{"CustomProjectionMatrix","StructProperty",sizeof(PhotoPlan::Matrix),"Matrix"},plan.Projection(tile));
    }
    void ConfigureSceneCapture(Address component,const PhotoPlan& plan) {
        // Only orthographic maps suppress atmospheric effects. Otherwise a
        // small translucent fog disc appears at the centre of every tile.
        constexpr std::wstring_view hidden[]{L"WidgetComponents",L"MotionBlur",L"DepthOfField",L"TemporalAA",
            L"LocalExposure",L"LensFlares",L"ScreenPercentage",
            L"Fog",L"Atmosphere",L"VolumetricCloud",L"VolumetricFog"};
        CaptureEngine::ConfigureSceneCapture(component,static_cast<float>(plan.settings.camera.fov),
            std::span(hidden).first(plan.settings.top_down ? std::size(hidden) : 7));
        ConfigurePhoto(component,plan);
    }
};
}
