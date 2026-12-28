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
    Handle ViewTarget(Handle controller) {
        const char* path="/Script/Engine.Controller:GetViewTarget";
        if(!Find(path)) path="/Script/Engine.PlayerController:GetViewTarget";
        Bind(path,{{"ReturnValue","ObjectProperty",sizeof(Address)}});
        const auto actor=Call(path,Resolve(controller)).Get<Address>("ReturnValue");
        if(!IsA(actor,"Actor")) LocalizedStatus("camera.player_unavailable","The player camera is unavailable");
        return Pin(actor);
    }
    void ViewTarget(Handle controller,Handle target) {
        const char* path="/Script/Engine.PlayerController:SetViewTargetWithBlend";
        Bind(path,{{"NewViewTarget","ObjectProperty",sizeof(Address)},{"BlendTime","FloatProperty",4},
            {"BlendFunc","EnumProperty|ByteProperty",1},{"BlendExp","FloatProperty",4},{"bLockOutgoing","BoolProperty",1}});
        const auto actor=Resolve(target);
        if(!actor) LocalizedStatus("camera.player_unavailable","The player camera is unavailable");
        Call(path,Resolve(controller),[&](camera_capture::Parameters& p){
            p.Put("NewViewTarget",actor);p.Put("BlendTime",0.f);p.Put("BlendFunc",std::uint8_t{0});
            p.Put("BlendExp",0.f);p.Put("bLockOutgoing",false);
        });
    }
    // MCP can start a shot while the plugin window is closed.
    Viewport PlayerViewport(Handle controller) {
        const char* path="/Script/Engine.PlayerController:GetViewportSize";
        Bind(path,{{"SizeX","IntProperty",4},{"SizeY","IntProperty",4}});
        const auto size=Call(path,Resolve(controller));
        return {size.Get<std::uint32_t>("SizeX"),size.Get<std::uint32_t>("SizeY")};
    }
    // Keep the player's streaming source intact. The second source is owned by
    // the temporary actor and unregistered with it on every cleanup path.
    Handle AddTileSource(Handle actor) {
        const char* add="/Script/Engine.Actor:AddComponentByClass";
        const char* enable="/Script/Engine.WorldPartitionStreamingSourceComponent:EnableStreamingSource";
        Bind(add,{{"Class","ClassProperty",sizeof(Address)},{"bManualAttachment","BoolProperty",1},
            {"RelativeTransform","StructProperty",sizeof(camera_capture::Transform),"Transform"},
            {"bDeferredFinish","BoolProperty",1},{"ReturnValue","ObjectProperty",sizeof(Address)}});
        Bind(enable,{});
        Bind(stream_ready,{{"ReturnValue","BoolProperty",1}});
        const auto source=Call(add,Resolve(actor),[&](camera_capture::Parameters& p){
            p.Put("Class",Require("/Script/Engine.WorldPartitionStreamingSourceComponent"));
            p.Put("RelativeTransform",camera_capture::Transform{});
            p.Put("bManualAttachment",false);p.Put("bDeferredFinish",false);
        }).Get<Address>("ReturnValue");
        if(!IsA(source,"WorldPartitionStreamingSourceComponent"))
            LocalizedStatus("photo.stream_failed","Could not activate the tile streaming source");
        Call(enable,source);
        return Pin(source);
    }
    bool TileReady(Handle source) {
        const auto object=Resolve(source);
        if(!object) LocalizedStatus("photo.stream_failed","Could not activate the tile streaming source");
        return Call(stream_ready,object).Get<bool>("ReturnValue");
    }
    static constexpr const char* stream_ready="/Script/Engine.WorldPartitionStreamingSourceComponent:IsStreamingCompleted";
    // Sweep the whole guarded footprint, including corners and off-centre
    // roofs. A single centre ray can be over water or in a valley.
    double TileSurface(const PhotoPlan& plan,const Pose& pose) {
        const auto type=Require("/Script/Engine.HitResult");
        const auto size=Member<std::int32_t>(type,"struct.size");
        const auto point=Property(type,{"ImpactPoint","StructProperty",sizeof(Vector),"Vector_NetQuantize"});
        const auto overlap=Property(type,{"bStartPenetrating","BoolProperty",1},false);
        if(size<=0 || point.offset+point.size>static_cast<std::size_t>(size) ||
            overlap.offset+overlap.size>static_cast<std::size_t>(size))
            LocalizedStatus("error.property","Engine field contract mismatch: {0}","HitResult");
        const char* path="/Script/Engine.KismetSystemLibrary:BoxTraceSingle";
        const auto& trace=Bind(path,{{"WorldContextObject","ObjectProperty",sizeof(Address)},
            {"Start","StructProperty",sizeof(Vector),"Vector"},{"End","StructProperty",sizeof(Vector),"Vector"},
            {"HalfSize","StructProperty",sizeof(Vector),"Vector"},{"orientation","StructProperty",sizeof(Vector),"Rotator"},
            {"TraceChannel","EnumProperty|ByteProperty",1},{"bTraceComplex","BoolProperty",1},
            {"ActorsToIgnore","ArrayProperty",sizeof(camera_capture::NativeArray)},{"DrawDebugType","EnumProperty|ByteProperty",1},
            {"OutHit","StructProperty",static_cast<std::size_t>(size),"HitResult"},{"bIgnoreSelf","BoolProperty",1},
            {"TraceColor","StructProperty",16,"LinearColor"},{"TraceHitColor","StructProperty",16,"LinearColor"},
            {"DrawTime","FloatProperty",4},{"ReturnValue","BoolProperty",1}});
        const auto kismet=Require("/Script/Engine.Default__KismetSystemLibrary");
        const double yaw=pose.rotation[1]+90.;
        const auto sweep=[&](Vector start,double x,double y) {
            auto end=start;end[2]=0;
            const auto result=Call(path,kismet,[&](camera_capture::Parameters& p){
                p.Put("WorldContextObject",World());p.Put("Start",start);p.Put("End",end);
                p.Put("HalfSize",Vector{x,y,1.});p.Put("orientation",Vector{0,yaw,0});
                p.Put("TraceChannel",std::uint8_t{0});p.Put("bTraceComplex",true);p.Put("bIgnoreSelf",true);
            });
            if(!result.Get<bool>("ReturnValue")) return 0.; // Open sea
            const auto hit=result.bytes.data()+trace.fields.at("OutHit").offset;
            if(hit[overlap.offset+overlap.bool_byte]&overlap.bool_mask) return -1.;
            Vector impact{};
            std::memcpy(impact.data(),hit+point.offset,sizeof(impact));
            if(!Finite(impact)) LocalizedStatus("error.property","Engine field contract mismatch: {0}","ImpactPoint");
            return std::max(0.,impact[2]);
        };
        const double x=plan.OrthoWidth()*.5,y=x*plan.Height()/plan.Width();
        double highest=sweep(pose.position,x,y);
        if(highest>=0) return highest;
        // Vertical barriers around the lake can intersect the survey plane.
        // Only use subareas where the sweep starts clear of those barriers.
        const double angle=yaw*std::numbers::pi/180.,c=std::cos(angle),s=std::sin(angle);
        for(int i=-3;i<=3;i+=2) for(int j=-3;j<=3;j+=2) {
            auto start=pose.position;
            start[0]+=(i*x*c-j*y*s)*.25;
            start[1]+=(i*x*s+j*y*c)*.25;
            highest=std::max(highest,sweep(start,x*.25,y*.25));
        }
        return highest>=0?highest:pose.position[2];
    }
    enum class Detail { foliage, scene, cascades };
    static const wchar_t* DetailName(Detail detail) {
        if(detail==Detail::cascades) return L"r.Shadow.CSM.MaxCascades";
        return detail==Detail::foliage?L"foliage.ForceLOD":L"r.ForceLOD";
    }
    int GetDetail(Detail detail) {
        const char* path="/Script/Engine.KismetSystemLibrary:GetConsoleVariableIntValue";
        Bind(path,{{"VariableName","StrProperty",sizeof(camera_capture::NativeArray)},{"ReturnValue","IntProperty",4}});
        const auto name=DetailName(detail);
        const auto count=static_cast<int>(std::wcslen(name)+1);
        return Call(path,Require("/Script/Engine.Default__KismetSystemLibrary"),[&](camera_capture::Parameters& p){
            p.Put("VariableName",camera_capture::NativeArray{reinterpret_cast<Address>(name),count,count});
        }).Get<int>("ReturnValue");
    }
    void SetDetail(Detail detail,int value,bool require_world=true) {
        const char* path="/Script/Engine.KismetSystemLibrary:ExecuteConsoleCommand";
        Bind(path,{{"WorldContextObject","ObjectProperty",sizeof(Address)},{"Command","StrProperty",sizeof(camera_capture::NativeArray)},
            {"SpecificPlayer","ObjectProperty",sizeof(Address)}});
        Address world{};
        if(require_world) world=World();
        else { try { world=World(); } catch(...) {} }
        const auto cmd=std::wstring(DetailName(detail))+L" "+std::to_wstring(value);
        const auto count=static_cast<int>(cmd.size()+1);
        Call(path,Require("/Script/Engine.Default__KismetSystemLibrary"),[&](camera_capture::Parameters& p){
            p.Put("WorldContextObject",world);
            p.Put("Command",camera_capture::NativeArray{reinterpret_cast<Address>(cmd.c_str()),count,count});
            p.Put("SpecificPlayer",Address{});
        });
        if(GetDetail(detail)!=value) LocalizedStatus("photo.detail_failed","Could not verify the requested level of detail");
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
            if(plan.settings.stream_tiles) {
                WriteProperty(component,{"LODDistanceFactor","FloatProperty",4},0.01f);
            }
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
        // Streamed surveys suppress only the offending cascades in PhotoCapture.
        // Independent cameras must not change the player's shadow settings.
        constexpr std::wstring_view hidden[]{L"WidgetComponents",L"MotionBlur",L"DepthOfField",L"TemporalAA",
            L"LocalExposure",L"LensFlares",L"ScreenPercentage",
            L"Fog",L"Atmosphere",L"VolumetricCloud",L"VolumetricFog",L"DynamicShadows"};
        const auto overhead=std::size(hidden)-(plan.settings.stream_tiles?1:0);
        CaptureEngine::ConfigureSceneCapture(component,static_cast<float>(plan.settings.camera.fov),
            std::span(hidden).first(plan.settings.top_down ? overhead : 7));
        ConfigurePhoto(component,plan);
    }
};
}
