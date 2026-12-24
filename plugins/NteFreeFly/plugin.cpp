#include "character.hpp"
#include "preferences.hpp"
#include "input_gate.hpp"
#include "frame.hpp"
#include "performance.hpp"
#include <anomaly/sdk/localization.hpp>
#include <atomic>
#include <chrono>
#include <memory>

namespace character_flight {
using namespace anomaly::sdk;
constexpr auto Id="mou-mou-sama.nte-free-fly";
constexpr auto Version="1.7.1";
bool Same(AnomalyGenerationHandleV1 a,AnomalyGenerationHandleV1 b) {return a.id && a.id==b.id && a.generation==b.generation;}
bool Key(const AnomalyInputSnapshotV1& input,unsigned vk) {return (input.keys[vk/8]&(1u<<(vk%8)))!=0;}
bool Focused() {DWORD pid{};GetWindowThreadProcessId(GetForegroundWindow(),&pid);return pid==GetCurrentProcessId();}
struct Display {Status status{Status::Off};Vector position{};bool active{};};
struct Context {
    explicit Context(const AnomalyHostApiV1* api):api(api),host(api),localizer(api),flight(access),hotkey(this,Toggle){}
    const AnomalyHostApiV1* api;
    Host host;
    Localizer localizer;
    CharacterAccess access;
    FlightState<CharacterAccess> flight;
    InputGate action_input;
    SmoothMotion motion;
    StatusInterval driving_check;
    FrameTiming moving_timing,hover_timing;
    const AnomalyHookServiceV1* hooks{};
    FlightHotkey hotkey;
    SettingsStore store;
    const AnomalyInputServiceV1* input{};
    const AnomalyWindowServiceV1* windows{};
    const AnomalyGameLifecycleServiceV1* lifecycle{};
    const AnomalyUe5FrameworkServiceV1* framework{};
    const AnomalyNtePlayerServiceV1* player{};
    const AnomalyNteSessionServiceV1* session{};
    AnomalyGenerationHandleV1 window{},world{},cleanup{};
    Ref flight_input;
    Vector anchor{};
    bool anchored{};
    std::atomic<int> speed{DefaultSpeed};
    std::atomic<bool> noclip{true},pitch{true},stopping{};
    std::atomic<int> request{};
    Status status{Status::Off};
    std::mutex mutex;
    Display display;
    static void Toggle(void* raw) noexcept {static_cast<Context*>(raw)->request=2;}
    void Publish(Vector position={}) {std::scoped_lock lock(mutex);display={status,position,flight.Enabled()};}
    void End(Status why,bool keep_enabled=false) {
        const bool owned=flight.Owned();
        const auto saved=owned ? std::optional<SavedState>(*flight.Saved()) : std::nullopt;
        // A manual off request can arrive before Update notices the new pawn.
        // Apply the same collision handover rule on every restoration path.
        if (saved && !saved->inactive_capsule && player && player->get_object_handles) {
            AnomalyGenerationHandleV1 pawn{},controller{};
            if (Succeeded(player->get_object_handles(player->user,&pawn,&controller))) {
                const auto current=access.engine.Resolve(pawn);
                if (current && !(current==saved->pawn)) flight.RetirePawn();
            }
        }
        action_input.Release();
        status=(keep_enabled ? flight.Suspend() : flight.End()) ? why : Status::Restoring;
        motion.Reset();driving_check.Reset();
        if (!keep_enabled) world={};
        if (!flight.Owned()) {
            flight_input={};anchored=false;
            if (owned && access.engine.core && access.engine.core->log) {
                const auto counts=action_input.Counts();
                const auto message="CharacterFlight: restored; suppressed input_jump="+std::to_string(counts[0])+" sprint="+
                    std::to_string(counts[1])+" player_jump="+std::to_string(counts[2])+" shift_key="+std::to_string(counts[3]);
                access.engine.core->log(access.engine.core->user,ANOMALY_CORE_LOG_LEVEL_V1_INFO,StringView(message));
                if (moving_timing.frames || hover_timing.frames) {
                    const auto timings="CharacterFlight performance: "+moving_timing.Text("moving")+"; "+hover_timing.Text("hover");
                    access.engine.core->log(access.engine.core->user,ANOMALY_CORE_LOG_LEVEL_V1_INFO,StringView(timings));
                }
            }
        }
    }
    Settings Current() const {return {speed.load(),hotkey.Current(),noclip.load(),pitch.load()};}
};
struct FrameMeasurement {
    Context& context;
    bool active,moving{};
    uint64_t events,event_time;
    std::chrono::steady_clock::time_point start{std::chrono::steady_clock::now()};
    explicit FrameMeasurement(Context& ctx):context(ctx),active(ctx.flight.Active()),events(ctx.access.engine.event_calls),event_time(ctx.access.engine.event_nanoseconds){}
    ~FrameMeasurement() {
        if (!active || !context.flight.Active()) return;
        (moving ? context.moving_timing : context.hover_timing).Add(
            uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-start).count()),
            context.access.engine.event_calls-events,context.access.engine.event_nanoseconds-event_time);
    }
};
template<class T> const T* Service(const Host& host,const char* id) {
    const auto value=host.Query<T>(id).get();return value && value->struct_size>=sizeof(T) ? value : nullptr;
}
AnomalyStatusV1 ANOMALY_CALL Load(const AnomalyHostApiV1* api,void** out) noexcept {
    if (!out) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};*out=nullptr;
    try {
        auto ctx=std::make_unique<Context>(api);auto& e=ctx->access.engine;
        e.core=Service<AnomalyCoreServiceV1>(ctx->host,ANOMALY_CORE_SERVICE_V1_ID);
        e.names=Service<AnomalyUe5NamesServiceV1>(ctx->host,ANOMALY_UE5_NAMES_SERVICE_V1_ID);
        e.objects=Service<AnomalyUe5ObjectsServiceV1>(ctx->host,ANOMALY_UE5_OBJECTS_SERVICE_V1_ID);
        e.events=Service<AnomalyUe5ProcessEventServiceV1>(ctx->host,ANOMALY_UE5_PROCESS_EVENT_SERVICE_V1_ID);
        ctx->framework=Service<AnomalyUe5FrameworkServiceV1>(ctx->host,ANOMALY_UE5_FRAMEWORK_SERVICE_V1_ID);
        ctx->input=Service<AnomalyInputServiceV1>(ctx->host,ANOMALY_INPUT_SERVICE_V1_ID);
        ctx->hooks=Service<AnomalyHookServiceV1>(ctx->host,ANOMALY_HOOK_SERVICE_V1_ID);
        ctx->windows=Service<AnomalyWindowServiceV1>(ctx->host,ANOMALY_WINDOW_SERVICE_V1_ID);
        ctx->lifecycle=Service<AnomalyGameLifecycleServiceV1>(ctx->host,ANOMALY_GAME_LIFECYCLE_SERVICE_V1_ID);
        ctx->player=Service<AnomalyNtePlayerServiceV1>(ctx->host,ANOMALY_NTE_PLAYER_SERVICE_V1_ID);
        ctx->session=Service<AnomalyNteSessionServiceV1>(ctx->host,ANOMALY_NTE_SESSION_SERVICE_V1_ID);
        ctx->store.config=Service<AnomalyConfigServiceV1>(ctx->host,ANOMALY_CONFIG_SERVICE_V1_ID);
        ctx->store.scheduler=ctx->host.Query<AnomalySchedulerServiceV1>(ANOMALY_SCHEDULER_SERVICE_V1_ID).get();
        if (ctx->store.scheduler && ctx->store.scheduler->struct_size<offsetof(AnomalySchedulerServiceV1,schedule)+sizeof(ctx->store.scheduler->schedule)) ctx->store.scheduler=nullptr;
        if (!e.core || !e.core->read_memory || !e.core->write_memory || !e.names || !e.names->resolve_utf8 || !e.objects || !e.objects->find_exact ||
            !e.objects->snapshot_at || !e.objects->snapshot_by_handle || !e.events || !e.events->invoke || !ctx->input || !ctx->input->snapshot ||
            !ctx->input->register_hotkey || !ctx->input->release_hotkey || !ctx->lifecycle ||
            !ctx->lifecycle->register_stop_cleanup || !ctx->lifecycle->unregister_stop_cleanup ||
            !ctx->framework || !ctx->framework->is_game_thread || !ctx->windows || !ctx->windows->register_window || !ctx->windows->begin || !ctx->windows->end ||
            !ctx->windows->release_window || !ctx->player || !ctx->player->get_object_handles || !ctx->session || !ctx->session->snapshot ||
            !ctx->store.config || !ctx->store.scheduler || !ctx->store.scheduler->schedule)
            return {ANOMALY_STATUS_V1_UNAVAILABLE,0,StringView("CharacterFlight requires native reflection, input, player, session and configuration services")};
        const auto profile=LoadProfile(ctx->host,"compatibility.profile.json");
        if (!profile || !CompatibleProfile(profile.value()))
            return {ANOMALY_STATUS_V1_UNAVAILABLE,0,StringView("CharacterFlight profile requires nte/HTGame.exe, .text or .std, and b1ank-character-flight-v1")};
        const auto signatures=ctx->host.Query<AnomalySignatureServiceV1>(ANOMALY_SIGNATURE_SERVICE_V1_ID);
        if (!e.ResolveProfile(api,profile.value()) || !ctx->hooks ||
            !ctx->action_input.Resolve(signatures.get(),e.core,e.names,profile.value()))
            return {ANOMALY_STATUS_V1_UNAVAILABLE,0,StringView("CharacterFlight compatibility profile or action input service failed")};
        Settings settings;ctx->store.Load(settings);ctx->speed=settings.speed;ctx->noclip=settings.noclip;ctx->pitch=settings.pitch;
        ctx->hotkey.Configure(settings.toggle);
        *out=ctx.release();return Ok();
    } catch (...) {return {ANOMALY_STATUS_V1_FAILED};}
}
AnomalyStatusV1 ANOMALY_CALL Cleanup(void* raw) noexcept {
    if (!raw) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    try {
        auto& ctx=*static_cast<Context*>(raw);
        ctx.stopping=true;ctx.request=0;
        ctx.End(Status::Off);ctx.Publish();
        return ctx.flight.Owned() ? AnomalyStatusV1{ANOMALY_STATUS_V1_FAILED} : Ok();
    } catch (...) {return {ANOMALY_STATUS_V1_FAILED};}
}
AnomalyStatusV1 ReleaseResources(Context& ctx) {
    auto result=ctx.hotkey.Stop();
    const auto unhooked=ctx.action_input.Stop();if (Succeeded(result)) result=unhooked;
    if (ctx.window.id) {
        const auto status=ctx.windows->release_window(ctx.windows->user,ctx.window);
        if (Succeeded(status) || status.code==ANOMALY_STATUS_V1_NOT_FOUND) ctx.window={};
        else if (Succeeded(result)) result=status;
    }
    if (ctx.cleanup.id) {
        const auto status=ctx.lifecycle->unregister_stop_cleanup(ctx.lifecycle->user,ctx.cleanup);
        if (Succeeded(status) || status.code==ANOMALY_STATUS_V1_NOT_FOUND) ctx.cleanup={};
        else if (Succeeded(result)) result=status;
    }
    return result;
}
AnomalyStatusV1 ANOMALY_CALL Start(void* raw) noexcept {
    if (!raw) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    auto& ctx=*static_cast<Context*>(raw);
    AnomalyStatusV1 status{ANOMALY_STATUS_V1_FAILED};
    try {
        status=ctx.lifecycle->register_stop_cleanup(ctx.lifecycle->user,Cleanup,raw,&ctx.cleanup);
        if (Succeeded(status)) status=ctx.action_input.Start(ctx.hooks);
        if (Succeeded(status)) status=ctx.hotkey.Start(ctx.input);
        if (Succeeded(status)) {
            AnomalyWindowSpecV1 spec{sizeof(spec)};
            spec.id=StringView("character-flight-main");const auto title=ctx.localizer.Text("window.title","Free Flight");spec.title=StringView(title);
            spec.initial_width=560;spec.initial_height=340;spec.minimum_width=430;spec.minimum_height=280;spec.default_open=1;
            status=ctx.windows->register_window(ctx.windows->user,&spec,&ctx.window);
        }
        if (Succeeded(status)) return status;
    } catch (...) {status={ANOMALY_STATUS_V1_FAILED};}
    try {
        const auto cleanup=ReleaseResources(ctx);
        return Succeeded(cleanup) ? status : cleanup;
    } catch (...) {return {ANOMALY_STATUS_V1_FAILED};}
}
AnomalyStatusV1 ANOMALY_CALL Stop(void* raw,uint32_t) noexcept {
    if (!raw) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    try {
        auto& ctx=*static_cast<Context*>(raw);
        ctx.stopping=true;ctx.store.Commit();
        return ReleaseResources(ctx);
    } catch (...) {return {ANOMALY_STATUS_V1_FAILED};}
}
void ANOMALY_CALL Unload(void* raw) noexcept {delete static_cast<Context*>(raw);}
void ANOMALY_CALL Update(void* raw,double seconds) noexcept {
    if (!raw) return;
    try {
        auto& ctx=*static_cast<Context*>(raw);
        if (ctx.stopping || !ctx.framework->is_game_thread(ctx.framework->user)) return;
        FrameMeasurement measurement(ctx);
        ctx.store.Schedule();
        const int request=ctx.request.exchange(0);
        if (request==-1 || (request==2 && ctx.flight.Enabled())) {ctx.End(Status::Off);ctx.Publish();return;}
        if (request==1 || request==2) ctx.flight.Enable();
        if (ctx.flight.Owned() && !ctx.flight.Active()) {
            ctx.End(ctx.flight.Enabled() ? Status::ChangingCharacter : Status::Off,ctx.flight.Enabled());
            ctx.Publish();return;
        }
        if (!ctx.flight.Enabled()) {ctx.Publish();return;}
        AnomalyNteSessionSnapshotV1 session{sizeof(session)};
        AnomalyGenerationHandleV1 pawn_handle{},controller_handle{};
        if (!Succeeded(ctx.session->snapshot(ctx.session->user,&session)) || session.state!=ANOMALY_NTE_SESSION_V1_WORLD_READY) {ctx.End(Status::NoPlayer);ctx.Publish();return;}
        if (ctx.world.id && !Same(ctx.world,session.world)) {ctx.End(Status::SceneChanged);ctx.Publish();return;}
        ctx.world=session.world;
        if (!Succeeded(ctx.player->get_object_handles(ctx.player->user,&pawn_handle,&controller_handle))) {
            ctx.status=Status::ChangingCharacter;ctx.motion.Reset();ctx.Publish();return;
        }
        auto& access=ctx.access;const auto pawn=access.engine.Resolve(pawn_handle),controller=access.engine.Resolve(controller_handle);
        if (!pawn || !controller) {ctx.status=Status::ChangingCharacter;ctx.motion.Reset();ctx.Publish();return;}
        const auto player_input=access.PlayerInput(controller);
        const auto movement=access.Movement(pawn);
        if (ctx.flight.Active() && (!(ctx.flight.Saved()->pawn==pawn) || !(ctx.flight.Saved()->controller==controller) ||
            !(ctx.flight.Saved()->movement==movement) || !(player_input==ctx.flight_input))) {
            if (!(ctx.flight.Saved()->pawn==pawn)) ctx.flight.RetirePawn();
            // Restore the old snapshot before Capture can replace its field layout.
            ctx.End(Status::ChangingCharacter,true);
            ctx.Publish();return;
        }
        if (!player_input || !movement || !access.Capsule(pawn)) {ctx.End(Status::ChangingCharacter,true);ctx.Publish();return;}
        const bool begin=!ctx.flight.Active();
        if (!access.Bind()) {ctx.End(Status::Incompatible);ctx.Publish();return;}
        // Let native switching finish releasing the new character's input lock.
        // Capturing that temporary lock would restore it again on flight exit.
        if (begin && ctx.flight.HandoverPending() && !access.CanResume(pawn)) {
            ctx.status=Status::ChangingCharacter;ctx.Publish();return;
        }
        if (begin && (!access.engine.IsA(pawn,"HTPlayerCharacter") || !access.engine.IsA(controller,"HTPlayerController"))) {ctx.End(Status::Incompatible);ctx.Publish();return;}
        const bool check_driving=ctx.driving_check.Due(begin ? 0 : seconds);
        if ((begin || check_driving) && access.Driving(controller)) {ctx.End(Status::Driving);ctx.Publish();return;}
        if (begin) {
            ctx.status=Status::Starting;
            if (!access.Position(pawn,ctx.anchor)) {ctx.End(Status::Failed);ctx.Publish();return;}
            if (!ctx.action_input.MatchesPlayerInput(access.engine,player_input) ||
                !ctx.action_input.Hold(pawn,controller,player_input)) {ctx.End(Status::Incompatible);ctx.Publish();return;}
            ctx.flight_input=player_input;
            if (!ctx.flight.Begin(pawn,controller,ctx.noclip)) {ctx.End(Status::Failed);ctx.Publish();return;}
            ctx.motion.Reset();
            ctx.moving_timing={};ctx.hover_timing={};
            // Native enter/mode setters can adjust the actor's position.
            ctx.world=session.world;ctx.anchored=false;
        }
        if (!ctx.flight.Tick(ctx.noclip)) {ctx.End(Status::Failed);ctx.Publish();return;}
        if (!(access.PlayerInput(controller)==ctx.flight_input)) {ctx.End(Status::ChangingCharacter,true);ctx.Publish();return;}
        AnomalyInputSnapshotV1 input{sizeof(input)};unsigned keys{};
        const bool focused=Focused();const auto input_result=ctx.input->snapshot(ctx.input->user,&input);
        if (focused && Succeeded(input_result) &&
            !(input.capture_flags&(ANOMALY_INPUT_CAPTURE_V1_KEYBOARD|ANOMALY_INPUT_CAPTURE_V1_TEXT))) {
            for (const auto [key,flag]:{std::pair{unsigned('W'),unsigned(Forward)}, {'S',Back},{'A',Left},{'D',Right},{VK_SPACE,Up},{VK_CONTROL,Down},{VK_SHIFT,Boost}})
                if (Key(input,key)) keys|=flag;
            if (Key(input,VK_RCONTROL) || Key(input,VK_LCONTROL)) keys|=Down;
            if (Key(input,VK_RSHIFT) || Key(input,VK_LSHIFT)) keys|=Boost;
        }
        Vector position{},rotation{};ctx.status=Status::Flying;
        if (!focused) ctx.status=Status::NotFocused;
        else if (!Succeeded(input_result)) ctx.status=Status::InputUnavailable;
        else if (input.capture_flags&(ANOMALY_INPUT_CAPTURE_V1_KEYBOARD|ANOMALY_INPUT_CAPTURE_V1_TEXT)) ctx.status=Status::InputCaptured;
        if (!access.Position(pawn,position)) {ctx.End(Status::Failed);ctx.Publish();return;}
        if ((keys&15) && !CameraSnapshot(ctx.player,ctx.world,rotation) && !access.Camera(controller,rotation)) {keys&=~15u;ctx.status=Status::CameraMissing;}
        const auto delta=ctx.motion.Advance(keys,rotation,ctx.pitch,ctx.speed,seconds);
        measurement.moving=Length(delta)>0;
        if (!ctx.anchored) {ctx.anchor=position;ctx.anchored=true;}
        const double drift=Length(Vector{position[0]-ctx.anchor[0],position[1]-ctx.anchor[1],position[2]-ctx.anchor[2]});
        if (Length(delta)>0 || drift>0.01) {
            const auto target=FlightTarget(position,ctx.anchor,delta);
            Vector actual{};
            if (!access.Move(pawn,target,ctx.noclip,actual)) {ctx.End(Status::Failed);ctx.Publish();return;}
            if (Length(Vector{actual[0]-target[0],actual[1]-target[1],actual[2]-target[2]})>1) {ctx.status=Status::Blocked;ctx.motion.Reset();}
            position=actual;ctx.anchor=actual;
        }
        ctx.Publish(position);
    } catch (...) {try {auto& ctx=*static_cast<Context*>(raw);ctx.End(Status::Failed);ctx.Publish();} catch (...) {}}
}
void ANOMALY_CALL Draw(void* raw,const AnomalyUiServiceV1* ui) noexcept try {
    if (!raw) return;
    auto& ctx=*static_cast<Context*>(raw);
    if (ctx.stopping || !ctx.window.id || !ui || ui->struct_size<offsetof(AnomalyUiServiceV1,button_enabled)+sizeof(ui->button_enabled) ||
        !ui->checkbox || !ui->slider_float || !ui->text || !ui->button || !ui->button_enabled) return;
    int32_t visible{};if (!Succeeded(ctx.windows->begin(ctx.windows->user,ctx.window,0,&visible))) return;
    if (visible) try {
        Display view;{std::scoped_lock lock(ctx.mutex);view=ctx.display;}
        bool changed=ctx.hotkey.Draw(*ui,ctx.localizer);
        int active=view.active || view.status==Status::Restoring;
        if (ui->checkbox(ui->user,StringView(ctx.localizer.Text("settings.enabled","Enable character flight")),&active)) ctx.request=active ? 1 : -1;
        float speed=float(ctx.speed.load());
        if (ui->slider_float(ui->user,StringView(ctx.localizer.Text("settings.speed","Flight speed (m/s)")),&speed,float(MinSpeed),float(MaxSpeed)) && std::isfinite(speed)) {
            ctx.speed=int(std::lround(std::clamp(speed,float(MinSpeed),float(MaxSpeed))));changed=true;
        }
        int noclip=ctx.noclip,pitch=ctx.pitch;
        if (ui->checkbox(ui->user,StringView(ctx.localizer.Text("settings.noclip","Pass through walls")),&noclip)) {ctx.noclip=noclip!=0;changed=true;}
        if (ui->checkbox(ui->user,StringView(ctx.localizer.Text("settings.pitch","Follow camera pitch")),&pitch)) {ctx.pitch=pitch!=0;changed=true;}
        if (changed) ctx.store.Save(ctx.Current());
        const char* key="status.off";const char* fallback="Off";
        switch (view.status) {
            case Status::Starting:key="status.starting";fallback="Preparing character state";break;
            case Status::Flying:key="status.flying";fallback="Flying";break;
            case Status::Restoring:key="status.restoring";fallback="Restoring character state";break;
            case Status::ChangingCharacter:key="status.changing_character";fallback="Changing character; flight will resume when ready";break;
            case Status::NoPlayer:key="status.no_player";fallback="Enter the game world first";break;
            case Status::Driving:key="status.driving";fallback="Leave the vehicle before starting flight";break;
            case Status::SceneChanged:key="status.scene_changed";fallback="Player or scene changed; flight stopped";break;
            case Status::CameraMissing:key="status.camera";fallback="Camera unavailable; vertical movement only";break;
            case Status::Incompatible:key="status.incompatible";fallback="Native movement interface did not match";break;
            case Status::Failed:key="status.failed";fallback="Flight could not complete; restoring state";break;
            case Status::Blocked:key="status.blocked";fallback="Movement was blocked or corrected";break;
            case Status::NotFocused:key="status.focus";fallback="Flying; focus the game window to move";break;
            case Status::InputCaptured:key="status.input_captured";fallback="Flying; close Anomaly menus to move";break;
            case Status::InputUnavailable:key="status.input_unavailable";fallback="Flying; input service is unavailable";break;
            default:break;
        }
        ui->text(ui->user,StringView(ctx.localizer.Text(key,fallback)));
        ui->text(ui->user,StringView(ctx.localizer.Text("help.controls","WASD: move · Space: up · Ctrl: down · Shift: 3x speed")));
        ui->text(ui->user,StringView(ctx.localizer.Text("help.stop","Stopping or reloading the plugin restores character state automatically.")));
        if (!ctx.store.writable || ctx.store.Failed()) ui->text(ui->user,StringView(ctx.localizer.Text("settings.save_failed","Settings could not be saved; the original file is preserved.")));
    } catch (...) {}
    ctx.windows->end(ctx.windows->user,ctx.window);
} catch (...) {}
} // namespace character_flight
ANOMALY_SDK_EXPORT AnomalyStatusV1 ANOMALY_CALL AnomalyPluginEntryV1(AnomalyPluginDescriptorV1* descriptor) noexcept {
    using namespace character_flight;
    if (!descriptor || descriptor->struct_size<sizeof(*descriptor)) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    *descriptor={sizeof(*descriptor),ANOMALY_PLUGIN_API_V1_MAJOR,ANOMALY_PLUGIN_API_V1_MINOR,StringView(Id),StringView("Free Flight"),StringView("b1ank"),StringView(Version),Load,Start,Stop,Unload,Update,Draw};
    return Ok();
}
