#pragma once
#include "native_access.hpp"
#include <atomic>
#include <chrono>
#include <set>

namespace mod_manager {
class WorldReload {
public:
    using Clock = std::chrono::steady_clock;
    enum class Result { Idle, Waiting, Reloaded, Unavailable, DifferentWorld, Timeout, Retained, RestartRequired, MountFailed, CameraBusy };

    bool Install(const AnomalyHostApiV1* api, NativeAccess* native) {
        native_ = native;
        hooks_ = anomaly::sdk::Host(api).Query<AnomalyHookServiceV1>(ANOMALY_HOOK_SERVICE_V1_ID).get();
        const auto target = native_->profile.Address("CleanupWorld");
        if (!target || !hooks_ || hooks_->struct_size < sizeof(*hooks_) ||
            !hooks_->create || !hooks_->release || !hooks_->begin_callback || !hooks_->end_callback) return false;
        AnomalyHookRequestV1 request{sizeof(request)};
        request.kind = ANOMALY_HOOK_V1_FUNCTION; request.target = target;
        request.detour = reinterpret_cast<void*>(&CleanupWorld);
        request.label = anomaly::sdk::StringView("mod-world-cleanup");
        active_.store(this, std::memory_order_release);
        // The service publishes both outputs before enabling the detour.
        const auto status = hooks_->create(hooks_->user, &request, &original_cleanup_, &hook_);
        if (status.code) return false;
        running_.store(true, std::memory_order_release);
        return true;
    }
    AnomalyStatusV1 Stop() noexcept {
        running_.store(false, std::memory_order_release);
        if (!hook_.id) return {ANOMALY_STATUS_V1_OK};
        const auto status = hooks_->release(hooks_->user, hook_);
        if (!status.code || status.code == ANOMALY_STATUS_V1_NOT_FOUND) {
            active_.store(nullptr, std::memory_order_release);
            hook_ = {}; Cancel(); return {ANOMALY_STATUS_V1_OK};
        }
        return status; // Keep callback state alive if the host could not drain it.
    }
    void Bind(NativeAccess* native, const AnomalyNteSessionServiceV1* session) {
        native_ = native; session_ = session; Cancel();
    }
    void Cancel() {
        FinishTransaction();
        armed_ = false; replaced_ = false; result_ = Result::Idle;
        original_ = {}; settings_ = {}; old_data_ = {}; old_class_ = {}; map_.clear();
        packages_.clear(); package_paths_.clear(); detail_.clear(); committed_ = false; mount_failed_ = false; camera_busy_ = false;
    }
    bool Busy() const { return result_ == Result::Waiting; }
    Result State() const { return result_; }
    const std::string& Detail() const { return detail_; }

    Result Begin(Clock::time_point now, const std::vector<std::string>& packages,
        const AnomalyModsServiceV1* mods, Handle transaction) {
        Cancel();
        mods_ = mods; transaction_ = transaction;
        package_paths_ = packages;
        if (!running_.load(std::memory_order_acquire) || !Ready() || !Prepare() || !PreparePackages(packages)) {
            FinishTransaction();
            return result_ = camera_busy_ ? Result::CameraBusy : detail_.empty() ? Result::Unavailable : Result::RestartRequired;
        }
        game_thread_.store(GetCurrentThreadId(), std::memory_order_release);
        armed_ = true;
        if (!native_->ReloadWorld(original_, map_)) {
            armed_ = false;
            FinishTransaction();
            return result_ = Result::Unavailable;
        }
        deadline_ = now + std::chrono::seconds(120);
        next_poll_ = now + std::chrono::milliseconds(250);
        return result_ = Result::Waiting;
    }
    Result Poll(Clock::time_point now) {
        if (!Busy() || now < next_poll_) return result_;
        next_poll_ = now + std::chrono::milliseconds(250);
        Handle world{}; std::string map;
        if (Ready() && native_->CurrentWorld(world, map) && world.id != original_.id) {
            armed_ = false;
            FinishTransaction();
            if (map != map_) return result_ = Result::DifferentWorld;
            if (mount_failed_) return result_ = Result::MountFailed;
            if (!committed_) return result_ = Result::RestartRequired;
            // Replacing UWorld alone leaves the global GameData class/CDO and its meshes
            // alive. Require their original serials to be gone before reporting success.
            AnomalyUe5ObjectSnapshotV1 snapshot{sizeof(snapshot)};
            const auto gone = [&](Handle handle) {
                const auto* objects = native_->objects;
                if (objects->snapshot_by_handle(objects->user, handle, &snapshot).code != ANOMALY_STATUS_V1_NOT_FOUND ||
                    (objects->generation && objects->generation(objects->user) != handle.generation)) return false;
                // A failed snapshot alone does not establish that the original serial was freed.
                const auto& n = *native_;
                const auto index = ANOMALY_UE5_OBJECT_HANDLE_INDEX(handle);
                uintptr_t chunks{}, chunk{}, object{};
                uint32_t count{}, serial{};
                if (!n.Read(n.registry + n.l.RegistryCount, count) || index >= count ||
                    !n.Read(n.registry + n.l.RegistryItems, chunks) || !chunks ||
                    !n.Read(chunks + sizeof(uintptr_t) * (index / n.l.ChunkSize), chunk) || !chunk) return false;
                const auto item = chunk + uint64_t(n.l.ItemStride) * (index % n.l.ChunkSize);
                return n.Read(item, object) && (!object || (n.Read(item + n.l.ItemSerial, serial) &&
                    serial != ANOMALY_UE5_OBJECT_HANDLE_SERIAL(handle)));
            };
            const auto data = GameData(); uintptr_t cls{}, data_package{};
            uint64_t class_name{}, package_name{};
            const bool restored = data && native_->Read(data + native_->l.ObjectClass, cls) &&
                native_->Read(cls + native_->l.ObjectOuter, data_package) &&
                native_->Read(cls + native_->l.ObjectName, class_name) &&
                native_->Read(data_package + native_->l.ObjectName, package_name) &&
                class_name == saved_.asset && package_name == saved_.package;
            for (const auto& package : packages_) for (const auto handle : package.objects)
                if (!gone(handle)) {
                    detail_ = package.path;
                    return result_ = Result::RestartRequired;
                }
            return result_ = replaced_ && restored && gone(old_data_) && gone(old_class_) ? Result::Reloaded : Result::Retained;
        }
        if (now >= deadline_) { armed_ = false; FinishTransaction(); return result_ = Result::Timeout; }
        return result_;
    }
private:
    // UE value-type call contracts, verified against reflected parameter/property sizes.
    // Only top-level class paths are accepted, so no borrowed FString owns heap memory.
    struct String { const wchar_t* data{}; int32_t count{}, capacity{}; };
    struct SoftClass { uint64_t weak{}, package{}, asset{}; String subpath{}; };
    struct Setter { uintptr_t object{}; uint64_t name{}; SoftClass value{}; };
    static_assert(sizeof(String) == 16 && sizeof(SoftClass) == 40 && sizeof(Setter) == 56);
    using Parameter = NativeAccess::Parameter;
    using CleanupFn = void(__fastcall*)(uintptr_t, bool, bool, uintptr_t);

    struct PackageRecord {
        Handle package{};
        std::string path, retired;
        std::vector<Handle> objects;
        bool renamed{};
    };
    struct FunctionRef { uintptr_t callable{}, context{}; };
    struct PackageObjects { WorldReload* owner{}; PackageRecord* package{}; bool failed{}; };
    static bool __fastcall CollectPackageObject(void* user, uintptr_t* address) noexcept {
        auto& context = *static_cast<PackageObjects*>(user);
        try {
            const auto handle = address && *address ? context.owner->ObjectHandle(*address) : Handle{};
            if (!handle.id) { context.failed = true; return false; }
            context.package->objects.push_back(handle);
            return true;
        } catch (...) { context.failed = true; return false; }
    }
    static bool Collect(uintptr_t function, uintptr_t package, const FunctionRef* visitor) noexcept {
        __try {
            reinterpret_cast<void(__fastcall*)(uintptr_t, const FunctionRef*, bool, uint32_t, uint32_t)>(function)(
                package, visitor, true, 0, 0);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
    static bool ResetLoaders(uintptr_t function, uintptr_t package) noexcept {
        __try { reinterpret_cast<void(__fastcall*)(uintptr_t)>(function)(package); return true; }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
    static bool Flush(uintptr_t function) noexcept {
        struct Array { uintptr_t data{}; int32_t count{}, capacity{}; };
        const Array empty{};
        __try { reinterpret_cast<void(__fastcall*)(const Array*)>(function)(&empty); return true; }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
    static bool RenamePackage(uintptr_t function, uintptr_t package, const wchar_t* name) noexcept {
        // Same native ERenameFlags as UE's package reload, without changing GC flags.
        __try { return reinterpret_cast<bool(__fastcall*)(uintptr_t, const wchar_t*, uintptr_t, uint32_t)>(function)(package, name, 0, 0xb4); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
    bool Rename(uintptr_t package, const std::string& name) const {
        const auto size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), static_cast<int>(name.size()), nullptr, 0);
        if (!size) return false;
        std::wstring wide(size, L'\0');
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), static_cast<int>(name.size()), wide.data(), size);
        return RenamePackage(rename_, package, wide.c_str());
    }
    // Both an unreadable inheritance chain and a startup type preclude retirement.
    bool CanRetire(uintptr_t object, uintptr_t class_type, const std::vector<uintptr_t>& startup_types) const {
        uintptr_t type{};
        if (!object || !native_->Read(object + native_->l.ObjectClass, type) || !type) return false;
        for (unsigned depth{}; type && depth < 64; ++depth) {
            if (type == class_type) {
                type = object;
                for (unsigned level{}; type && level < 64; ++level) {
                    if (std::find(startup_types.begin(), startup_types.end(), type) != startup_types.end() ||
                        !native_->Read(type + native_->l.StructSuper, type)) return false;
                }
                return type == 0;
            }
            if (!native_->Read(type + native_->l.StructSuper, type)) return false;
        }
        return type == 0;
    }
    bool PreparePackages(const std::vector<std::string>& paths) {
        auto& n = *native_;
        rename_ = n.profile.Address("RenameResourcePackage"); reset_ = n.profile.Address("ResetResourcePackageLoaders");
        flush_ = n.profile.Address("FlushResourceLoading");
        const auto collect = n.profile.Address("ForEachObjectWithPackage");
        if (!rename_ || !reset_ || !flush_ || !collect) return false;
        const auto package_type = n.Resolve(n.Find("/Script/CoreUObject.Package"));
        const auto class_type = n.Resolve(n.Find("/Script/CoreUObject.Class"));
        if (!package_type || !class_type) return false;
        std::vector<uintptr_t> startup_types;
        for (const auto* path : {"/Script/Engine.GameInstance", "/Script/Engine.Engine", "/Script/Engine.LocalPlayer",
                "/Script/Engine.GameViewportClient", "/Script/Engine.GameInstanceSubsystem", "/Script/Engine.EngineSubsystem",
                "/Script/Engine.LocalPlayerSubsystem"}) {
            Handle handle{};
            const auto status = n.objects->find_exact(n.objects->user, anomaly::sdk::StringView(path), &handle);
            if (status.code == ANOMALY_STATUS_V1_NOT_FOUND) continue;
            const auto type = status.code ? 0 : n.Resolve(handle);
            if (!type) { detail_ = path; return false; }
            startup_types.push_back(type);
        }
        std::set<uintptr_t> seen;
        for (const auto& path : paths) {
            if (path.empty() || path.front() != '/' || path.find("..") != std::string::npos || path.starts_with("/Script/")) {
                detail_ = path; return false;
            }
            Handle handle{};
            const auto status = n.objects->find_exact(n.objects->user, anomaly::sdk::StringView(path), &handle);
            if (status.code == ANOMALY_STATUS_V1_NOT_FOUND) continue;
            const auto object = status.code ? 0 : n.Resolve(handle);
            if (!object || !n.IsA(object, package_type)) { detail_ = path; return false; }
            if (!seen.insert(object).second) continue;
            PackageRecord record{handle, n.Name(object + n.l.ObjectName)};
            if (record.path.empty()) { detail_ = path; return false; }
            record.retired = record.path + "_AnomalyRetired_" + std::to_string(GetTickCount64()) + "_" + std::to_string(object);
            record.objects.push_back(handle);
            PackageObjects context{this, &record};
            const FunctionRef visitor{reinterpret_cast<uintptr_t>(&CollectPackageObject), reinterpret_cast<uintptr_t>(&context)};
            if (!Collect(collect, object, &visitor) || context.failed) { detail_ = path; return false; }
            for (const auto item : record.objects) {
                if (!CanRetire(n.Resolve(item), class_type, startup_types)) {
                    detail_ = record.path; return false;
                }
            }
            const auto existing = std::find_if(packages_.begin(), packages_.end(), [&](const auto& previous) {
                return previous.package.id == handle.id && previous.package.generation == handle.generation;
            });
            if (existing == packages_.end()) packages_.push_back(std::move(record));
            else for (const auto item : record.objects)
                if (std::none_of(existing->objects.begin(), existing->objects.end(), [&](const auto old) {
                        return old.id == item.id && old.generation == item.generation;
                    })) existing->objects.push_back(item);
        }
        return true;
    }
    void RestorePackageNames() noexcept {
        try {
            for (auto i = packages_.rbegin(); i != packages_.rend(); ++i) if (i->renamed) {
                const auto old = native_->Resolve(i->package);
                if (old && Rename(old, i->path)) i->renamed = false;
            }
        } catch (...) {}
    }
    bool RetirePackages() {
        if (!Flush(flush_)) return false;
        // Travel is deferred and async loads may have completed since Begin.
        // Capture those packages/exports after the final flush, before any rename.
        if (!PreparePackages(package_paths_)) return false;
        for (auto& package : packages_) {
            const auto object = native_->Resolve(package.package);
            if (!object || !ResetLoaders(reset_, object) || !Rename(object, package.retired)) {
                detail_ = package.path; RestorePackageNames(); return false;
            }
            package.renamed = true;
        }
        return true;
    }
    void FinishTransaction() noexcept {
        if (mods_ && transaction_.id && mods_->finish_world_reload)
            static_cast<void>(mods_->finish_world_reload(mods_->user, transaction_));
        transaction_ = {}; mods_ = nullptr;
    }

    Handle ObjectHandle(uintptr_t object) const {
        uint32_t index{}; AnomalyUe5ObjectSnapshotV1 snapshot{sizeof(snapshot)};
        if (!object || !native_->Read(object + native_->l.ObjectIndex, index) ||
            native_->objects->snapshot_at(native_->objects->user, index, &snapshot).code ||
            native_->Resolve(snapshot.handle) != object) return {};
        return snapshot.handle;
    }
    uintptr_t GameData() const {
        uintptr_t data{};
        return native_->Invoke(native_->Find("/Script/HTGame.Default__HTGameData"),
            "/Script/HTGame.HTGameData:GetGameData", &data, sizeof(data), "ReturnValue", "ObjectProperty", true,
            "/Script/HTGame.HTGameData") && native_->IsA(data, native_->Resolve(native_->Find("/Script/HTGame.HTGameData")))
            ? data : 0;
    }
    bool MakeName(const wchar_t* text, uint64_t& name) const {
        const auto size = static_cast<int32_t>(wcslen(text) + 1);
        struct Params { String text; uint64_t name{}; } params{{text, size, size}};
        const std::array<Parameter, 2> shape{{
            {"InString", "StrProperty", 0, sizeof(String)},
            {"ReturnValue", "NameProperty", offsetof(Params, name), sizeof(name)}
        }};
        if (!native_->InvokeParameters(native_->Find("/Script/Engine.Default__KismetStringLibrary"),
            "/Script/Engine.KismetStringLibrary:Conv_StringToName", &params, sizeof(params), shape, offsetof(Params, name)))
            return false;
        name = params.name; return name != 0;
    }
    bool Prepare() {
        auto& n = *native_;
        Handle pawn{}, controller{}; std::string map;
        if (!n.PlayerWorld(pawn, controller, original_, map)) return false;
        // A camera Blueprint can pause viewport rendering without EndPlay cleanup.
        // Let its script finish before destroying the old world and its HUD.
        uintptr_t view_target{};
        if (!n.Invoke(controller, "/Script/Engine.Controller:GetViewTarget", &view_target, sizeof(view_target),
                "ReturnValue", "ObjectProperty", true, "/Script/Engine.Actor")) return false;
        camera_busy_ = view_target != n.Resolve(pawn);
        if (camera_busy_) return false;
        struct Params { uintptr_t actor{}, settings{}; } params{n.Resolve(pawn)};
        const std::array<Parameter, 2> shape{{
            {"HostActor", "ObjectProperty", 0, sizeof(uintptr_t), "/Script/Engine.Actor"},
            {"ReturnValue", "ObjectProperty", offsetof(Params, settings), sizeof(uintptr_t), "/Script/HTGame.HTWorldSettings"}
        }};
        if (!n.InvokeParameters(n.Find("/Script/HTGame.Default__HTUtil"),
            "/Script/HTGame.HTUtil:K2_GetHTWorldSetting", &params, sizeof(params), shape, offsetof(Params, settings))) return false;
        settings_ = ObjectHandle(params.settings);
        const auto type = n.Resolve(n.Find("/Script/HTGame.HTWorldSettings"));
        if (!settings_.id || !n.IsA(params.settings, type)) return false;
        uintptr_t field{}; int32_t type_size{};
        if (!n.Read(type + n.l.StructProperties, field) || !n.Read(type + n.l.StructSize, type_size)) return false;
        for (unsigned i = 0; field && i < 1024; ++i) {
            if (n.Name(field + n.l.PropertyName) == "HTGameDataClass") break;
            if (!n.Read(field + n.l.PropertyNext, field)) return false;
        }
        uintptr_t field_type{}, property_class{}; int32_t size{}, count{}, offset{};
        if (!field || n.Name(field + n.l.PropertyName) != "HTGameDataClass" ||
            !n.Read(field + n.l.PropertyClass, field_type) || n.Name(field_type + n.l.FieldClassName) != "SoftClassProperty" ||
            !n.Read(field + n.l.PropertySize, size) || size != sizeof(SoftClass) ||
            !n.Read(field + n.l.PropertyDim, count) || count != 1 ||
            !n.Read(field + n.l.ObjectPropertyClass, property_class) || property_class != n.Resolve(n.Find("/Script/CoreUObject.Class")) ||
            !n.Read(field + n.l.PropertyOffset, offset) || offset < 0 || type_size < size || offset > type_size - size ||
            !n.Read(field + n.l.PropertyName, property_name_) || !n.Read(params.settings + offset, saved_) ||
            !saved_.package || !saved_.asset || saved_.subpath.data || saved_.subpath.count || saved_.subpath.capacity) return false;
        property_offset_ = static_cast<uint32_t>(offset);
        old_data_ = ObjectHandle(GameData());
        uintptr_t cls{}, package{}; uint64_t class_name{}, package_name{};
        if (!old_data_.id || !n.Read(n.Resolve(old_data_) + n.l.ObjectClass, cls) ||
            !n.Read(cls + n.l.ObjectOuter, package) || !n.Read(cls + n.l.ObjectName, class_name) ||
            !n.Read(package + n.l.ObjectName, package_name) || saved_.asset != class_name || saved_.package != package_name) return false;
        old_class_ = ObjectHandle(cls);
        updater_ = {};
        if (!old_class_.id || !MakeName(L"/Game/Blueprints/GameMode/BP_GameData_Updater", updater_.package) ||
            !MakeName(L"BP_GameData_Updater_C", updater_.asset) || saved_.package == updater_.package) return false;
        setter_receiver_ = n.Find("/Script/Engine.Default__KismetSystemLibrary");
        const std::array<Parameter, 3> setter_shape{{
            {"Object", "ObjectProperty", 0, sizeof(uintptr_t), "/Script/CoreUObject.Object"},
            {"PropertyName", "NameProperty", offsetof(Setter, name), sizeof(uint64_t)},
            {"Value", "SoftClassProperty", offsetof(Setter, value), sizeof(SoftClass), "/Script/CoreUObject.Class"}
        }};
        setter_ = n.ValidateFunction(setter_receiver_, "/Script/Engine.KismetSystemLibrary:SetSoftClassPropertyByName",
            sizeof(Setter), setter_shape);
        initializer_ = n.ValidateFunction(settings_, "/Script/HTGame.HTWorldSettings:InitPrimalGamedata", 0, {});
        return setter_.id && initializer_.id;
    }
    bool SetClass(uintptr_t settings, const SoftClass& value) const {
        Setter params{settings, property_name_, value};
        return !native_->events->invoke(native_->events->user, setter_receiver_, setter_, &params, sizeof(params)).code;
    }
    void ResetGameData() {
        auto& n = *native_;
        const auto settings = n.Resolve(settings_);
        SoftClass current{};
        if (!settings || !n.Read(settings + property_offset_, current) ||
            current.package != saved_.package || current.asset != saved_.asset ||
            GameData() != n.Resolve(old_data_)) return;
        // LoadMap has ended actors and unregistered components, but has not marked the
        // world for GC yet. Reuse the login map's native GameData switch at this boundary.
        // Its lightweight class has no FinalTower -> sequence -> player mesh reference.
        // New-world InitPrimalGamedata restores the normal class after the intervening GC.
        struct Restore {
            WorldReload& owner; uintptr_t settings;
            ~Restore() { owner.SetClass(settings, owner.saved_); }
        } restore{*this, settings};
        if (!SetClass(settings, updater_) ||
            n.events->invoke(n.events->user, settings_, initializer_, nullptr, 0).code) return;
        const auto data = GameData(); uintptr_t cls{}, package{};
        uint64_t class_name{}, package_name{};
        replaced_ = data && data != n.Resolve(old_data_) && n.Read(data + n.l.ObjectClass, cls) &&
            n.Read(cls + n.l.ObjectOuter, package) && n.Read(cls + n.l.ObjectName, class_name) &&
            n.Read(package + n.l.ObjectName, package_name) &&
            class_name == updater_.asset && package_name == updater_.package;
    }
    static void __fastcall CleanupWorld(uintptr_t world, bool session_ended, bool cleanup_resources, uintptr_t new_world) noexcept {
        auto* self = active_.load(std::memory_order_acquire);
        if (!self) return;
        Handle lease{};
        const bool leased = !self->hooks_->begin_callback(self->hooks_->user, self->hook_, &lease).code;
        try {
            reinterpret_cast<CleanupFn>(self->original_cleanup_)(world, session_ended, cleanup_resources, new_world);
            // Only the explicitly requested top-level world on its owning thread.
            // Sublevels, seamless travel and unrelated world teardown pass through.
            if (leased && self->running_.load(std::memory_order_acquire) &&
                GetCurrentThreadId() == self->game_thread_.load(std::memory_order_acquire) && self->armed_ && session_ended && cleanup_resources &&
                !new_world && world == self->native_->Resolve(self->original_)) {
                self->armed_ = false;
                self->ResetGameData();
                if (self->replaced_ && self->RetirePackages()) {
                    const auto status = self->mods_->commit_world_reload(self->mods_->user, self->transaction_);
                    if (status.code == ANOMALY_STATUS_V1_UNAVAILABLE || status.code == ANOMALY_STATUS_V1_NOT_FOUND)
                        self->RestorePackageNames();
                    self->committed_ = !status.code;
                    self->mount_failed_ = status.code != 0;
                    if (status.code && status.message.data)
                        self->detail_.assign(status.message.data, status.message.size);
                }
            }
        } catch (...) { /* Hook ABI boundary; the engine still owns teardown/GC. */ }
        if (leased) self->hooks_->end_callback(self->hooks_->user, lease);
    }
    bool Ready() const {
        AnomalyNteSessionSnapshotV1 snapshot{sizeof(snapshot)};
        return session_ && session_->struct_size >= sizeof(*session_) && session_->snapshot &&
            !session_->snapshot(session_->user, &snapshot).code && snapshot.state == ANOMALY_NTE_SESSION_V1_WORLD_READY && snapshot.world.id;
    }
    inline static std::atomic<WorldReload*> active_{};
    std::atomic<bool> running_{};
    const AnomalyHookServiceV1* hooks_{};
    uintptr_t original_cleanup_{};
    Handle hook_{};
    NativeAccess* native_{};
    const AnomalyNteSessionServiceV1* session_{};
    Handle original_{}, settings_{}, old_data_{}, old_class_{}, setter_receiver_{}, setter_{}, initializer_{};
    std::atomic<DWORD> game_thread_{};
    uint32_t property_offset_{};
    uint64_t property_name_{};
    SoftClass saved_{}, updater_{};
    bool armed_{}, replaced_{};
    bool committed_{}, mount_failed_{}, camera_busy_{};
    const AnomalyModsServiceV1* mods_{};
    Handle transaction_{};
    uintptr_t rename_{}, reset_{}, flush_{};
    std::vector<PackageRecord> packages_;
    std::vector<std::string> package_paths_;
    std::string detail_;
    std::string map_;
    Result result_{};
    Clock::time_point next_poll_{}, deadline_{};
};
} // namespace mod_manager
