#pragma once

// Reuse the built-in map plugin's checked UObject handles, reflection and
// GetAllWidgetsOfClass allocator contract. No DLL dependency on Better Map.
#include "plugins/BetterMap/engine.hpp"
#include "flight.hpp"

namespace teleport_camera {
using collectible_map::Ref;
struct Bound : collectible_map::Bound { const char* name{}; };
using collectible_map::Param;
using Handle = AnomalyGenerationHandleV1;
using Object = std::uintptr_t;

// Only compare the saved address with a freshly validated registry slot. Never
// dereference it after the callback. UE can assign the first serial to a live object.
struct SavedObject {
    Handle handle{};
    Object address{}, type{};
    std::uint64_t name{};
};

struct Array { Object data{}; int count{}, capacity{}; };
struct alignas(16) Transform { std::array<double, 12> data{}; };
struct MakeTransform {
    Vector Location, Rotation, Scale{1, 1, 1};
    std::uint64_t padding{};
    Transform ReturnValue{};
};
struct BeginSpawn {
    Object WorldContextObject{}, ActorClass{};
    Transform SpawnTransform{};
    std::uint8_t CollisionHandlingOverride{1}; // AlwaysSpawn
    Object Owner{};
    std::uint8_t TransformScaleMethod{1};
    Object ReturnValue{};
};
struct FinishSpawn {
    Object Actor{};
    std::uint64_t padding{};
    Transform SpawnTransform{};
    std::uint8_t TransformScaleMethod{1};
    Object ReturnValue{};
};
struct AddComponent {
    Object Class{};
    bool bManualAttachment{};
    std::uint8_t padding[7]{};
    Transform RelativeTransform{};
    bool bDeferredFinish{};
    Object ReturnValue{};
};
struct Blend {
    Object NewViewTarget{};
    float BlendTime{};
    std::uint8_t BlendFunc{}; // VTBlend_Linear or VTBlend_EaseInOut
    float BlendExp{};
    bool bLockOutgoing{};
};
struct Widgets { Object WorldContextObject{}; Array FoundWidgets; Object WidgetClass{}; bool TopLevelOnly{}; };
struct Rendering { Object WorldContextObject{}; bool bEnable{}; };
struct Target {
    Object WorldContextObject{};
    int Width{}, Height{};
    std::uint8_t Format{2}; // RTF_RGBA8
    Color ClearColor{0, 0, 0, 0};
    bool bAutoGenerateMipMaps{}, bSupportUAVs{};
    Object ReturnValue{};
};
struct GameInstance { Object WorldContextObject{}, ReturnValue{}; };
struct ImportTexture { Object WorldContextObject{}; Array Buffer; Object ReturnValue{}; };
struct StringToName { Array InString; std::uint64_t ReturnValue{}; };
template<class T> struct SetProperty { Object receiver{}; std::uint64_t PropertyName{}; T Value{}; };
struct Point { double x{}, y{}; };
struct DrawTexture {
    Object RenderTexture{};
    Point ScreenPosition, ScreenSize, CoordinatePosition, CoordinateSize{1., 1.};
    Color RenderColor;
    std::uint8_t BlendMode{};
    float Rotation{};
    Point PivotPoint;
};
struct Rect { Color RectColor; float ScreenX{}, ScreenY{}, ScreenW{}, ScreenH{}; };
struct HiddenInGame { bool NewHidden{}, bPropagateToChildren{}; };

struct Game : collectible_map::Engine {
    Ref gameplay, math, widget_lib, camera_class, source_class, transfer_class, fade_class;
    Ref render_lib, system, strings, capture_class, billboard_class;
    Bound make_transform, begin_spawn, finish_spawn, add_component, destroy, lifespan, fov;
    Bound set_view, get_view, stop_fade, get_pawn, location, set_render, get_render;
    Bound enumerate, visible, activated, get_opacity, set_opacity;
    Bound create, import, to_name, set_object, set_byte, set_bool, draw, rect;
    Bound get_instance, get_sky, daytime, raining, cloud_coverage, set_hidden, set_sprite;
    std::uint64_t generation{};
    bool capture_supported{};
    const char* operation{"GameUpdate"};

    bool Call(Ref receiver, const Bound& method, void* params, size_t size) {
        operation = method.name;
        return Engine::Call(receiver, method, params, size);
    }
    template<class T> bool Invoke(Ref receiver, const Bound& method, T& params) {
        return Call(receiver, method, &params, sizeof(params));
    }
    Ref Child(Ref parent, const char* property, const char* type) {
        operation = property;
        Object address{};
        if (!Member(parent, property, "ObjectProperty", address)) return {};
        const auto ref = Reference(address);
        return IsA(ref, type) ? ref : Ref{};
    }
    Ref Actor(Ref controller, const Bound& getter) {
        Object address{};
        return Invoke(controller, getter, address) ? Reference(address) : Ref{};
    }
    SavedObject Save(Ref object) const {
        SavedObject saved{object.handle, object.address};
        if (object && !ANOMALY_UE5_OBJECT_HANDLE_SERIAL(object.handle)) {
            if (!Read(object.address + layout.object_name, saved.name) ||
                !Read(object.address + layout.object_class, saved.type)) saved.type = 0;
        }
        return saved;
    }
    // Compare a fresh occupant of the same slot. Only the first assignment
    // of a serial can preserve identity across a serial change.
    bool Reconcile(SavedObject& saved, Ref current) const {
        if (current.address != saved.address ||
            (saved.handle.id != current.handle.id && ANOMALY_UE5_OBJECT_HANDLE_SERIAL(saved.handle))) {
            saved = {};
            return true;
        }
        if (!ANOMALY_UE5_OBJECT_HANDLE_SERIAL(saved.handle)) {
            Object type{};
            std::uint64_t name{};
            if (!saved.type || !Read(current.address + layout.object_class, type) ||
                !Read(current.address + layout.object_name, name)) return false;
            if (type != saved.type || name != saved.name) { saved = {}; return true; }
        }
        saved.handle = current.handle;
        return true;
    }
    // An empty result means the old object is gone. A failed lookup must keep
    // the outstanding resource in the flight for the next cleanup.
    bool Recover(SavedObject& saved, Ref& object) const {
        object = {};
        if (!saved.handle.id) return true;
        AnomalyUe5ObjectSnapshotV1 slot{sizeof(slot)};
        const auto status = objects->snapshot_at(objects->user, ANOMALY_UE5_OBJECT_HANDLE_INDEX(saved.handle), &slot);
        if (status.code == ANOMALY_STATUS_V1_NOT_FOUND) { saved = {}; return true; }
        if (!anomaly::sdk::Succeeded(status)) return false;
        const auto current = Resolve(slot.handle);
        if (!current || !Reconcile(saved, current)) return false;
        if (saved.handle.id) object = current;
        return true;
    }
    bool Destroy(SavedObject& actor) {
        Ref object{};
        if (!Recover(actor, object)) return false;
        if (object && !Call(object, destroy, nullptr, 0)) return false;
        actor = {};
        return true;
    }
    bool Spawn(SavedObject& slot, Ref controller, Ref type, const Transform& transform, float seconds = 60.f) {
        BeginSpawn begin{controller.address, type.address, transform};
        if (!Invoke(gameplay, begin_spawn, begin) || !begin.ReturnValue) return false;
        FinishSpawn finish{begin.ReturnValue, 0, transform};
        const bool done = Invoke(gameplay, finish_spawn, finish);
        const auto actor = Reference(begin.ReturnValue);
        slot = Save(actor);
        return done && finish.ReturnValue == actor.address && actor && Invoke(actor, lifespan, seconds);
    }
    bool TransformAt(Vector position, Vector rotation, Transform& result) {
        MakeTransform params{position, rotation};
        if (!Invoke(math, make_transform, params)) return false;
        result = params.ReturnValue;
        return true;
    }
    bool ViewTarget(Ref controller, Ref actor, float duration, float exponent) {
        if (!actor) return false;
        Blend p{actor.address, duration, static_cast<std::uint8_t>(duration > 0 ? 4 : 0), exponent};
        return Invoke(controller, set_view, p);
    }
    bool WorldRendering(Ref controller, bool enabled, bool* previous = nullptr) {
        Rendering state{controller.address};
        if (!controller || !Invoke(gameplay, get_render, state)) return false;
        if (previous) *previous = state.bEnable;
        if (state.bEnable == enabled) return true;
        state.bEnable = enabled;
        if (!Invoke(gameplay, set_render, state)) return false;
        // Successful dispatch alone doesn't prove that the viewport changed.
        Rendering observed{controller.address, !enabled};
        return Invoke(gameplay, get_render, observed) && observed.bEnable == enabled;
    }

    // ParmsSize ends at the last parameter, excluding C++ tail padding.
    Bound Function(const char* owner, const char* name, std::initializer_list<Param> fields,
                   const char* package = "Engine") {
        const int bytes = fields.size() ? (fields.end() - 1)->offset + (fields.end() - 1)->size : 0;
        return {Bind(package, owner, name, static_cast<std::uint8_t>(fields.size()),
                     static_cast<std::uint16_t>(bytes), fields), name};
    }
    void BindRendering();
    void BindTransferQuery();
    void BindCleanup();
    bool BindGame();
    bool BindCapture();
};

// Only the fixed parameter ABI lives here. Actual UObject fields are resolved
// by name, kind and size, and each function is checked before use.
#define TC_FIELD(Type, Field, Kind) {#Field, offsetof(Type, Field), sizeof(Type::Field), Kind "Property"}
inline void Game::BindRendering() {
    gameplay = Find("/Script/Engine.Default__GameplayStatics");
    set_render = Function("GameplayStatics", "SetEnableWorldRendering", {
        TC_FIELD(Rendering, WorldContextObject, "Object"), TC_FIELD(Rendering, bEnable, "Bool")});
    get_render = Function("GameplayStatics", "GetEnableWorldRendering", {
        TC_FIELD(Rendering, WorldContextObject, "Object"),
        {"ReturnValue", offsetof(Rendering, bEnable), sizeof(bool), "BoolProperty"}});
}

inline void Game::BindCleanup() {
    set_view = Function("PlayerController", "SetViewTargetWithBlend", {
        TC_FIELD(Blend, NewViewTarget, "Object"), TC_FIELD(Blend, BlendTime, "Float"),
        TC_FIELD(Blend, BlendFunc, "Enum"), TC_FIELD(Blend, BlendExp, "Float"),
        TC_FIELD(Blend, bLockOutgoing, "Bool")});
    get_view = Function("Controller", "GetViewTarget", {{"ReturnValue", 0, sizeof(Object), "ObjectProperty"}});
    get_pawn = Function("Controller", "K2_GetPawn", {{"ReturnValue", 0, sizeof(Object), "ObjectProperty"}});
    destroy = Function("Actor", "K2_DestroyActor", {});
    get_opacity = Function("Widget", "GetRenderOpacity", {{"ReturnValue", 0, sizeof(float), "FloatProperty"}}, "UMG");
    set_opacity = Function("Widget", "SetRenderOpacity", {{"InOpacity", 0, sizeof(float), "FloatProperty"}}, "UMG");
}

inline void Game::BindTransferQuery() {
    widget_lib = Find("/Script/UMG.Default__WidgetBlueprintLibrary");
    transfer_class = Find("/Script/HTGame.HTUI_TransferLoading");
    enumerate = Function("WidgetBlueprintLibrary", "GetAllWidgetsOfClass", {
        TC_FIELD(Widgets, WorldContextObject, "Object"), TC_FIELD(Widgets, FoundWidgets, "Array"),
        TC_FIELD(Widgets, WidgetClass, "Class"), TC_FIELD(Widgets, TopLevelOnly, "Bool")}, "UMG");
    visible = Function("Widget", "IsVisible", {{"ReturnValue", 0, sizeof(bool), "BoolProperty"}}, "UMG");
    activated = Function("CommonActivatableWidget", "IsActivated",
        {{"ReturnValue", 0, sizeof(bool), "BoolProperty"}}, "CommonUI");
}

inline bool Game::BindGame() {
    BindRendering();
    BindCleanup();
    BindTransferQuery();
    math = Find("/Script/Engine.Default__KismetMathLibrary");
    camera_class = Find("/Script/Engine.CameraActor");
    source_class = Find("/Script/Engine.WorldPartitionStreamingSourceComponent");
    fade_class = Find("/Script/HTGame.HTUI_FadeInOutEffect");
    make_transform = Function("KismetMathLibrary", "MakeTransform", {
        TC_FIELD(MakeTransform, Location, "Struct"), TC_FIELD(MakeTransform, Rotation, "Struct"),
        TC_FIELD(MakeTransform, Scale, "Struct"), TC_FIELD(MakeTransform, ReturnValue, "Struct")});
    begin_spawn = Function("GameplayStatics", "BeginDeferredActorSpawnFromClass", {
        TC_FIELD(BeginSpawn, WorldContextObject, "Object"), TC_FIELD(BeginSpawn, ActorClass, "Class"),
        TC_FIELD(BeginSpawn, SpawnTransform, "Struct"), TC_FIELD(BeginSpawn, CollisionHandlingOverride, "Enum"),
        TC_FIELD(BeginSpawn, Owner, "Object"), TC_FIELD(BeginSpawn, TransformScaleMethod, "Enum"),
        TC_FIELD(BeginSpawn, ReturnValue, "Object")});
    finish_spawn = Function("GameplayStatics", "FinishSpawningActor", {
        TC_FIELD(FinishSpawn, Actor, "Object"), TC_FIELD(FinishSpawn, SpawnTransform, "Struct"),
        TC_FIELD(FinishSpawn, TransformScaleMethod, "Enum"), TC_FIELD(FinishSpawn, ReturnValue, "Object")});
    add_component = Function("Actor", "AddComponentByClass", {
        TC_FIELD(AddComponent, Class, "Class"), TC_FIELD(AddComponent, bManualAttachment, "Bool"),
        TC_FIELD(AddComponent, RelativeTransform, "Struct"), TC_FIELD(AddComponent, bDeferredFinish, "Bool"),
        TC_FIELD(AddComponent, ReturnValue, "Object")});
    lifespan = Function("Actor", "SetLifeSpan", {{"InLifespan", 0, sizeof(float), "FloatProperty"}});
    fov = Function("CameraComponent", "SetFieldOfView", {{"InFieldOfView", 0, sizeof(float), "FloatProperty"}});
    location = Function("Actor", "K2_GetActorLocation", {{"ReturnValue", 0, sizeof(Vector), "StructProperty"}});
    stop_fade = Function("PlayerCameraManager", "StopCameraFade", {});
    return gameplay && math && widget_lib && camera_class && transfer_class && fade_class &&
        make_transform.function && begin_spawn.function && finish_spawn.function &&
        destroy.function && lifespan.function && fov.function && set_view.function && get_view.function &&
        get_pawn.function && location.function && stop_fade.function && set_render.function && get_render.function &&
        enumerate.function && visible.function && activated.function && get_opacity.function && set_opacity.function;
}

inline bool Game::BindCapture() {
    render_lib = Find("/Script/Engine.Default__KismetRenderingLibrary");
    system = Find("/Script/Engine.Default__KismetSystemLibrary");
    strings = Find("/Script/Engine.Default__KismetStringLibrary");
    capture_class = Find("/Script/Engine.SceneCapture2D");
    billboard_class = Find("/Script/Engine.BillboardComponent");
    set_hidden = Function("SceneComponent", "SetHiddenInGame", {
        TC_FIELD(HiddenInGame, NewHidden, "Bool"), TC_FIELD(HiddenInGame, bPropagateToChildren, "Bool")});
    set_sprite = Function("BillboardComponent", "SetSprite", {{"NewSprite", 0, sizeof(Object), "ObjectProperty"}});
    create = Function("KismetRenderingLibrary", "CreateRenderTarget2D", {
        TC_FIELD(Target, WorldContextObject, "Object"), TC_FIELD(Target, Width, "Int"),
        TC_FIELD(Target, Height, "Int"), TC_FIELD(Target, Format, "Enum"), TC_FIELD(Target, ClearColor, "Struct"),
        TC_FIELD(Target, bAutoGenerateMipMaps, "Bool"), TC_FIELD(Target, bSupportUAVs, "Bool"),
        TC_FIELD(Target, ReturnValue, "Object")});
    // Sky queries are optional. A missing weather interface only omits the clouds.
    get_instance = Function("GameplayStatics", "GetGameInstance", {
        TC_FIELD(GameInstance, WorldContextObject, "Object"), TC_FIELD(GameInstance, ReturnValue, "Object")});
    get_sky = Function("HTGameInstance", "GetUltraDynamicSkyActor",
        {{"ReturnValue", 0, sizeof(Object), "ObjectProperty"}}, "HTGame");
    daytime = Function("UltraDynamicSkyBaseHT", "IsitDaytime",
        {{"ReturnValue", 0, sizeof(bool), "BoolProperty"}}, "HTGame");
    raining = Function("UltraDynamicSkyBaseHT", "IsRaining",
        {{"ReturnValue", 0, sizeof(bool), "BoolProperty"}}, "HTGame");
    cloud_coverage = Function("UltraDynamicSkyBaseHT", "GetCurrentCloudCoverageInner",
        {{"ReturnValue", 0, sizeof(float), "FloatProperty"}}, "HTGame");
    import = Function("KismetRenderingLibrary", "ImportBufferAsTexture2D", {
        TC_FIELD(ImportTexture, WorldContextObject, "Object"), TC_FIELD(ImportTexture, Buffer, "Array"),
        TC_FIELD(ImportTexture, ReturnValue, "Object")});
    to_name = Function("KismetStringLibrary", "Conv_StringToName", {
        TC_FIELD(StringToName, InString, "Str"), TC_FIELD(StringToName, ReturnValue, "Name")});
    set_object = Function("KismetSystemLibrary", "SetObjectPropertyByName", {
        {"Object", 0, sizeof(Object), "ObjectProperty"}, TC_FIELD(SetProperty<Object>, PropertyName, "Name"),
        TC_FIELD(SetProperty<Object>, Value, "Object")});
    set_byte = Function("KismetSystemLibrary", "SetBytePropertyByName", {
        {"Object", 0, sizeof(Object), "ObjectProperty"}, TC_FIELD(SetProperty<std::uint8_t>, PropertyName, "Name"),
        TC_FIELD(SetProperty<std::uint8_t>, Value, "Byte")});
    set_bool = Function("KismetSystemLibrary", "SetBoolPropertyByName", {
        {"Object", 0, sizeof(Object), "ObjectProperty"}, TC_FIELD(SetProperty<bool>, PropertyName, "Name"),
        TC_FIELD(SetProperty<bool>, Value, "Bool")});
    draw = Function("Canvas", "K2_DrawTexture", {
        TC_FIELD(DrawTexture, RenderTexture, "Object"), TC_FIELD(DrawTexture, ScreenPosition, "Struct"),
        TC_FIELD(DrawTexture, ScreenSize, "Struct"), TC_FIELD(DrawTexture, CoordinatePosition, "Struct"),
        TC_FIELD(DrawTexture, CoordinateSize, "Struct"), TC_FIELD(DrawTexture, RenderColor, "Struct"),
        TC_FIELD(DrawTexture, BlendMode, "Enum"), TC_FIELD(DrawTexture, Rotation, "Float"),
        TC_FIELD(DrawTexture, PivotPoint, "Struct")});
    rect = Function("HUD", "DrawRect", {
        TC_FIELD(Rect, RectColor, "Struct"), TC_FIELD(Rect, ScreenX, "Float"), TC_FIELD(Rect, ScreenY, "Float"),
        TC_FIELD(Rect, ScreenW, "Float"), TC_FIELD(Rect, ScreenH, "Float")});
    return render_lib && system && strings && capture_class && create.function &&
        to_name.function && set_object.function && set_byte.function &&
        set_bool.function && draw.function && rect.function;
}
#undef TC_FIELD
} // namespace teleport_camera
