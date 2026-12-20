#include <anomaly/sdk/localization.hpp>
#include "capture.hpp"
#include "clouds.hpp"
#include "../common/camera_control.hpp"

namespace teleport_camera {
using namespace anomaly::sdk;

template<class T> const T* Service(const Host& host, const char* id, size_t required = sizeof(T)) {
    const auto* value = host.Query<T>(id).get();
    return value && value->struct_size >= required ? value : nullptr;
}

struct HiddenWidget { SavedObject object; float opacity; };
struct WidgetList {
    std::vector<Ref> widgets;
    double next_scan{};
};
void ANOMALY_CALL DrawHud(void*, const AnomalyUe5AhudFrameV1*) noexcept;

struct Flight {
    Stage stage{Stage::Idle};
    double remaining{}, loading_deadline{};
    SavedObject controller{}, restore{}, camera{}, next{}, anchor{};
    std::uint64_t world{};
    Vector origin{}, destination{}, overhead{};
    bool owns_view{}, closed{}, captured{};
    bool initial_rendering{true}, rendering_paused{};
    int polls{};
    WidgetList transfer, fade;
    std::vector<HiddenWidget> hidden;
    AerialFrame image;

    void Wait(Stage value, double seconds) {
        stage = value;
        remaining = seconds;
    }
};

struct Context {
    explicit Context(const AnomalyHostApiV1* api) : host(api), localizer(api) {}
    Host host;
    Localizer localizer;
    anomaly::plugins::CameraControl camera_control;
    const AnomalyGameLifecycleServiceV1* lifecycle{};
    const AnomalyNtePlayerServiceV1* player{};
    const AnomalyUe5WorldServiceV1* worlds{};
    const AnomalyUe5AhudServiceV1* ahud{};
    Handle cleanup{}, draw_subscription{};
    Game game;
    bool available{}, bound{}, restoring{};
    std::vector<std::uint8_t> cloud_png;
    Detector detector;
    Flight flight;
    std::uint64_t frame{}, last_draw{};
    int width{}, height{};
    double time{};

    void Warn(const std::string& text) const {
        if (game.core && game.core->log)
            game.core->log(game.core->user, ANOMALY_CORE_LOG_LEVEL_V1_WARNING, StringView(text));
    }

    bool BindServices() {
        game.names = Service<AnomalyUe5NamesServiceV1>(host, ANOMALY_UE5_NAMES_SERVICE_V1_ID,
            offsetof(AnomalyUe5NamesServiceV1, resolve_utf8) + sizeof(AnomalyUe5NamesServiceV1::resolve_utf8));
        game.objects = Service<AnomalyUe5ObjectsServiceV1>(host, ANOMALY_UE5_OBJECTS_SERVICE_V1_ID);
        game.events = Service<AnomalyUe5ProcessEventServiceV1>(host, ANOMALY_UE5_PROCESS_EVENT_SERVICE_V1_ID);
        player = Service<AnomalyNtePlayerServiceV1>(host, ANOMALY_NTE_PLAYER_SERVICE_V1_ID);
        worlds = Service<AnomalyUe5WorldServiceV1>(host, ANOMALY_UE5_WORLD_SERVICE_V1_ID);
        if (!game.names || !game.names->resolve_utf8 || !game.objects || !game.objects->generation ||
            !game.objects->snapshot_at || !game.objects->snapshot_by_handle || !game.objects->find_exact ||
            !game.events || !game.events->invoke) return false;
        game.generation = game.objects->generation(game.objects->user);
        if (!game.generation) return false;
        // Cleanup can use the saved controller without a player sample.
        bound = worlds && worlds->current && player && player->snapshot &&
            player->camera_snapshot && player->get_object_handles;
        return bound || restoring;
    }

    void SubscribeHud() {
        if (draw_subscription.id) return;
        ahud = Service<AnomalyUe5AhudServiceV1>(host, ANOMALY_UE5_AHUD_SERVICE_V1_ID);
        Handle handle{};
        if (ahud && ahud->subscribe && ahud->unsubscribe &&
            Succeeded(ahud->subscribe(ahud->user, DrawHud, this, &handle)))
            draw_subscription = handle;
    }

    bool Enumerate(Ref pc, Ref type, WidgetList& cache) {
        Widgets query{pc.address, {}, type.address};
        if (!game.Invoke(game.widget_lib, game.enumerate, query)) return false;
        const auto& list = query.FoundWidgets;
        std::unique_ptr<void, Game::Free> storage(reinterpret_cast<void*>(list.data), game.free_memory);
        if (list.count < 0 || list.count > 64 || list.capacity < list.count) return false;
        cache.widgets.clear();
        for (int i = 0; i < list.count; ++i) {
            Object address{};
            if (!game.Read(list.data + i * sizeof(Object), address)) return false;
            const auto widget = game.Reference(address);
            if (!widget) return false;
            cache.widgets.push_back(widget);
        }
        // Discover newly created widgets periodically, but observe existing
        // widgets each update so deactivation resumes the world immediately.
        cache.next_scan = time + (flight.stage == Stage::Idle ? 0.05 : 0.25);
        return true;
    }

    bool HideWidget(Ref widget) {
        float opacity{};
        if (!game.Invoke(widget, game.get_opacity, opacity)) return false;
        auto& hidden = flight.hidden;
        const auto index = ANOMALY_UE5_OBJECT_HANDLE_INDEX(widget.handle);
        auto saved = std::find_if(hidden.begin(), hidden.end(), [&](const HiddenWidget& item) {
            return ANOMALY_UE5_OBJECT_HANDLE_INDEX(item.object.handle) == index;
        });
        // Remember the first assigned serial even if this widget is already
        // transparent. A later occupant of its slot must not inherit our opacity.
        if (saved != hidden.end() && saved->object.handle.id != widget.handle.id) {
            if (!game.Reconcile(saved->object, widget)) return false;
            if (!saved->object.handle.id) {
                hidden.erase(saved);
                saved = hidden.end();
            }
        }
        if (opacity == 0.f) return true;
        if (saved == hidden.end()) hidden.push_back({game.Save(widget), opacity});
        float zero{};
        return game.Invoke(widget, game.set_opacity, zero);
    }

    // A missing observation is not a close signal. Only a confirmed absence
    // or the flight deadline can end the wait.
    bool WidgetsOfClass(Ref pc, Ref type, bool hide, std::optional<bool>& any_visible) {
        auto& cache = type == game.transfer_class ? flight.transfer : flight.fade;
        const bool scan = time >= cache.next_scan;
        if (scan && !Enumerate(pc, type, cache)) {
            any_visible.reset();
            return true;
        }
        any_visible = false;
        for (const auto& item : cache.widgets) {
            const auto widget = scan ? item : game.Resolve(item.handle);
            bool visible{};
            if (!widget || !game.Invoke(widget, game.visible, visible)) {
                cache.next_scan = 0.;
                any_visible.reset();
                continue;
            }
            if (!visible) continue;
            // Inactive CommonUI widgets can remain in the pool with visible
            // Slate visibility even after the transfer screen has closed.
            if (type == game.transfer_class) {
                bool active{};
                if (!game.Invoke(widget, game.activated, active)) {
                    any_visible.reset();
                    continue;
                }
                if (!active) continue;
            }
            any_visible = true;
            if (!hide) break;
            if (!HideWidget(widget)) return false;
        }
        return true;
    }

    bool HideLoading(Ref pc) {
        std::optional<bool> loading, fade;
        if ((!flight.closed && !WidgetsOfClass(pc, game.transfer_class, true, loading)) ||
            !WidgetsOfClass(pc, game.fade_class, true, fade)) return false;
        if (loading == false || time >= flight.loading_deadline) flight.closed = true;
        return true;
    }

    bool Rendering(Ref context, bool enabled, bool* previous = nullptr) {
        // The engine can assign a serial to a UFunction while the still is up.
        // Reacquire only the viewport interface before resuming.
        if (flight.rendering_paused && enabled) game.BindRendering();
        if (!enabled) flight.rendering_paused = true;
        if (!game.WorldRendering(context, enabled, previous)) return false;
        flight.rendering_paused = !enabled;
        return true;
    }

    bool ResumeWorld(Ref pc) {
        auto context = pc;
        if (!context && player && player->get_object_handles) {
            Handle current{};
            if (Succeeded(player->get_object_handles(player->user, nullptr, &current)))
                context = game.Resolve(current);
        }
        if (!context && !game.Recover(flight.camera, context)) return false;
        if (!game.WorldRendering(context, true)) return false;
        flight.rendering_paused = false;
        return true;
    }

    bool RestoreLoaderPause(Ref pc) {
        // The still must be retired and the original UI visible before the
        // native loader can take its pause back. Never pause a new world.
        auto& f = flight;
        Handle world{};
        if (f.initial_rendering || f.closed || !pc || !worlds || !worlds->current ||
            !Succeeded(worlds->current(worlds->user, &world)) || world.generation != f.world) return true;
        game.BindTransferQuery();
        f.transfer.next_scan = 0.;
        std::optional<bool> loading;
        if (!game.transfer_class || !WidgetsOfClass(pc, game.transfer_class, false, loading) ||
            loading != true) return true;
        return game.WorldRendering(pc, false);
    }

    bool RestoreView(Ref pc) {
        auto& f = flight;
        if (!f.owns_view || !pc) return true;
        // During a blend either end can still be the current target. Leave a
        // third party's replacement alone, including on a delayed cleanup.
        const auto current = game.Actor(pc, game.get_view);
        if (!current) return false;
        if (current.address != f.camera.address && current.address != f.next.address) return true;
        Ref target{};
        if (!game.Recover(f.restore, target)) return false;
        if (!target) target = game.Actor(pc, game.get_pawn);
        if (!target) return false;
        return game.ViewTarget(pc, target, 0.f, 0.f) && game.Actor(pc, game.get_view).address == target.address;
    }

    // Shared by normal landing, interrupted calls, world changes and hot reload.
    // Retain resources whose restoration could not be confirmed.
    bool Restore() {
        detector.Reset();
        camera_control.Release();
        auto& f = flight;
        if (f.stage == Stage::Idle) return true;
        restoring = true;
        if (!bound || game.objects->generation(game.objects->user) != game.generation) {
            bound = false;
            if (!BindServices()) return false;
        }
        Ref pc{};
        const bool known_controller = game.Recover(f.controller, pc);
        if (f.rendering_paused || !f.initial_rendering) game.BindRendering();
        if (f.rendering_paused && !ResumeWorld(pc)) return false;
        game.BindCleanup();
        bool ok = known_controller && RestoreView(pc);
        if (ok) f.owns_view = false;
        for (auto& item : f.hidden) {
            Ref widget{};
            if (!game.Recover(item.object, widget)) { ok = false; continue; }
            if (!widget) continue;
            float opacity = item.opacity;
            float restored{};
            if (!game.Invoke(widget, game.set_opacity, opacity) ||
                !game.Invoke(widget, game.get_opacity, restored) || restored != item.opacity) ok = false;
            else item.object = {};
        }
        if (!f.image.Release(game)) ok = false;
        if (!f.owns_view) {
            if (!game.Destroy(f.next)) ok = false;
            if (!game.Destroy(f.camera)) ok = false;
        }
        if (!game.Destroy(f.anchor)) ok = false;
        if (ok && !RestoreLoaderPause(pc)) return false;
        if (ok) { flight = {}; restoring = false; }
        return ok;
    }

    bool Anchor(Ref pc, Vector position) {
        // The extra streaming source helps load the landing area. The camera
        // still works when the world cannot register a streaming component.
        if (!game.Destroy(flight.anchor)) return false;
        if (!game.source_class || !game.add_component.function) return true;
        Transform pose, identity;
        if (game.TransformAt(position, flight.overhead, pose) && game.TransformAt({}, {}, identity) &&
            game.Spawn(flight.anchor, pc, game.camera_class, pose)) {
            AddComponent add{game.source_class.address, false, {}, identity};
            if (game.Invoke(game.Resolve(flight.anchor.handle), game.add_component, add) && add.ReturnValue) return true;
        }
        Warn(localizer.Format("status.anchor", "Extra streaming source unavailable at {0}. Continuing the flight.",
                              std::array<std::string_view, 1>{game.operation}));
        return game.Destroy(flight.anchor);
    }

    bool Move(Ref pc, Stage stage, Vector position, float duration = 0.55f) {
        Transform pose;
        auto& f = flight;
        if (!game.TransformAt(position, f.overhead, pose) ||
            !game.Spawn(f.next, pc, game.camera_class, pose) ||
            !game.ViewTarget(pc, game.Resolve(f.next.handle), duration, 3.f)) return false;
        const auto manager = game.Child(pc, "PlayerCameraManager", "PlayerCameraManager");
        if (manager) game.Call(manager, game.stop_fade, nullptr, 0);
        f.Wait(stage, stage == Stage::Glide ? 2.3 : 0.8);
        return true;
    }

    bool StartFlight(Ref pc, const View& outgoing, Vector arrival) {
        // The optional HUD endpoint may have been published after plugin start.
        SubscribeHud();
        game.capture_supported = draw_subscription.id && game.BindCapture();
        auto& f = flight;
        f.controller = game.Save(pc);
        f.world = outgoing.world;
        // Allow the initial climb and glide plus up to 30 seconds of loading.
        // Retargets and frames without a HUD must not restart the deadline.
        f.loading_deadline = time + 35.;
        f.restore = game.Save(game.Actor(pc, game.get_view));
        f.origin = f.destination = outgoing.pawn;
        f.overhead = AerialRotation(outgoing.rotation);
        f.stage = Stage::RiseLow;
        Transform pose;
        if (!Anchor(pc, arrival) || !game.TransformAt(outgoing.position, outgoing.rotation, pose) ||
            !game.Spawn(f.camera, pc, game.camera_class, pose)) return false;
        const auto camera = game.Resolve(f.camera.handle);
        const auto lens = game.Child(camera, "CameraComponent", "CameraComponent");
        float fov = outgoing.fov;
        if (!game.Invoke(lens, game.fov, fov) || !game.ViewTarget(pc, camera, 0, 0)) return false;
        f.owns_view = true;
        return Rendering(pc, true, &f.initial_rendering) && HideLoading(pc) &&
            Move(pc, Stage::RiseLow, f.origin.Above(3000.));
    }

    bool Detect(bool& requesting) {
        AnomalyNtePlayerSnapshotV1 pawn{sizeof(pawn)};
        AnomalyNteCameraSnapshotV1 camera{sizeof(camera)};
        if (!Succeeded(player->snapshot(player->user, &pawn)) ||
            !Succeeded(player->camera_snapshot(player->user, &camera)) ||
            !camera.world.generation || pawn.sequence != camera.sequence ||
            pawn.handle.generation != camera.player.generation) return true;
        const auto vector = [](const double* v) { return Vector{v[0], v[1], v[2]}; };
        const View view{vector(pawn.position), vector(camera.position), vector(camera.rotation),
                        camera.horizontal_fov_degrees, camera.world.generation};
        if (!view.pawn.Finite() || !view.position.Finite() || !view.rotation.Finite() ||
            !(view.fov > 0.f && view.fov < 180.f)) return true;
        // A UObject may acquire a serial after login without a registry
        // generation change. Resolve the methods once for each new jump.
        if (detector.Observe(view, time)) {
            flight.transfer = {};
            if (!game.BindGame()) {
                detector.Reset();
                Warn(localizer.Text("status.unavailable", "Teleport Camera could not verify game interfaces. Keeping the standard loading screen."));
                return true;
            }
        }
        if (!detector.Pending()) return true;
        Handle controller{};
        if (!Succeeded(player->get_object_handles(player->user, nullptr, &controller))) return true;
        const auto pc = game.Resolve(controller);
        std::optional<bool> visible;
        if (!pc || !WidgetsOfClass(pc, game.transfer_class, false, visible) || visible != true) return true;
        requesting = true;
        if (!camera_control.Request(anomaly::plugins::CameraPriority::Teleport)) return true;
        const auto departure = detector.Departure();
        detector.Reset();
        return StartFlight(pc, departure, view.pawn);
    }

    bool LiveHover(Ref pc) {
        auto& f = flight;
        if (!Rendering(pc, true) || !f.image.Release(game)) return false;
        Warn(localizer.Text("status.live", "Aerial capture unavailable. Keeping the live view while loading."));
        f.Wait(Stage::Hover, 0.2);
        return true;
    }

    bool CheckArrival(Ref pc) {
        auto& f = flight;
        const auto pawn = game.Actor(pc, game.get_pawn);
        Vector position;
        if (!game.Invoke(pawn, game.location, position) || !position.Finite()) return false;
        // Always fly to the initial destination. Once the player has control
        // again, movement must not keep starting new high-altitude glides.
        if ((!f.closed || f.stage == Stage::RiseHigh) &&
            position.Distance(f.destination) > 800.) {
            f.destination = position;
            f.captured = false;
            if (!Rendering(pc, true) || !f.image.Release(game) || !Anchor(pc, position)) return false;
            return Move(pc, Stage::Glide, position.Above(60000.), 2.f);
        }
        if (f.closed) {
            f.destination = position;
            if (f.stage == Stage::Frozen) {
                if (!Rendering(pc, true)) return false;
                f.Wait(Stage::Resume, 0.15);
            } else {
                f.Wait(Stage::Dissolve, 0.5);
            }
            return true;
        }
        if (++f.polls >= 3 && !f.captured) {
            f.captured = true;
            if (!game.capture_supported || !width || !height || frame - last_draw >= 30 ||
                !f.image.Start(game, pc, f.destination.Above(60000.), f.overhead, width, height))
                return LiveHover(pc);
            f.Wait(Stage::Exposure, 0.4);
        } else {
            f.Wait(f.stage == Stage::Frozen ? Stage::Frozen : Stage::Hover, 0.2);
        }
        return true;
    }

    bool Advance(Ref pc) {
        auto& f = flight;
        // The outgoing view must survive the whole engine blend.
        if (f.next.handle.id) {
            const auto active = game.Actor(pc, game.get_view);
            if (!active || active.address != f.next.address) return false;
            if (!game.Destroy(f.camera)) return false;
            f.camera = std::exchange(f.next, {});
        }
        switch (f.stage) {
        case Stage::RiseLow: return Move(pc, Stage::RiseMiddle, f.origin.Above(15000.));
        case Stage::RiseMiddle: return Move(pc, Stage::RiseHigh, f.origin.Above(60000.));
        case Stage::RiseHigh:
        case Stage::Glide:
        case Stage::Hover:
        case Stage::Frozen: return CheckArrival(pc);
        case Stage::Exposure:
            if (!game.Resolve(f.image.target)) return LiveHover(pc);
            f.image.PrepareClouds(game, pc, game.Resolve(f.camera.handle), cloud_png);
            f.Wait(Stage::Cover, 0.45);
            return true;
        case Stage::Cover:
            // Never suspend the world unless HUD has actually drawn the opaque still.
            // At low frame rates the capped fade may outlast the exposure delay.
            if (!f.image.last_opaque && frame - last_draw <= 1) return true;
            if (!f.image.last_opaque || frame - f.image.last_opaque > 1 || !f.image.Freeze(game) ||
                !Rendering(pc, false)) return LiveHover(pc);
            f.Wait(Stage::Frozen, 0.2);
            return true;
        case Stage::Resume:
            f.Wait(Stage::Dissolve, 0.5);
            return true;
        case Stage::Dissolve:
            // The cloud layer finishes fading during the first dive.
            if (!f.image.ReleaseTarget(game)) return false;
            return Move(pc, Stage::DiveMiddle, f.destination.Above(15000.));
        case Stage::DiveMiddle: return Move(pc, Stage::DiveLow, f.destination.Above(3000.));
        case Stage::DiveLow: {
            const auto pawn = game.Actor(pc, game.get_pawn);
            if (!game.ViewTarget(pc, pawn, 0.8f, 2.f)) return false;
            f.restore = game.Save(pawn);
            f.Wait(Stage::Return, 1.);
            return true;
        }
        case Stage::Return:
            if (!Restore()) return false;
            if (game.core->log)
                game.core->log(game.core->user, ANOMALY_CORE_LOG_LEVEL_V1_INFO,
                    StringView(localizer.Text("status.landed", "Teleport Camera returned the view to the player.")));
            return true;
        default: return false;
        }
    }

    bool Tick(double dt) {
        ++frame;
        time += dt;
        if (restoring) {
            Restore();
            return true;
        }
        if (!bound) {
            if (frame % 60 != 1 || !BindServices()) return true;
        }
        if (game.objects->generation(game.objects->user) != game.generation) {
            bound = false;
            return Restore();
        }
        auto& f = flight;
        if (f.stage == Stage::Idle) {
            bool requesting = false;
            const bool ok = Detect(requesting);
            if (!requesting) camera_control.Release();
            return ok;
        }
        if (!camera_control.Request(anomaly::plugins::CameraPriority::Teleport)) return Restore();
        Handle world{};
        const auto pc = game.Resolve(f.controller.handle);
        if (!pc || !Succeeded(worlds->current(worlds->user, &world)) || world.generation != f.world)
            return Restore();
        if (!HideLoading(pc)) return false;
        if (f.closed && (f.stage == Stage::Hover || f.stage == Stage::Exposure ||
                         f.stage == Stage::Cover || f.stage == Stage::Frozen))
            return CheckArrival(pc);
        if (f.stage != Stage::Frozen && !Rendering(pc, true)) return false;
        if ((f.image.target.id && f.image.failed) || (f.stage == Stage::Frozen && frame - f.image.last_opaque > 1))
            return LiveHover(pc);
        if (f.stage == Stage::Cover || f.stage == Stage::Frozen || f.stage == Stage::Resume)
            f.image.Fade(dt, true);
        if (f.stage == Stage::Dissolve || f.stage == Stage::DiveMiddle)
            f.image.Fade(dt, false);
        f.remaining -= dt;
        return f.remaining > 1.e-6 || Advance(pc);
    }
};

void ANOMALY_CALL DrawHud(void* user, const AnomalyUe5AhudFrameV1* frame) noexcept {
    auto& c = *static_cast<Context*>(user);
    if (!frame || frame->struct_size < sizeof(*frame) || !frame->viewport_width || !frame->viewport_height) return;
    c.width = static_cast<int>(frame->viewport_width);
    c.height = static_cast<int>(frame->viewport_height);
    c.last_draw = c.frame;
    auto& image = c.flight.image;
    if ((image.still <= 0.002f && image.clouds <= 0.002f) || image.failed) return;
    try {
        const auto hud = c.game.Child(c.game.Resolve(c.flight.controller.handle), "MyHUD", "HUD");
        image.failed = !image.Draw(c.game, hud, c.width, c.height, c.time, c.frame);
    } catch (...) { image.failed = true; }
}

AnomalyStatusV1 ANOMALY_CALL Cleanup(void* user) noexcept {
    try {
        if (static_cast<Context*>(user)->Restore()) return Ok();
    } catch (...) {}
    return {ANOMALY_STATUS_V1_FAILED};
}

void ANOMALY_CALL Update(void* user, double dt) noexcept {
    auto& c = *static_cast<Context*>(user);
    if (!c.available) return;
    try {
        if (c.Tick(dt)) return;
        c.Warn(c.localizer.Format("status.interrupted", "Teleport Camera stopped at {0}. Restoring the game view.",
                                  std::array<std::string_view, 1>{c.game.operation}));
    } catch (...) {}
    if (!Succeeded(Cleanup(user))) c.restoring = true;
}

AnomalyStatusV1 ANOMALY_CALL Load(const AnomalyHostApiV1* api, void** output) noexcept {
    if (!api || !output) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    *output = nullptr;
    try {
        auto c = std::make_unique<Context>(api);
        c->game.core = Service<AnomalyCoreServiceV1>(c->host, ANOMALY_CORE_SERVICE_V1_ID);
        c->lifecycle = Service<AnomalyGameLifecycleServiceV1>(c->host, ANOMALY_GAME_LIFECYCLE_SERVICE_V1_ID);
        if (!c->camera_control.Initialize(api) || !c->game.core || !c->lifecycle || !c->lifecycle->register_stop_cleanup ||
            !c->lifecycle->unregister_stop_cleanup) return {ANOMALY_STATUS_V1_UNAVAILABLE};
        const auto profile = LoadProfile(c->host, "compatibility.profile.json",
            {"nte", "HTGame.exe", ".text", "teleport-camera-v1"});
        if (!profile) return {ANOMALY_STATUS_V1_UNAVAILABLE};
        c->available = c->game.ResolveProfile(api, profile.value());
        if (c->available) c->cloud_png = CloudTexture();
        else c->Warn(c->localizer.Text("status.unavailable", "Teleport Camera could not verify game interfaces. Keeping the standard loading screen."));
        *output = c.release();
        return Ok();
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED}; }
}

AnomalyStatusV1 ANOMALY_CALL Start(void* user) noexcept {
    try {
        auto& c = *static_cast<Context*>(user);
        const auto registered = c.lifecycle->register_stop_cleanup(c.lifecycle->user, Cleanup, user, &c.cleanup);
        if (!Succeeded(registered)) return registered;
        if (c.available) c.SubscribeHud();
        return Ok();
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED}; }
}

AnomalyStatusV1 ANOMALY_CALL Stop(void* user, std::uint32_t) noexcept {
    auto& c = *static_cast<Context*>(user);
    if (!c.draw_subscription.id) return Ok();
    const auto status = c.ahud->unsubscribe(c.ahud->user, c.draw_subscription);
    return status.code == ANOMALY_STATUS_V1_NOT_FOUND ? Ok() : status;
}

void ANOMALY_CALL Unload(void* user) noexcept {
    std::unique_ptr<Context> c(static_cast<Context*>(user));
    if (c && c->cleanup.id) c->lifecycle->unregister_stop_cleanup(c->lifecycle->user, c->cleanup);
}
} // namespace teleport_camera

ANOMALY_SDK_EXPORT AnomalyStatusV1 ANOMALY_CALL AnomalyPluginEntryV1(AnomalyPluginDescriptorV1* out) {
    using namespace teleport_camera;
    if (!out || out->struct_size < sizeof(*out)) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    *out = {sizeof(*out), ANOMALY_PLUGIN_API_V1_MAJOR, ANOMALY_PLUGIN_API_V1_MINOR,
        StringView("anomaly.teleport-camera"), StringView("Teleport Camera"), StringView("Anomaly"),
        StringView("1.0.0"), Load, Start, Stop, Unload, Update};
    return Ok();
}
