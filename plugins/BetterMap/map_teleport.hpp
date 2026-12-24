#pragma once
#include "map_api.hpp"
#include <anomaly/plugin_world_map.hpp>
#include <atomic>
#include <chrono>
#include <optional>
#include <utility>

namespace collectible_map {
enum class TeleportStatus { Waiting, Ready, Unavailable, OutOfScene, InvalidPoint, Loading, NoGround, Rejected, Submitted };

class MapTeleport {
    using MapProjection = anomaly::plugins::nte::MapProjection;
    using Clock = std::chrono::steady_clock;
    using Point = MapProjection::Point;
    struct Click {
        uintptr_t container, widget;
        Point screen;
        Clock::time_point time;
    };
    struct MousePress { POINT start; bool moved{}; };
    struct Target {
        AnomalyGenerationHandleV1 world, player, pawn;
        Position position, origin;
        Clock::time_point deadline, next_trace;
    };

public:
    std::atomic<bool> enabled{};
    std::atomic<bool> pick_once{};
    std::atomic<bool> cancel_pending{};
    std::atomic<TeleportStatus> status{TeleportStatus::Waiting};

    void RequestAtCursor() noexcept {
        if (enabled.load() && Foreground()) hotkey_time_ = GetTickCount64();
    }

    void Resolve(const anomaly::sdk::Host& host, Engine& engine, const anomaly::sdk::Profile& profile) {
        projection_.Resolve(host, engine, profile);
    }

    AnomalyStatusV1 Detach() noexcept {
        pick_once = false;
        cancel_pending = false;
        ClearTarget();
        if (subscription_.id) {
            const auto result = events_->unsubscribe(events_->user, subscription_);
            if (!anomaly::sdk::Succeeded(result) && result.code != ANOMALY_STATUS_V1_NOT_FOUND) return result;
            subscription_ = {};
        }
        pending_.reset();
        hotkey_time_ = 0;
        mouse_press_.reset();
        input_ready_ = false;
        left_down_ = false;
        retry_at_ = {};
        next_teleport_ = {};
        status = TeleportStatus::Waiting;
        return anomaly::sdk::Ok();
    }

    void Update(const anomaly::sdk::Host& host, Engine& engine, const AnomalyUe5FrameworkServiceV1* framework,
                const AnomalyUe5WorldServiceV1* worlds, const AnomalyNtePlayerServiceV1* players,
                Clock::time_point now) noexcept {
        try { Tick(host, engine, framework, worlds, players, now); }
        catch (...) {
            ClearTarget();
            pending_.reset();
            status = TeleportStatus::Unavailable;
        }
    }

private:
    void Tick(const anomaly::sdk::Host& host, Engine& engine, const AnomalyUe5FrameworkServiceV1* framework,
              const AnomalyUe5WorldServiceV1* worlds, const AnomalyNtePlayerServiceV1* players,
              Clock::time_point now) {
        if (!checked_) {
            checked_ = true;
            binding_ready_ = Bind(host, engine, players);
            if (engine.core && engine.core->log) {
                const auto message = binding_ready_ ? "Collectible Map: click teleport interfaces validated"
                                                    : "Collectible Map: click teleport interfaces unavailable";
                engine.core->log(engine.core->user, ANOMALY_CORE_LOG_LEVEL_V1_INFO, anomaly::sdk::StringView(message));
                if (binding_ready_ && projection_.FindMapAvailable())
                    engine.core->log(engine.core->user, ANOMALY_CORE_LOG_LEVEL_V1_INFO,
                                     anomaly::sdk::StringView("Collectible Map: direct map input interfaces validated"));
                if (binding_ready_ && hold_api_.engage && hold_api_.release && hold_api_.snapshot &&
                    teleport_->struct_size >= sizeof(*teleport_) && teleport_->preload && teleport_->cancel_preload)
                    engine.core->log(engine.core->user, ANOMALY_CORE_LOG_LEVEL_V1_INFO,
                                     anomaly::sdk::StringView("Collectible Map: destination preload available"));
            }
        }
        if (!enabled.load()) {
            if (subscription_.id || retry_at_ != Clock::time_point{}) static_cast<void>(Detach());
            return;
        }
        if (!input_ready_ && !subscription_.id) {
            if (now < retry_at_) return;
            retry_at_ = now + std::chrono::seconds(2);
            if (!binding_ready_) binding_ready_ = Bind(host, engine, players);
            framework_ = framework;
            events_ = engine.events;
            const bool observing = binding_ready_ &&
                anomaly::sdk::Succeeded(events_->subscribe(events_->user, Observe, this, &subscription_));
            input_ready_ = binding_ready_ && projection_.FindMapAvailable();
            status = observing || input_ready_ ? TeleportStatus::Ready : TeleportStatus::Unavailable;
            if (input_ready_ && engine.core && engine.core->log)
                engine.core->log(engine.core->user, ANOMALY_CORE_LOG_LEVEL_V1_INFO,
                                 anomaly::sdk::StringView("Collectible Map: direct map mouse input ready"));
        }
        const bool map_mouse_click = input_ready_ && PollMouse();
        const auto hotkey_time = hotkey_time_.exchange(0);
        const bool map_hotkey = hotkey_time && GetTickCount64() - hotkey_time <= 300 && Foreground();
        if (target_) {
            pending_.reset();
            if (cancel_pending.exchange(false)) {
                ClearTarget();
                status = TeleportStatus::Ready;
                return;
            }
            ContinueTarget(engine, players, now);
            return;
        }
        cancel_pending = false;
        if (now < next_teleport_) {
            pending_.reset();
            return;
        }
        if (!pending_ && (map_mouse_click || map_hotkey) && input_ready_) {
            pending_ = ReadHoveredMap(engine, players, now);
            if (!pending_) {
                Finish(engine, TeleportStatus::OutOfScene, now);
                return;
            }
        }
        if (map_hotkey && !input_ready_ && !pending_) {
            Finish(engine, TeleportStatus::Unavailable, now);
            return;
        }
        if (!pending_) return;
        const auto click = *pending_;
        pending_.reset();
        if (now - click.time > std::chrono::milliseconds(500)) return;
        pick_once = false;
        next_teleport_ = now + std::chrono::milliseconds(250);
        Finish(engine, RunClick(engine, worlds, players, click, now), now);
    }

    void Finish(Engine& engine, TeleportStatus result, Clock::time_point now) {
        status = result;
        if (result == TeleportStatus::Submitted) next_teleport_ = now + std::chrono::seconds(3);
        if (!engine.core || !engine.core->log) return;
        constexpr std::array messages{"waiting", "ready", "interface unavailable", "outside main map",
                                      "coordinate conversion failed", "loading destination",
                                      "no ground confirmed", "request rejected", "request accepted"};
        const auto message = std::string("Collectible Map: click teleport ") + messages[static_cast<size_t>(result)];
        engine.core->log(engine.core->user, ANOMALY_CORE_LOG_LEVEL_V1_INFO, anomaly::sdk::StringView(message));
    }

    static bool Foreground() {
        DWORD pid{};
        GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        return pid == GetCurrentProcessId();
    }

    bool PollMouse() {
        const bool pressed = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        const bool was_pressed = std::exchange(left_down_, pressed);
        const bool start_click = pressed && !was_pressed &&
            (pick_once.load() || (GetAsyncKeyState(VK_CONTROL) & 0x8000));
        if (!start_click && !mouse_press_) return false;
        if (!Foreground()) {
            mouse_press_.reset();
            return false;
        }
        POINT cursor{};
        if (!GetCursorPos(&cursor)) {
            mouse_press_.reset();
            return false;
        }
        if (start_click) mouse_press_ = MousePress{cursor};
        if (!mouse_press_) return false;
        const auto& start = mouse_press_->start;
        if (std::abs(cursor.x - start.x) > 6 || std::abs(cursor.y - start.y) > 6)
            mouse_press_->moved = true;
        if (pressed) return false;
        const bool click = !mouse_press_->moved;
        mouse_press_.reset();
        return click;
    }

    std::optional<Click> ReadHoveredMap(Engine& engine, const AnomalyNtePlayerServiceV1* players,
                                        Clock::time_point now) const {
        AnomalyGenerationHandleV1 controller_handle{};
        if (!anomaly::sdk::Succeeded(players->get_object_handles(players->user, nullptr, &controller_handle)))
            return {};
        const auto controller = engine.Resolve(controller_handle);
        Point screen{};
        if (!controller || !projection_.MousePosition(engine, screen)) return {};
        const auto map = projection_.FindMap(engine, controller, true);
        if (!map.widget) return {};
        return Click{map.container.address, map.widget.address, screen, now};
    }

    static void ANOMALY_CALL Observe(void* user, uintptr_t object, uintptr_t function, void* parameters) noexcept {
        auto& self = *static_cast<MapTeleport*>(user);
        if (!function || (function != self.click_.function.address && function != self.icon_click_.function.address) ||
            !parameters || !self.enabled.load() ||
            !self.framework_->is_game_thread(self.framework_->user) || !Foreground() ||
            (!self.pick_once.load() && !(GetAsyncKeyState(VK_CONTROL) & 0x8000))) return;

        struct ClickParams { uintptr_t widget; Point screen; } input{};
        std::memcpy(&input, parameters, sizeof(input));
        if (!input.widget || !MapProjection::Finite(input.screen)) return;
        self.pending_ = Click{object, input.widget, input.screen, Clock::now()};
    }

    static bool SameHandle(AnomalyGenerationHandleV1 a, AnomalyGenerationHandleV1 b) {
        return a.id != 0 && a.id == b.id && a.generation == b.generation;
    }

    bool Bind(const anomaly::sdk::Host& host, Engine& engine, const AnomalyNtePlayerServiceV1* players) {
        if (!projection_.Available() ||
            !engine.events || !engine.events->subscribe || !engine.events->unsubscribe) return false;
        session_ = host.Query<AnomalyNteSessionServiceV1>(ANOMALY_NTE_SESSION_SERVICE_V1_ID).get();
        teleport_ = host.Query<AnomalyNtePlayerTeleportServiceV1>(ANOMALY_NTE_PLAYER_TELEPORT_SERVICE_V1_ID).get();
        const auto hold = host.Query<AnomalyNtePlayerHoldServiceV1>(ANOMALY_NTE_PLAYER_HOLD_SERVICE_V1_ID);
        if (hold && hold->struct_size >= sizeof(*hold.get()) && hold->engage && hold->release && hold->snapshot)
            hold_api_ = *hold.get();
        else
            hold_api_ = {sizeof(hold_api_), 1, players->user,
                         players->hold_engage, players->hold_release, players->hold_snapshot};
        if (!session_ || session_->struct_size < sizeof(*session_) || !session_->snapshot ||
            !teleport_ || teleport_->struct_size < offsetof(AnomalyNtePlayerTeleportServiceV1, preload) ||
            !teleport_->teleport) return false;
        const auto map_click = [&](const char* name) {
            return engine.Bind("HTGame", "HTUI_BigMapContainer_Base", name, 4, 48,
                {{"MiniMapWidget", 0, 8, "ObjectProperty"}, {"InScreenPosition", 8, 16, "StructProperty"},
                 {"ClickedIconObject", 24, 8, "ObjectProperty"}, {"ClickedIcons", 32, 16, "ArrayProperty"}});
        };
        click_ = map_click("OnClickBigMap");
        icon_click_ = map_click("OnClickBigMapObject");
        if (!projection_.Bind(engine)) return false;
        ground_trace_ = engine.Bind("Engine", "KismetSystemLibrary", "LineTraceSingleForObjects", 13, 409,
            {{"WorldContextObject", 0, 8, "ObjectProperty"}, {"Start", 8, 24, "StructProperty"},
             {"End", 32, 24, "StructProperty"}, {"ObjectTypes", 56, 16, "ArrayProperty"},
             {"ActorsToIgnore", 80, 16, "ArrayProperty"}, {"OutHit", 104, 264, "StructProperty"},
             {"bIgnoreSelf", 368, 1, "BoolProperty"}, {"ReturnValue", 408, 1, "BoolProperty"}});
        capsule_height_ = engine.Bind("Engine", "CapsuleComponent", "GetScaledCapsuleHalfHeight", 1, 4,
            {{"ReturnValue", 0, 4, "FloatProperty"}});
        system_library_ = engine.Find("/Script/Engine.Default__KismetSystemLibrary");
        const auto hit = engine.Find("/Script/Engine.HitResult");
        if ((!click_.function && !icon_click_.function && !projection_.FindMapAvailable()) ||
            !ground_trace_.function || !capsule_height_.function || !system_library_ || !hit ||
            engine.Field(hit.address, "ImpactPoint", 24, "StructProperty") != 40 ||
            engine.Field(hit.address, "ImpactNormal", 24, "StructProperty") != 88 ||
            engine.Field(hit.address, "bStartPenetrating", 1, "BoolProperty") != 173 ||
            engine.Field(hit.address, "bBlockingHit", 1, "BoolProperty") != 173) return false;

        return true;
    }

    bool Ground(Engine& engine, Ref pawn, Position& position) const {
        constexpr double trace_height = 30'000.;
        constexpr size_t hit_offset = 104;
        constexpr std::array<uint8_t, 1> object_types{0}; // WorldStatic
        alignas(16) std::array<uint8_t, 416> params{};
        Write(params, 0, pawn.address);
        Write(params, 8, Position{position[0], position[1], position[2] + trace_height});
        Write(params, 32, Position{position[0], position[1], position[2] - trace_height});
        Write(params, 56, Borrow(std::span<const uint8_t>(object_types)));
        Write(params, 368, uint8_t{1});
        if (!engine.Call(system_library_, ground_trace_, params.data(), ground_trace_.size) ||
            !params[408] || (params[hit_offset + 173] & 3) != 1) return false;
        const auto impact = Read<Position>(params, hit_offset + 40);
        const auto normal = Read<Position>(params, hit_offset + 88);
        if (!MapProjection::Finite(impact) || !MapProjection::Finite(normal) || normal[2] < .7 ||
            std::abs(impact[0] - position[0]) > 1 || std::abs(impact[1] - position[1]) > 1 ||
            std::abs(impact[2] - position[2]) > trace_height) return false;
        uintptr_t capsule_address{};
        float half_height{};
        if (!engine.Member(pawn, "CapsuleComponent", "ObjectProperty", capsule_address)) return false;
        const auto capsule = engine.Reference(capsule_address);
        if (!engine.IsA(capsule, "CapsuleComponent") ||
            !engine.Call(capsule, capsule_height_, &half_height, sizeof(half_height)) ||
            !std::isfinite(half_height) || half_height < 1.f || half_height > 300.f) return false;
        position[2] = impact[2] + half_height + 5.;
        return true;
    }

    TeleportStatus RunClick(Engine& engine, const AnomalyUe5WorldServiceV1* worlds,
                            const AnomalyNtePlayerServiceV1* players, const Click& click, Clock::time_point now) {
        using anomaly::sdk::Succeeded;
        if (!Foreground() || !worlds->current || !worlds->snapshot || !players->snapshot)
            return TeleportStatus::OutOfScene;
        AnomalyNteSessionSnapshotV1 session{sizeof(session)};
        AnomalyNtePlayerSnapshotV1 player{sizeof(player)};
        AnomalyGenerationHandleV1 world{}, pawn_handle{};
        AnomalyUe5WorldSnapshotV1 world_info{sizeof(world_info)};
        if (!Succeeded(session_->snapshot(session_->user, &session)) ||
            session.state != ANOMALY_NTE_SESSION_V1_WORLD_READY ||
            !Succeeded(worlds->current(worlds->user, &world)) || !SameHandle(world, session.world) ||
            !Succeeded(worlds->snapshot(worlds->user, world, &world_info)) ||
            !MainWorld(engine, world_info.name_id) ||
            !Succeeded(players->snapshot(players->user, &player)) || !player.handle.id ||
            (player.flags & (ANOMALY_NTE_SNAPSHOT_V1_VALID | ANOMALY_NTE_SNAPSHOT_V1_STALE)) != ANOMALY_NTE_SNAPSHOT_V1_VALID ||
            !Succeeded(players->get_object_handles(players->user, &pawn_handle, nullptr))) return TeleportStatus::OutOfScene;
        const auto pawn = engine.Resolve(pawn_handle);
        const auto container = engine.Reference(click.container);
        const auto widget = engine.Reference(click.widget);
        uintptr_t current_widget{};
        if (!pawn || !engine.IsA(container, "HTUI_BigMapContainer") || !engine.IsA(widget, "HTUI_BigMap") ||
            !engine.Member(container, "BigMapWidget", "ObjectProperty", current_widget) || current_widget != widget.address ||
            !projection_.MainMap(engine, widget)) return TeleportStatus::OutOfScene;

        Ref subsystem;
        if (!projection_.GetSubsystem(engine, pawn, subsystem)) return TeleportStatus::Unavailable;
        Position position{};
        if (!engine.IsA(subsystem, "HTMiniMapSubsystem") ||
            !projection_.MapCoordinates(engine, container, widget, subsystem, click.screen, position)) return TeleportStatus::InvalidPoint;
        if (Ground(engine, pawn, position)) return Submit(session.world, player.handle, position);
        return Preload(session.world, player, pawn_handle, position, now);
    }

    TeleportStatus Submit(AnomalyGenerationHandleV1 world, AnomalyGenerationHandleV1 player,
                          const Position& position) const {
        if (!enabled.load()) return TeleportStatus::Waiting;
        AnomalyNtePlayerTeleportRequestV1 request{sizeof(request), 0, world, player,
            {position[0], position[1], position[2]}};
        return anomaly::sdk::Succeeded(teleport_->teleport(teleport_->user, &request))
            ? TeleportStatus::Submitted : TeleportStatus::Rejected;
    }

    TeleportStatus Preload(AnomalyGenerationHandleV1 world, const AnomalyNtePlayerSnapshotV1& player,
                            AnomalyGenerationHandleV1 pawn, const Position& position, Clock::time_point now) {
        using anomaly::sdk::Succeeded;
        if (!enabled.load() || teleport_->struct_size < sizeof(*teleport_) ||
            !teleport_->preload || !teleport_->cancel_preload) return TeleportStatus::NoGround;
        if (!hold_api_.engage || !hold_api_.release || !hold_api_.snapshot) return TeleportStatus::NoGround;
        AnomalyNtePlayerHoldSnapshotV1 hold{sizeof(hold)};
        if (!Succeeded(hold_api_.snapshot(hold_api_.user, &hold)) || (hold.flags & ANOMALY_NTE_PLAYER_HOLD_V1_HELD) ||
            !Succeeded(hold_api_.engage(hold_api_.user))) return TeleportStatus::NoGround;

        constexpr auto duration = std::chrono::milliseconds(3500);
        AnomalyNtePlayerTeleportPreloadRequestV1 preload{sizeof(preload), 0,
            {position[0], position[1], position[2]}, static_cast<uint32_t>(duration.count()), 0};
        if (!Succeeded(teleport_->preload(teleport_->user, &preload))) {
            static_cast<void>(hold_api_.release(hold_api_.user));
            return TeleportStatus::NoGround;
        }
        target_ = Target{world, player.handle, pawn, position, {player.position[0], player.position[1], player.position[2]},
                         now + duration, now + std::chrono::milliseconds(250)};
        return TeleportStatus::Loading;
    }

    void ClearTarget() noexcept {
        if (!target_) return;
        target_.reset();
        static_cast<void>(teleport_->cancel_preload(teleport_->user));
        static_cast<void>(hold_api_.release(hold_api_.user));
    }

    void ContinueTarget(Engine& engine, const AnomalyNtePlayerServiceV1* players, Clock::time_point now) {
        using anomaly::sdk::Succeeded;
        if (now < target_->next_trace) return;
        const auto target = *target_;
        target_->next_trace = now + std::chrono::milliseconds(200);
        AnomalyNteSessionSnapshotV1 session{sizeof(session)};
        AnomalyNtePlayerSnapshotV1 player{sizeof(player)};
        AnomalyGenerationHandleV1 pawn_handle{};
        const bool same_player = Succeeded(session_->snapshot(session_->user, &session)) &&
            session.state == ANOMALY_NTE_SESSION_V1_WORLD_READY && SameHandle(session.world, target.world) &&
            Succeeded(players->snapshot(players->user, &player)) && SameHandle(player.handle, target.player) &&
            (player.flags & (ANOMALY_NTE_SNAPSHOT_V1_VALID | ANOMALY_NTE_SNAPSHOT_V1_STALE)) == ANOMALY_NTE_SNAPSHOT_V1_VALID &&
            Succeeded(players->get_object_handles(players->user, &pawn_handle, nullptr)) &&
            SameHandle(pawn_handle, target.pawn);
        if (!same_player) {
            ClearTarget();
            Finish(engine, TeleportStatus::OutOfScene, now);
            return;
        }
        if (std::hypot(player.position[0] - target.origin[0], player.position[1] - target.origin[1],
                       player.position[2] - target.origin[2]) >= 150.) {
            ClearTarget();
            Finish(engine, TeleportStatus::OutOfScene, now);
            return;
        }
        if (!Foreground()) {
            ClearTarget();
            Finish(engine, TeleportStatus::Ready, now);
            return;
        }
        auto position = target.position;
        const auto pawn = engine.Resolve(pawn_handle);
        if (pawn && Ground(engine, pawn, position)) {
            // The host's arrival hold takes over from the preload hold on success.
            const auto result = Submit(target.world, target.player, position);
            if (result == TeleportStatus::Submitted) target_.reset();
            else ClearTarget();
            Finish(engine, result, now);
        } else if (now >= target.deadline) {
            ClearTarget();
            Finish(engine, TeleportStatus::NoGround, now);
        }
    }

    static bool MainWorld(const Engine& engine, uint32_t name_id) {
        std::array<char, 128> name{};
        size_t size = name.size();
        return engine.names && engine.names->resolve_utf8 &&
            anomaly::sdk::Succeeded(engine.names->resolve_utf8(engine.names->user, name_id, name.data(), &size)) &&
            size < name.size() && _stricmp(name.data(), "XL_map_bigworld_test") == 0;
    }

    const AnomalyUe5FrameworkServiceV1* framework_{};
    const AnomalyUe5ProcessEventServiceV1* events_{};
    const AnomalyNteSessionServiceV1* session_{};
    const AnomalyNtePlayerTeleportServiceV1* teleport_{};
    AnomalyNtePlayerHoldServiceV1 hold_api_{};
    AnomalyGenerationHandleV1 subscription_{};
    MapProjection projection_;
    Bound click_, icon_click_, ground_trace_, capsule_height_;
    Ref system_library_;
    bool checked_{}, binding_ready_{};
    bool input_ready_{}, left_down_{};
    std::optional<Click> pending_;
    std::atomic<uint64_t> hotkey_time_{};
    std::optional<MousePress> mouse_press_;
    std::optional<Target> target_;
    Clock::time_point retry_at_{}, next_teleport_{};
};
}
