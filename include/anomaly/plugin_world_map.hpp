#pragma once
#include <anomaly/plugin_ue5_reflection.hpp>
#include <cmath>
#include <limits>
#include <memory>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

namespace anomaly::plugins::nte {

// Read-only game-thread projection shared by map clicks and photo framing.
// The game owns the map's zoom, tile centre, floor and Slate transforms.
class MapProjection {
    using Engine = ue5::Engine;
    using Ref = ue5::Ref;
    using Bound = ue5::Bound;
    using Position = std::array<double, 3>;
    using NameId = std::array<uint32_t, 2>;
    struct Array { uintptr_t data; int32_t count, capacity; };
public:
    using Point = std::array<double, 2>;
    struct Surface { Ref container, widget; };

    void Resolve(const anomaly::sdk::Host& host, Engine& engine, const anomaly::sdk::Profile& profile) {
        const auto signatures = host.Query<AnomalySignatureServiceV1>(ANOMALY_SIGNATURE_SERVICE_V1_ID);
        const auto symbol = [&](const char* name) {
            return anomaly::sdk::ResolveProfileSymbol(signatures.get(), engine.core, profile, name).address;
        };
        convert_ = reinterpret_cast<MapToWorld>(symbol("MapClickToWorld"));
        map_data_ = reinterpret_cast<ReadMapData>(symbol("BigMapData"));
        const auto extent = anomaly::sdk::ResolveProfileSymbol(signatures.get(), engine.core, profile, "BigMapExtent");
        map_extent_ = reinterpret_cast<ReadVector>(extent.address);
        map_center_ = reinterpret_cast<ReadVector>(symbol("BigMapCenter"));
        layout_valid_ = symbol("BigMapLayout") != 0;
        level_offset_ = profile.Value("ClickMapLevel", 0x2000, alignof(Array));
        context_offset_ = profile.Value("ClickMapContext", 0x2000, alignof(uintptr_t));
        floor_area_offset_ = profile.Value("ClickMapFloorArea", 0x2000, alignof(NameId));
        floor_offset_ = profile.Value("ClickMapFloor", 0x2000, alignof(int32_t));
        bounds_offset_ = profile.Value("ClickMapBounds", 0x100, alignof(Position));
        if (extent.candidate) {
            anomaly::sdk::Profile layout;
            layout.layout = extent.candidate->values;
            data_slot_ = layout.Value("ClickMapDataSlot", 0x1000, sizeof(uintptr_t));
            extent_slot_ = layout.Value("ClickMapExtentSlot", 0x1000, sizeof(uintptr_t));
            center_slot_ = layout.Value("ClickMapCenterSlot", 0x1000, sizeof(uintptr_t));
        }
    }

    bool Available() const {
        return convert_ && map_data_ && map_extent_ && map_center_ && layout_valid_ &&
               level_offset_ && level_offset_ + sizeof(Array) <= context_offset_ &&
               context_offset_ + sizeof(uintptr_t) <= floor_area_offset_ &&
               floor_area_offset_ + sizeof(NameId) <= floor_offset_ &&
               bounds_offset_ && data_slot_ && extent_slot_ && center_slot_;
    }

    bool Bind(Engine& engine) {
        find_map_ = engine.Bind("UMG", "WidgetBlueprintLibrary", "GetAllWidgetsOfClass", 4, 33,
            {{"WorldContextObject", 0, 8, "ObjectProperty"}, {"FoundWidgets", 8, 16, "ArrayProperty"},
             {"WidgetClass", 24, 8, "ClassProperty"}, {"TopLevelOnly", 32, 1, "BoolProperty"}});
        mouse_position_ = engine.Bind("UMG", "WidgetLayoutLibrary", "GetMousePositionOnPlatform", 1, 16,
            {{"ReturnValue", 0, 16, "StructProperty"}});
        visible_ = engine.Bind("UMG", "Widget", "IsVisible", 1, 1, {{"ReturnValue", 0, 1, "BoolProperty"}});
        hovered_ = engine.Bind("UMG", "Widget", "IsHovered", 1, 1, {{"ReturnValue", 0, 1, "BoolProperty"}});
        widget_library_ = engine.Find("/Script/UMG.Default__WidgetBlueprintLibrary");
        layout_library_ = engine.Find("/Script/UMG.Default__WidgetLayoutLibrary");
        container_class_ = engine.Find("/Script/HTGame.HTUI_BigMapContainer");
        geometry_ = engine.Bind("UMG", "Widget", "GetCachedGeometry", 1, 56,
            {{"ReturnValue", 0, 56, "StructProperty"}});
        to_local_ = engine.Bind("UMG", "SlateBlueprintLibrary", "AbsoluteToLocal", 3, 88,
            {{"Geometry", 0, 56, "StructProperty"}, {"AbsoluteCoordinate", 56, 16, "StructProperty"},
             {"ReturnValue", 72, 16, "StructProperty"}});
        local_size_ = engine.Bind("UMG", "SlateBlueprintLibrary", "GetLocalSize", 2, 72,
            {{"Geometry", 0, 56, "StructProperty"}, {"ReturnValue", 56, 16, "StructProperty"}});
        get_subsystem_ = engine.Bind("Engine", "SubsystemBlueprintLibrary", "GetWorldSubsystem", 3, 24,
            {{"ContextObject", 0, 8, "ObjectProperty"}, {"Class", 8, 8, "ClassProperty"},
             {"ReturnValue", 16, 8, "ObjectProperty"}});
        slate_ = engine.Find("/Script/UMG.Default__SlateBlueprintLibrary");
        subsystem_library_ = engine.Find("/Script/Engine.Default__SubsystemBlueprintLibrary");
        subsystem_type_ = engine.Find("/Script/HTGame.HTMiniMapSubsystem");
        return geometry_.function && to_local_.function && local_size_.function &&
               get_subsystem_.function && slate_ && subsystem_library_ && subsystem_type_;
    }

    bool FindMapAvailable(bool require_hover=true) const {
        return find_map_.function && visible_.function && widget_library_ && container_class_ &&
               (!require_hover || (mouse_position_.function && hovered_.function && layout_library_));
    }

    bool MousePosition(Engine& engine, Point& screen) const {
        return engine.Call(layout_library_, mouse_position_, &screen, sizeof(screen)) && Finite(screen);
    }

    // The host captures mouse messages during box selection, so Slate hover
    // is only meaningful for the ordinary click path.
    Surface FindMap(Engine& engine, Ref controller, bool require_hover) const {
        if (!controller || !engine.free_memory) return {};
        struct Widgets {
            uintptr_t context;
            Array found;
            uintptr_t type;
            uint8_t top_level;
        } params{controller.address, {}, container_class_.address, 0};
        static_assert(offsetof(Widgets, found)==8 && offsetof(Widgets, type)==24 && offsetof(Widgets, top_level)==32);
        if (!engine.Call(widget_library_, find_map_, &params, find_map_.size)) return {};
        const auto& found = params.found;
        if (!found.data) return {};
        const auto release = [&](void* data) { engine.free_memory(data); };
        const std::unique_ptr<void, decltype(release)> owned(reinterpret_cast<void*>(found.data), release);
        if (found.count <= 0 || found.count > 64 || found.capacity < found.count) return {};

        for (int32_t index = 0; index < found.count; ++index) {
            uintptr_t address{}, widget_address{};
            uint8_t visible{}, active{};
            if (!engine.Read(found.data + index * sizeof(address), address)) break;
            const auto container = engine.Reference(address);
            if (!engine.IsA(container, "HTUI_BigMapContainer") ||
                !engine.Call(container, visible_, &visible, sizeof(visible)) || !visible ||
                !engine.Member(container, "BigMapWidget", "ObjectProperty", widget_address)) continue;
            const auto widget = engine.Reference(widget_address);
            const auto& check = require_hover ? hovered_ : visible_;
            if (engine.IsA(widget, "HTUI_BigMap") &&
                engine.Call(widget, check, &active, sizeof(active)) && active)
                return {container, widget};
        }
        return {};
    }

    bool MainMap(Engine& engine, Ref widget) const {
        Array text{};
        constexpr wchar_t level[] = L"XL_map_bigworld_test";
        std::array<wchar_t, std::size(level)> value{};
        return engine.Read(widget.address + level_offset_, text) && text.count == static_cast<int32_t>(std::size(level)) &&
               text.capacity >= text.count && engine.Read(text.data, value) && !value.back() &&
               _wcsicmp(value.data(), level) == 0;
    }

    bool GetSubsystem(Engine& engine, Ref pawn, Ref& subsystem) const {
        std::array<uintptr_t, 3> params{pawn.address, subsystem_type_.address, 0};
        if (!engine.Call(subsystem_library_, get_subsystem_, params.data(), sizeof(params))) return false;
        subsystem = engine.Reference(params[2]);
        return true;
    }

    static bool Finite(const auto& vector) {
        return std::ranges::all_of(vector, [](double value) { return std::isfinite(value); });
    }

    bool MapCoordinates(Engine& engine, Ref container, Ref widget, Ref subsystem,
                        const Point& screen, Position& position) const {
        using Geometry = std::array<uint8_t, 56>;
        struct Local { Geometry geometry; Point screen, point; };
        struct Size { Geometry geometry; Point size; };
        static_assert(sizeof(Local)==88 && sizeof(Size)==72);
        alignas(16) Local local{{},screen};
        alignas(16) Size size{};
        if (!engine.Call(widget, geometry_, &local.geometry, sizeof(Geometry))) return false;
        size.geometry=local.geometry;
        if (!engine.Call(slate_, local_size_, &size, sizeof(size))) return false;
        const auto widget_size = size.size;
        if (!engine.Call(slate_, to_local_, &local, sizeof(local)) ||
            !engine.Call(container, geometry_, &size.geometry, sizeof(Geometry)) ||
            !engine.Call(slate_, local_size_, &size, sizeof(size))) return false;
        const auto point = local.point;
        const auto viewport = size.size;
        if (!Finite(point) || !Finite(widget_size) || !Finite(viewport) || viewport[0] < 1 || viewport[1] < 1 ||
            point[0] < 0 || point[1] < 0 || point[0] >= widget_size[0] || point[1] >= widget_size[1]) return false;

        uintptr_t context{}, vtable{}, data_getter{}, extent_getter{}, center_getter{};
        NameId floor_area{};
        int32_t floor{};
        if (!engine.Read(widget.address + context_offset_, context) || !context ||
            !engine.Read(widget.address + floor_area_offset_, floor_area) ||
            !engine.Read(widget.address + floor_offset_, floor) ||
            !engine.Read(widget.address, vtable) ||
            !engine.Read(vtable + data_slot_, data_getter) || data_getter != reinterpret_cast<uintptr_t>(map_data_) ||
            !engine.Read(vtable + extent_slot_, extent_getter) || extent_getter != reinterpret_cast<uintptr_t>(map_extent_) ||
            !engine.Read(vtable + center_slot_, center_getter) || center_getter != reinterpret_cast<uintptr_t>(map_center_))
            return false;

        position.fill(std::numeric_limits<double>::quiet_NaN());
        return Convert(engine, widget.address, subsystem.address, context, floor_area, floor, point, viewport, position) &&
               Finite(position) && position != Position{} &&
               std::ranges::all_of(position, [](double value) { return std::abs(value) < 10'000'000.; });
    }

private:
    using ReadMapData = uintptr_t(ANOMALY_CALL*)(uintptr_t);
    using ReadVector = Position*(ANOMALY_CALL*)(uintptr_t, Position*);
    using MapToWorld = Position*(ANOMALY_CALL*)(uintptr_t, Position*, uintptr_t, const NameId*,
                                              int32_t, const Point*, const Point*, const Position*,
                                              const Position*, const Position*);
    bool Convert(Engine& engine, uintptr_t widget, uintptr_t subsystem, uintptr_t context, const NameId& floor_area,
                 int32_t floor, const Point& point, const Point& viewport, Position& position) const noexcept {
        __try {
            Position bounds{}, center{}, extent{};
            const auto data = map_data_(widget);
            // These inputs follow the game's map click handler, including its tile center and zoom extent.
            if (!data || !engine.Read(data + bounds_offset_, bounds) || !Finite(bounds) ||
                map_center_(widget, &center) != &center || !Finite(center) ||
                map_extent_(widget, &extent) != &extent || !Finite(extent) || extent[0] <= 0 || extent[1] <= 0)
                return false;
            return convert_(subsystem, &position, context, &floor_area, floor, &point, &viewport,
                            &bounds, &center, &extent) == &position;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    Bound geometry_, to_local_, local_size_, get_subsystem_;
    Bound find_map_, mouse_position_, visible_, hovered_;
    Ref slate_, subsystem_library_, subsystem_type_;
    Ref widget_library_, layout_library_, container_class_;
    MapToWorld convert_{};
    ReadMapData map_data_{};
    ReadVector map_extent_{}, map_center_{};
    bool layout_valid_{};
    uint32_t level_offset_{}, context_offset_{}, floor_area_offset_{}, floor_offset_{}, bounds_offset_{};
    uint32_t data_slot_{}, extent_slot_{}, center_slot_{};
};
}
