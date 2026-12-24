#include "anomaly/pak_mod_runtime.hpp"
#include "anomaly/pak_mod_settings.hpp"
#include "anomaly/pak_mod_catalog.hpp"
#include "anomaly/pak_mod_layout.hpp"
#include "anomaly/mod_container.hpp"
#include "anomaly/memory_files.hpp"
#include "anomaly/thread_local_value.hpp"
#include "anomaly/reliable_storage.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <condition_variable>
#include <cstdio>
#include <cwctype>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stop_token>
#include <stdexcept>
#include <tuple>
#include <thread>
#include <utility>

namespace anomaly {
namespace {

constexpr std::string_view kPakExtension = ".pak";
constexpr std::string_view kDisabledSuffix = ".disabled";
constexpr std::size_t kMaximumScanFiles = 4096;
ThreadLocalObject<std::string> g_sync_message;

struct DesiredPak {
    std::string id;
    std::filesystem::path file;
    std::uint32_t order{};
    std::uint64_t bytes{};
    std::uint64_t stamp{};
    std::string fingerprint;
    std::filesystem::path mount_file;
    std::shared_ptr<const MemoryFileSet> memory_files;
    bool pak_only{};
    std::uint32_t mount_order{};
    bool checked_peers{};
    std::vector<std::filesystem::path> parent_sources;
};

std::string Narrow(const std::filesystem::path& path) {
    const std::wstring wide = path.wstring();
    if (wide.empty()) return {};
    const int length = WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (length <= 0) return {};
    std::string utf8(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), length,
        nullptr, nullptr);
    return utf8;
}

// The presence of the IoStore index determines whether Mount should open a container sidecar.
bool IsPakFileContainer(const std::filesystem::path& pak) {
    auto utoc = pak;
    utoc.replace_extension(L".utoc");
    return !std::filesystem::exists(utoc);
}
std::string NarrowText(const std::wstring& text) {
    if (text.empty()) return {};
    const int length = WideCharToMultiByte(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (length <= 0) return {};
    std::string utf8(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), utf8.data(), length,
        nullptr, nullptr);
    return utf8;
}

std::wstring Widen(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int length =
        MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (length <= 0) return {};
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), length);
    return wide;
}

[[nodiscard]] std::string LowerAscii(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](const char value) {
        return static_cast<char>(std::tolower(static_cast<unsigned char>(value)));
    });
    return text;
}

[[nodiscard]] bool IsContainerFile(const std::filesystem::path& path) {
    const auto extension = LowerAscii(path.extension().string());
    return extension == kPakExtension || extension == ".anomod";
}

[[nodiscard]] bool IsDisabledName(const std::string& name) {
    return name.size() > kDisabledSuffix.size() &&
        name.compare(name.size() - kDisabledSuffix.size(), kDisabledSuffix.size(),
            kDisabledSuffix) == 0;
}

// A container's identity for change detection: its modification stamp plus its size. A released
// container that keeps both is the same file the user has not replaced yet.
[[nodiscard]] std::uint64_t FileStamp(const std::filesystem::path& path,
    std::uint64_t* bytes) noexcept {
    std::error_code error;
    const auto time = std::filesystem::last_write_time(path, error);
    if (error) return 0;
    if (bytes != nullptr) {
        const auto size = std::filesystem::file_size(path, error);
        *bytes = error ? 0 : static_cast<std::uint64_t>(size);
    }
    return static_cast<std::uint64_t>(time.time_since_epoch().count());
}

std::string ContainerFingerprint(const std::filesystem::path& pak) {
    if (LowerAscii(pak.extension().string()) == ".anomod")
        return std::to_string(std::filesystem::last_write_time(pak).time_since_epoch().count()) +
            ":" + std::to_string(std::filesystem::file_size(pak));
    std::string result;
    for (const auto* extension : {L".pak", L".utoc", L".ucas", L".sig"}) {
        auto path = pak;
        path.replace_extension(extension);
        result.push_back('/');
        if (!std::filesystem::exists(path)) continue;
        result += std::to_string(std::filesystem::last_write_time(path).time_since_epoch().count());
        result.push_back(':');
        result += std::to_string(std::filesystem::file_size(path));
    }
    // UE numbers secondary data partitions consecutively, starting with _s1.
    for (unsigned index = 1;; ++index) {
        auto path = pak.parent_path() / (pak.stem().wstring() + L"_s" + std::to_wstring(index) + L".ucas");
        if (!std::filesystem::exists(path)) break;
        result += "/" + std::to_string(std::filesystem::last_write_time(path).time_since_epoch().count()) +
            ":" + std::to_string(std::filesystem::file_size(path));
    }
    return result;
}

// Keep requested priorities for selection matching and assign unique engine orders.
void AssignMountOrders(std::vector<DesiredPak>& desired) {
    std::vector<DesiredPak*> ordered;
    for (auto& item : desired) ordered.push_back(&item);
    std::stable_sort(ordered.begin(), ordered.end(), [](auto a, auto b) { return a->order < b->order; });
    std::uint32_t next{};
    auto ceiling = static_cast<std::uint32_t>(INT32_MAX) - static_cast<std::uint32_t>(ordered.size());
    for (auto* item : ordered) {
        item->mount_order = std::clamp(item->order, next, ceiling);
        next = item->mount_order + 1;
        ++ceiling;
    }
}

[[nodiscard]] std::string_view StateName(const PakModState state) noexcept {
    switch (state) {
    case PakModState::Pending: return "pending";
    case PakModState::Mounted: return "mounted";
    case PakModState::Released: return "released";
    case PakModState::Failed: return "failed";
    }
    return "unknown";
}

}  // namespace

struct PakModRuntime::Impl final {
    enum class SignatureState : std::uint8_t { Unknown, Cleared, Unavailable };
    enum class CacheVerifyState : std::uint8_t { Unknown, Detoured, Unavailable };

    explicit Impl(PakModRuntimeOptions value) : options(std::move(value)) {
        default_mod_directory = PakModNormalizedPath(options.mod_directory);
        options.mod_directory = default_mod_directory;
        enabled = options.startup_enabled;
        reconcile_pending = !options.compatibility_mode;
        if (options.compatibility_mode) configuration_source = "engine-startup";
        if (options.settings_paths.empty()) options.settings_paths.push_back(ConfigPath());
        if (!options.compatibility_mode && std::filesystem::exists(StartupPath())) {
            ReliableStorage storage(StartupPath().parent_path().wstring());
            const auto input = storage.Read(StartupPath().filename().wstring(), 4 * 1024 * 1024);
            if (!input) throw std::runtime_error("cannot read full mod startup selection");
            const auto* text = reinterpret_cast<const char*>(input.bytes.data());
            startup_selection = nlohmann::json::parse(text, text + input.bytes.size());
            if (startup_selection.value("schemaVersion", 0) != 1 || !startup_selection.at("mods").is_array())
                throw std::runtime_error("invalid full mod startup selection");
            const auto module = GameModuleStamp();
            check_startup_selection = !module.empty() && startup_selection.value("gameModuleStamp", "") == module &&
                !startup_selection.at("mods").empty();
            restart_prepared = check_startup_selection;
        }
    }

    ~Impl() { StopWorker(); }

    PakModRuntimeOptions options;
    std::filesystem::path default_mod_directory;
    mutable std::mutex mutex;
    // Hold across planning, engine calls and state publication, including diagnostic commands.
    // A call-only lock leaves stale plans and container pointers alive across an unmount.
    std::mutex operation_mutex;
    std::mutex worker_mutex;
    bool stopped{};
    bool shutdown_complete{};
    std::vector<PakModEntrySnapshot> entries;
    PakModCatalogCache catalog_cache;
    using CatalogSnapshot = std::shared_ptr<const std::vector<PakModCatalogEntry>>;
    using HotStates = std::map<std::string, std::uint32_t>;
    CatalogSnapshot hot_catalog;
    HotStates hot_states;
    DirectoryChangeMonitor mod_changes, settings_changes, fallback_settings_changes;
    std::map<std::filesystem::path, std::unique_ptr<DirectoryChangeMonitor>> external_changes;
    bool reconcile_pending{true};
    std::uint64_t reconcile_passes{}, mounted_list_reads{};
    // Where one mod begins and ends, as the catalogue keys it. Rebuilt with every desired set and
    // published atomically: the mount paths ask for a key outside the planning pass as well, and a
    // key that named the first folder above a mod would not match a category's own keys.
    std::atomic<std::shared_ptr<const PakModLayout>> layout_;
    // Strong references transferred by Mount, retained for explicit diagnostic reads and released
    // after unmount or shutdown. Engine-owned references have their own lifetime.
    std::map<std::string, std::uintptr_t, std::less<>> containers;
    struct MemoryAttachment {
        std::filesystem::path file;
        std::shared_ptr<const MemoryFileSet> memory_files;
    };
    std::map<std::string, MemoryAttachment, std::less<>> memory_containers;
    struct WorldReloadPlan {
        AnomalyGenerationHandleV1 token{};
        std::vector<DesiredPak> desired;
        std::vector<std::shared_ptr<void>> inputs;
        std::filesystem::path previous_directory;
        std::shared_ptr<const PakModLayout> previous_layout;
        bool committed{};
    };
    std::optional<WorldReloadPlan> world_reload;
    std::uint64_t reload_sequence{};
    std::atomic<bool> full_fidelity{}, world_reload_active{}, world_reload_pending{}, world_reload_failed{}, status_dirty{};
    nlohmann::json startup_selection;
    bool check_startup_selection{}, startup_pending{}, incomplete_history{};
    std::vector<DesiredPak> startup_choices;
    std::atomic<bool> restart_prepared{};
    std::uintptr_t platform_file{};
    std::uint64_t mounts{};
    std::uint64_t unmounts{};
    std::string last_error;
    std::set<std::string> staged_mods;
    std::set<std::string> conflicting_mods;
    // Conflicts the player chose to load anyway, reported for diagnostics and never frozen.
    std::set<std::string> forced_conflicts;
    std::string configuration_source{"scan"};
    bool enabled{true};
    SignatureState signature_state{SignatureState::Unknown};
    CacheVerifyState cache_verify_state{CacheVerifyState::Unknown};
    // The verifier is a hot engine read path. Keep only bounded first-failure evidence;
    // unsigned containers can hit this path thousands of times during ordinary streaming.
    std::set<std::tuple<std::uintptr_t, std::uintptr_t, std::uint32_t, std::uint8_t>> cache_verify_reports;
    static constexpr std::size_t kMaximumVerifyReports = 8;
    // Ids whose mount entry was already announced, so a retry loop cannot flood the log.
    std::set<std::string> announced_mounts;
    mutable std::mutex publish_mutex;
    mutable std::string published_status;
    std::jthread worker;
    AnomalyModsServiceV1 service{sizeof(service), 1, this, Mode, Enumerate, SetEnabled, Assets, Synchronize,
        PrepareWorldReload, CommitWorldReload, FinishWorldReload};

    static AnomalyStatusV1 ANOMALY_CALL Synchronize(void* user) noexcept {
        auto& self = *static_cast<Impl*>(user);
        if (self.options.compatibility_mode) return Error(ANOMALY_STATUS_V1_CONFLICT);
        try {
            std::scoped_lock operation(self.operation_mutex);
            if (self.stopped) return SyncError("mod runtime is stopped");
            if (self.world_reload) return SyncError("world reload is in progress");
            const auto desired = self.ApplyLocked(true);
            std::scoped_lock lock(self.mutex);
            if (!self.last_error.empty()) return SyncError(self.last_error);
            if (!self.conflicting_mods.empty())
                return SyncError("overlapping resources: " + *self.conflicting_mods.begin());
            if (self.world_reload_pending) return ReloadRequired();
            std::size_t mounted{};
            for (const auto& entry : self.entries) if (entry.state == PakModState::Mounted) {
                ++mounted;
                if (std::none_of(desired.begin(), desired.end(), [&](const auto& want) {
                    return want.id == entry.id && want.file == entry.file && want.order == entry.order && want.fingerprint == entry.fingerprint;
                })) return SyncError("could not replace or unmount " + entry.id + ": " + entry.message);
            }
            if (mounted == desired.size()) return Error(ANOMALY_STATUS_V1_OK);
            const auto missing = std::find_if(desired.begin(), desired.end(), [&](const auto& want) {
                return !self.containers.contains(want.id);
            });
            if (missing == desired.end()) return SyncError("mounted container set does not match selection");
            const auto failure = std::find_if(self.entries.begin(), self.entries.end(), [&](const auto& entry) {
                return entry.id == missing->id && !entry.message.empty();
            });
            return SyncError(missing->id + " [" + Narrow(missing->file.filename()) + "]: " +
                (failure == self.entries.end() ? "container is not mounted" : failure->message));
        } catch (const std::exception& error) { return SyncError(error.what()); }
        catch (...) { return Error(ANOMALY_STATUS_V1_FAILED); }
    }

    static AnomalyStatusV1 SyncError(std::string_view message, std::uint32_t code = ANOMALY_STATUS_V1_UNAVAILABLE) noexcept {
        auto status = Error(code);
        try {
            auto& buffer = g_sync_message.Get();
            buffer.assign(message);
            status.message = {buffer.data(), buffer.size()};
        } catch (...) {}
        return status;
    }
    static AnomalyStatusV1 ReloadRequired() noexcept {
        auto status = SyncError("reload the world to apply the selected mod scripts");
        status.code = ANOMALY_STATUS_V1_CONFLICT;
        return status;
    }

    static std::string Copy(AnomalyStringViewV1 value) {
        if ((!value.data && value.size) || value.size > 65536) throw std::runtime_error("invalid mod key");
        std::string result(value.data ? value.data : "", value.size);
        if (result.find('\0') != std::string::npos) throw std::runtime_error("invalid mod key");
        return result;
    }
    static AnomalyStatusV1 Error(std::uint32_t code) { return {code, 0, {}}; }
    static std::uint32_t ANOMALY_CALL Mode(void* user) noexcept { return static_cast<Impl*>(user)->options.compatibility_mode ? 1u : 0u; }
    CatalogSnapshot Catalog(std::uint64_t* revision = nullptr, HotStates* states = nullptr) {
        std::scoped_lock lock(operation_mutex);
        if (stopped) throw std::runtime_error("mod service stopped");
        const auto settings = ReadSettings();
        auto catalog = catalog_cache.Read(ResolvePakModDirectory(settings, default_mod_directory), settings);
        if (revision) *revision = catalog_cache.Revision();
        if (states && !world_reload && catalog == hot_catalog) *states = hot_states;
        return catalog;
    }
    static AnomalyStatusV1 ANOMALY_CALL Enumerate(void* user, AnomalyModVisitorV1 visitor, void* visitor_user) noexcept {
        if (!visitor) return Error(ANOMALY_STATUS_V1_INVALID_ARGUMENT);
        try {
            std::uint64_t revision{};
            HotStates states;
            const auto catalog = static_cast<Impl*>(user)->Catalog(&revision, &states);
            for (const auto& row : *catalog) {
                if (row.restricted) continue;
                std::string vehicles, groups;
                for (const auto& vehicle : row.vehicles) { if (!vehicles.empty()) vehicles += ", "; vehicles += vehicle; }
                for (const auto& group : row.resource_groups) { if (!groups.empty()) groups += ", "; groups += group; }
                const auto view = [](const std::string& s) { return AnomalyStringViewV1{s.data(), s.size()}; };
                const AnomalyModEntryV1 entry{sizeof(entry), row.enabled, row.disabled_files, row.index_complete,
                    view(row.key), view(row.name), view(vehicles), view(row.analysis_error), view(groups),
                    view(row.parent_folder), revision, states[row.key]};
                if (!visitor(visitor_user, &entry)) break;
            }
            return Error(0);
        } catch (...) { return Error(ANOMALY_STATUS_V1_FAILED); }
    }
    static AnomalyStatusV1 Change(Impl& self, const std::string& key, bool enabled) {
        std::scoped_lock lock(self.operation_mutex);
        if (self.stopped) return Error(ANOMALY_STATUS_V1_UNAVAILABLE);
        if (self.world_reload) return SyncError("world reload is in progress");
        if (self.options.compatibility_mode) return Error(ANOMALY_STATUS_V1_CONFLICT);
        UpdatePakModSettings(self.options.settings_paths, [&](auto& document) {
            if (document.empty()) document = self.ReadSettings();
            if (PakModCompatibilityMode(document)) throw std::runtime_error("mode changed; restart required");
            const auto catalog = self.catalog_cache.Read(
                ResolvePakModDirectory(document, self.default_mod_directory), document);
            const auto selected = std::find_if(catalog->begin(), catalog->end(), [&](const auto& row) { return row.key == key; });
            if (selected == catalog->end()) throw std::runtime_error("mod no longer exists");
            if (enabled && selected->disabled_files) throw std::runtime_error("restore disabled filenames in Launcher first");
            SelectPakMod(document, *catalog, key, enabled);
        });
        return Error(0);
    }
    static AnomalyStatusV1 ANOMALY_CALL SetEnabled(void* user, AnomalyStringViewV1 key, std::uint32_t enabled) noexcept {
        if (enabled > 1) return Error(ANOMALY_STATUS_V1_INVALID_ARGUMENT);
        try { return Change(*static_cast<Impl*>(user), Copy(key), enabled != 0); }
        catch (...) { return Error(ANOMALY_STATUS_V1_FAILED); }
    }
    static AnomalyStatusV1 ANOMALY_CALL Assets(void* user, AnomalyStringViewV1 key, AnomalyModAssetVisitorV1 visitor, void* data) noexcept {
        if (!visitor) return Error(ANOMALY_STATUS_V1_INVALID_ARGUMENT);
        try {
            const auto catalog = static_cast<Impl*>(user)->Catalog(); const auto id = Copy(key);
            for (const auto& row : *catalog) if (row.key == id && !row.restricted) {
                if (!row.index_complete) return Error(ANOMALY_STATUS_V1_UNAVAILABLE);
                for (const auto& asset : row.assets) if (asset.starts_with("/game/") && (asset.ends_with(".uasset") || asset.ends_with(".umap"))) {
                    const auto path = asset.substr(0, asset.find_last_of('.'));
                    if (!visitor(data, {path.data(), path.size()})) break;
                }
                return Error(0);
            }
            return Error(ANOMALY_STATUS_V1_NOT_FOUND);
        } catch (...) { return Error(ANOMALY_STATUS_V1_FAILED); }
    }

    static AnomalyStatusV1 ANOMALY_CALL PrepareWorldReload(void* user, AnomalyModAssetVisitorV1 visitor,
        void* visitor_user, AnomalyGenerationHandleV1* token) noexcept {
        if (!visitor || !token) return Error(ANOMALY_STATUS_V1_INVALID_ARGUMENT);
        *token = {};
        auto& self = *static_cast<Impl*>(user);
        try {
            std::vector<std::string> packages;
            AnomalyGenerationHandleV1 prepared{};
            {
                std::scoped_lock operation(self.operation_mutex);
                if (self.stopped || self.options.compatibility_mode || !self.options.prepare_world_reload || !self.options.is_game_thread)
                    return Error(ANOMALY_STATUS_V1_UNAVAILABLE);
                if (self.world_reload) return SyncError("world reload is already prepared");
                WorldReloadPlan plan;
                plan.previous_directory = self.options.mod_directory;
                plan.previous_layout = self.layout_.load();
                struct RestoreDirectory {
                    Impl& self; WorldReloadPlan& plan; bool keep{};
                    ~RestoreDirectory() {
                        if (keep) return;
                        { std::scoped_lock lock(self.mutex); self.options.mod_directory = plan.previous_directory; }
                        self.layout_.store(plan.previous_layout);
                    }
                } restore{self, plan};
                plan.desired = self.Desired();
                if (!self.conflicting_mods.empty()) return SyncError("resolve overlapping mods before reloading the world");
                if (const auto failure = self.PrepareMount(); !failure.empty()) return SyncError(failure);
                std::set<std::filesystem::path> sources;
                const auto mounted = self.Mounted();
                for (auto& want : plan.desired) {
                    const auto memory = self.memory_containers.find(want.id);
                    const auto old = std::find_if(mounted.begin(), mounted.end(), [&](const auto& entry) {
                        return entry.id == want.id && entry.file == want.file && entry.fingerprint == want.fingerprint;
                    });
                    if (memory != self.memory_containers.end() && old != mounted.end()) {
                        want.mount_file = memory->second.file; want.memory_files = memory->second.memory_files;
                    } else self.PrepareContainer(want);
                    sources.insert(want.mount_file);
                }
                const std::vector<std::filesystem::path> selected(sources.begin(), sources.end());
                for (const auto& entry : mounted) sources.insert(self.MountedSource(entry));
                if (self.options.mounted_files) {
                    const auto native = self.options.mounted_files(self.platform_file);
                    if (!native) return SyncError("mounted package list unavailable for world reload");
                    const auto root = self.EngineDirectoryKey(self.options.mod_directory);
                    const auto defaults = self.EngineDirectoryKey(self.default_mod_directory);
                    for (const auto& entry : *native) {
                        if (self.OwnsContainer(entry.container)) continue;
                        const auto path = self.EnginePathKey(entry.filename);
                        if ((path.starts_with(root) || path.starts_with(defaults)) &&
                            std::none_of(sources.begin(), sources.end(), [&](const auto& source) {
                                return self.EnginePathKey(source) == path;
                            })) sources.insert(std::filesystem::path(path));
                    }
                }
                // Keep the inspected file generation stable throughout travel. The native
                // commit only touches prepared engine containers; no directory/catalog I/O.
                std::set<std::filesystem::path> pinned;
                const auto pin = [&](const std::filesystem::path& source) {
                    if (FindMemoryFile(source)) return;
                    auto stem = source.stem().wstring();
                    std::transform(stem.begin(), stem.end(), stem.begin(), [](wchar_t c) { return std::towlower(c); });
                    if (!std::filesystem::is_regular_file(source))
                        throw std::runtime_error("a mounted mod was removed; restore its files before world reload");
                    for (const auto& entry : std::filesystem::directory_iterator(source.parent_path())) {
                        auto name = entry.path().filename().wstring();
                        std::transform(name.begin(), name.end(), name.begin(), [](wchar_t c) { return std::towlower(c); });
                        if (!name.starts_with(stem + L".") && !name.starts_with(stem + L"_s")) continue;
                        const auto ext = LowerAscii(entry.path().extension().string());
                        if (ext != ".pak" && ext != ".utoc" && ext != ".ucas" && ext != ".sig") continue;
                        if (!pinned.insert(entry.path()).second) continue;
                        const auto file = CreateFileW(entry.path().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                        if (file == INVALID_HANDLE_VALUE) throw std::runtime_error("cannot pin mod files for world reload");
                        plan.inputs.emplace_back(file, [](void* handle) { CloseHandle(handle); });
                    }
                };
                for (const auto& source : sources) pin(source);
                const std::vector<std::filesystem::path> source_files(sources.begin(), sources.end());
                for (auto& want : plan.desired)
                    want.parent_sources = self.InspectMod(want.mount_file, selected,
                        Ue5ModCompatibilityPolicy::WorldReload, mounted).parent_sources;
                try {
                    if (self.incomplete_history)
                        throw std::runtime_error("old mod package identities unavailable; restart required");
                    packages = self.options.prepare_world_reload(source_files, self.options.mod_directory);
                }
                catch (...) {
                    self.SaveStartupSelection(plan.desired);
                    self.PublishStatus();
                    throw;
                }
                prepared = plan.token = {++self.reload_sequence, 1};
                restore.keep = true;
                self.world_reload.emplace(std::move(plan));
                self.world_reload_active = true;
                self.status_dirty = true;
            }
            try {
                for (const auto& path : packages) if (!visitor(visitor_user, {path.data(), path.size()})) {
                    static_cast<void>(FinishWorldReload(user, prepared));
                    return Error(ANOMALY_STATUS_V1_CANCELLED);
                }
            } catch (...) {
                static_cast<void>(FinishWorldReload(user, prepared));
                throw;
            }
            try {
                std::scoped_lock operation(self.operation_mutex);
                self.SaveStartupSelection(self.world_reload->desired);
                self.PublishStatus();
            } catch (...) { static_cast<void>(FinishWorldReload(user, prepared)); throw; }
            *token = prepared;
            return Error(0);
        } catch (const std::exception& error) { return SyncError(error.what()); }
        catch (...) { return Error(ANOMALY_STATUS_V1_FAILED); }
    }

    static AnomalyStatusV1 ANOMALY_CALL CommitWorldReload(void* user, AnomalyGenerationHandleV1 token) noexcept {
        auto& self = *static_cast<Impl*>(user);
        try {
            if (!self.options.is_game_thread || !self.options.is_game_thread())
                return Error(ANOMALY_STATUS_V1_UNAVAILABLE);
            std::unique_lock operation(self.operation_mutex, std::try_to_lock);
            if (!operation || self.stopped) return Error(ANOMALY_STATUS_V1_UNAVAILABLE);
            if (!self.world_reload || self.world_reload->token.id != token.id || self.world_reload->token.generation != token.generation)
                return Error(ANOMALY_STATUS_V1_NOT_FOUND);
            if (self.world_reload->committed) return Error(ANOMALY_STATUS_V1_CONFLICT);
            self.world_reload->committed = true;
            self.check_startup_selection = self.startup_pending = false;
            // A partial native failure must never resume ordinary hot reconciliation.
            self.full_fidelity = true;
            self.hot_catalog.reset();
            { std::scoped_lock lock(self.mutex); self.staged_mods.clear(); }
            self.world_reload_pending = true;
            self.world_reload_failed = true;
            self.status_dirty = true;
            if (!self.ReleaseBatch(self.Mounted()).empty())
                return SyncError("could not release old containers for world reload", ANOMALY_STATUS_V1_FAILED);
            self.ReleaseUnownedMounts(self.world_reload->desired);
            self.MountPrepared(self.world_reload->desired, false);
            self.PruneRemoved(self.world_reload->desired);
            const auto mounted = self.Mounted();
            if (mounted.size() != self.world_reload->desired.size() ||
                std::any_of(self.world_reload->desired.begin(), self.world_reload->desired.end(), [&](const auto& want) {
                    return !self.containers.contains(want.id);
                })) return SyncError("some original mod containers could not be mounted; retry world reload", ANOMALY_STATUS_V1_FAILED);
            self.world_reload_pending = false;
            self.world_reload_failed = false;
            self.reconcile_pending = false;
            return Error(0);
        } catch (const std::exception& error) { return SyncError(error.what(), ANOMALY_STATUS_V1_FAILED); }
        catch (...) { return Error(ANOMALY_STATUS_V1_FAILED); }
    }

    static AnomalyStatusV1 ANOMALY_CALL FinishWorldReload(void* user, AnomalyGenerationHandleV1 token) noexcept {
        auto& self = *static_cast<Impl*>(user);
        try {
            std::scoped_lock operation(self.operation_mutex);
            if (!self.world_reload || self.world_reload->token.id != token.id || self.world_reload->token.generation != token.generation)
                return Error(ANOMALY_STATUS_V1_NOT_FOUND);
            if (!self.world_reload->committed) {
                { std::scoped_lock lock(self.mutex); self.options.mod_directory = self.world_reload->previous_directory; }
                self.layout_.store(self.world_reload->previous_layout);
            }
            self.world_reload.reset();
            self.world_reload_active = false;
            self.reconcile_pending = true;
            self.status_dirty = true;
            return Error(0);
        } catch (...) { return Error(ANOMALY_STATUS_V1_FAILED); }
    }

    void Log(const LogLevel level, std::string_view message) noexcept {
        if (!options.log) return;
        try {
            options.log(level, message);
        } catch (...) {
        }
    }

    [[nodiscard]] std::filesystem::path ConfigPath() const {
        return options.settings_paths.empty() ? options.runtime_root / L"config" / kPakModConfigName
                                             : options.settings_paths.front();
    }

    nlohmann::json ReadSettings() const {
        return ReadPakModSettings(std::filesystem::exists(ConfigPath())
            ? ConfigPath().parent_path().parent_path() : options.runtime_root);
    }

    [[nodiscard]] std::filesystem::path StatusPath() const {
        return options.runtime_root / L"state" / kPakModStatusName;
    }

    std::filesystem::path StartupPath() const {
        return ConfigPath().parent_path().parent_path() / L"state" / L"pak-mod-startup.json";
    }

    std::string GameModuleStamp() const {
        std::uint64_t size{};
        const auto stamp = FileStamp(options.game_module_file, &size);
        if (!stamp || !size) return {};
        return Narrow(options.game_module_file) + ":" + std::to_string(stamp) + ":" + std::to_string(size);
    }

    // Both callers have completed WorldReload inspection of the entire selection,
    // even when computing the old world's dependency closure subsequently failed.
    void SaveStartupSelection(const std::vector<DesiredPak>& desired) {
        if (desired.empty() && !std::filesystem::exists(StartupPath())) {
            restart_prepared = false;
            return;
        }
        nlohmann::json document{{"schemaVersion", 1}, {"gameModuleStamp", GameModuleStamp()}, {"mods", nlohmann::json::array()}};
        for (const auto& want : desired)
            document["mods"].push_back({{"id", want.id}, {"file", Narrow(want.file)}, {"order", want.order},
                {"fingerprint", want.fingerprint}});
        const auto path = StartupPath();
        std::filesystem::create_directories(path.parent_path());
        ReliableStorage storage(path.parent_path().wstring());
        const auto text = document.dump(2);
        if (!storage.WriteAtomic(path.filename().wstring(), std::as_bytes(std::span(text))))
            throw std::runtime_error("cannot save full mod startup selection");
        restart_prepared = !desired.empty();
    }

    bool StartupOpen() const {
        return options.process_startup && (!options.startup_open || options.startup_open());
    }

    // The engine keeps a mounted container open, so a replacement can only land after the unmount
    // below. Resolving lazily also keeps this usable before the platform file chain exists.
    [[nodiscard]] std::uintptr_t Engine() {
        if (platform_file != 0) return platform_file;
        if (!options.resolve_pak_platform_file) return 0;
        const auto resolved = options.resolve_pak_platform_file();
        std::scoped_lock lock(mutex);
        platform_file = resolved;
        return platform_file;
    }

    // ------------------------------------------------------------------ desired set

    [[nodiscard]] std::uint32_t DefaultOrder(std::uint32_t index) const {
        if (index > (std::numeric_limits<std::uint32_t>::max)() - options.base_order)
            throw std::runtime_error("default pak order overflow");
        return options.base_order + index;
    }

    void CollectDirectory(std::vector<DesiredPak>& desired) const {
        std::error_code error;
        if (!std::filesystem::exists(options.mod_directory)) return;
        std::vector<std::filesystem::path> files;
        for (auto it = std::filesystem::recursive_directory_iterator(options.mod_directory);
             it != std::filesystem::recursive_directory_iterator{}; ++it) {
            const auto& item = *it;
            const auto attributes = GetFileAttributesW(item.path().c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES) {
                throw std::runtime_error("cannot inspect mod path: " + Narrow(item.path()));
            }
            if (IsDisabledName(LowerAscii(Narrow(item.path().filename()))) ||
                (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                it.disable_recursion_pending();
                continue;
            }
            if (!item.is_regular_file()) continue;
            if (!IsContainerFile(item.path())) continue;
            if (files.size() >= kMaximumScanFiles) throw std::runtime_error("too many pak files");
            files.push_back(item.path());
        }
        std::sort(files.begin(), files.end());
        std::uint32_t index{};
        for (const auto& file : files) {
            DesiredPak entry{};
            entry.stamp = FileStamp(file, &entry.bytes);
            if (entry.stamp == 0) continue;
            entry.id = DefaultId(file);
            entry.file = std::filesystem::absolute(file).lexically_normal();
            entry.fingerprint = ContainerFingerprint(entry.file);
            entry.order = DefaultOrder(index);
            desired.push_back(std::move(entry));
            ++index;
        }
    }

    [[nodiscard]] std::string DefaultId(const std::filesystem::path& file) const {
        auto path = std::filesystem::absolute(file).lexically_normal().lexically_relative(
            std::filesystem::absolute(options.mod_directory).lexically_normal());
        path.replace_extension();
        auto id = Narrow(path);
        std::replace(id.begin(), id.end(), '\\', '/');
        return id;
    }

    [[nodiscard]] std::string ModKey(const std::filesystem::path& file) const {
        const auto root = EngineDirectoryKey(options.mod_directory);
        const auto path = EnginePathKey(file);
        if (!path.starts_with(root)) return {};
        const auto relative = NarrowText(path.substr(root.size()));
        std::string logical;
        for (std::size_t begin = 0; begin <= relative.size();) {
            auto end = relative.find('/', begin);
            if (end == std::string::npos) end = relative.size();
            auto name = relative.substr(begin, end - begin);
            if (!logical.empty()) logical += '/';
            if (IsDisabledName(LowerAscii(name))) name.resize(name.size() - 9);
            logical += name;
            begin = end + 1;
        }
        // A container in the mods directory is a mod of its own and keys by its own file name, which
        // is how the catalogue spells it.
        const auto loose = [&] {
            const auto dot = logical.rfind('.');
            return dot == std::string::npos ? logical : logical.substr(0, dot) + ".pak";
        };
        const auto layout = layout_.load();
        if (!layout) {
            const auto slash = logical.find('/');
            return slash == std::string::npos ? loose() : logical.substr(0, slash + 1);
        }
        const auto folder = layout->Root(logical);
        return folder.empty() ? loose() : folder + "/";
    }

    bool Restricted(const std::filesystem::path& file, const std::vector<PakModCatalogEntry>& catalog) const {
        // Match physical paths with Windows casing; ASCII selection keys cannot represent every
        // case-equivalent Unicode spelling accepted by an explicit manifest or CLI path.
        for (const auto& row : catalog)
            for (const auto& container : row.containers)
                if (CompareStringOrdinal(container.c_str(), -1, file.c_str(), -1, TRUE) == CSTR_EQUAL)
                    return row.restricted;
        if (ModKey(file).empty()) return PakModFileRestricted(file);
        throw std::runtime_error("container is absent from the mod catalog");
    }

    // One walk of the mods tree per planned set, keyed the way the catalogue keys it. A folder that
    // only groups mods is a category on both sides, so a mod filed in one keeps its own key instead
    // of the folder's, and a selection stored for either still reaches every container under it.
    std::set<std::string> BuildLayout() {
        auto layout = std::make_shared<PakModLayout>();
        std::vector<std::string> logical_containers;
        const auto root = std::filesystem::absolute(options.mod_directory).lexically_normal();
        std::error_code error;
        if (std::filesystem::is_directory(root, error)) {
            std::size_t scanned{};
            for (auto it = std::filesystem::recursive_directory_iterator(root, error);
                 it != std::filesystem::recursive_directory_iterator{}; ++it) {
                if (++scanned > 20000) throw std::runtime_error("mod directory exceeds scan limit");
                const auto attributes = GetFileAttributesW(it->path().c_str());
                if (attributes == INVALID_FILE_ATTRIBUTES) continue;
                if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                    it.disable_recursion_pending();
                    continue;
                }
                if (!it->is_regular_file()) continue;
                std::string logical;
                for (const auto& part : it->path().lexically_relative(root)) {
                    if (!logical.empty()) logical += '/';
                    auto wide = part.wstring();
                    std::transform(wide.begin(), wide.end(), wide.begin(),
                        [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
                    auto name = NarrowText(wide);
                    if (IsDisabledName(LowerAscii(name))) name.resize(name.size() - 9);
                    logical += name;
                }
                const auto extension = std::filesystem::u8path(logical).extension();
                if (extension == L".anomod" || extension == L".pak" || extension == L".utoc" || extension == L".ucas" ||
                    extension == L".sig" || PakModShippedFile(logical))
                    layout->AddOwnerFile(logical);
                if (extension == L".anomod" || extension == L".pak" || extension == L".utoc") logical_containers.push_back(std::move(logical));
            }
        }
        // Count distinct logical mods across the complete tree, including disabled files and
        // mods omitted by a manifest. Container count must not turn one multi-pak mod into namesakes.
        std::set<std::string> mod_keys;
        for (const auto& logical : logical_containers) {
            const auto folder = layout->Root(logical);
            mod_keys.insert(folder.empty() ? logical.substr(0, logical.rfind('.')) + ".pak" : folder + "/");
        }
        layout_.store(std::move(layout));
        return mod_keys;
    }

    // `config/pak-mods.json` is optional. When it lists containers it is authoritative, which
    // lets a launcher point at a staged replacement without renaming anything under a live game.
    bool CollectManifest(std::vector<DesiredPak>& desired, const nlohmann::json& parsed) {
        const bool configured_enabled = parsed.value("enabled", true);
        {
            std::scoped_lock lock(mutex);
            enabled = configured_enabled;
        }
        if (!configured_enabled) { external_changes.clear(); return true; }
        const auto mods = parsed.find("mods");
        if (mods == parsed.end()) { external_changes.clear(); return false; }
        if (!mods->is_array()) throw std::runtime_error("mods must be an array");
        if (mods->size() > kMaximumScanFiles) throw std::runtime_error("too many manifest entries");
        {
            std::scoped_lock lock(mutex);
            configuration_source = "manifest";
        }
        const auto mod_root = EngineDirectoryKey(options.mod_directory);
        std::set<std::filesystem::path> external_directories;
        std::uint32_t index{};
        for (const auto& item : *mods) {
            std::string relative;
            std::string id;
            std::uint32_t order{};
            if (item.is_string()) {
                relative = item.get<std::string>();
            } else if (item.is_object()) {
                relative = item.value("pak", std::string{});
                id = item.value("id", std::string{});
                if (const auto field = item.find("order"); field != item.end()) {
                    if (!field->is_number_integer() || field->get<std::int64_t>() < 0 ||
                        field->get<std::uint64_t>() > (std::numeric_limits<std::uint32_t>::max)()) {
                        throw std::runtime_error("invalid pak order");
                    }
                    order = field->get<std::uint32_t>();
                }
            }
            if (relative.empty()) throw std::runtime_error("manifest entry has no pak path");
            std::filesystem::path file = Widen(relative);
            if (file.is_relative()) file = options.mod_directory / file;
            std::error_code error;
            if (!std::filesystem::is_regular_file(file, error)) {
                throw std::runtime_error("manifest entry is missing: " + Narrow(file));
            }
            if (!IsContainerFile(file)) throw std::runtime_error("manifest entry is not a pak file");
            ValidatePakModLocation(file, default_mod_directory);
            const auto path = EnginePathKey(std::filesystem::absolute(file));
            if (!path.starts_with(mod_root)) {
                const auto directory = std::filesystem::path(path).parent_path();
                external_directories.insert(directory);
                if (!external_changes.contains(directory)) {
                    auto monitor = std::make_unique<DirectoryChangeMonitor>();
                    // Arm before reading the fingerprint so a concurrent replacement is not lost.
                    static_cast<void>(monitor->Changed(directory));
                    external_changes.emplace(directory, std::move(monitor));
                }
            }
            DesiredPak entry{};
            entry.stamp = FileStamp(file, &entry.bytes);
            if (entry.stamp == 0) throw std::runtime_error("cannot read manifest entry: " + Narrow(file));
            entry.file = std::filesystem::absolute(file).lexically_normal();
            entry.fingerprint = ContainerFingerprint(entry.file);
            entry.id = id.empty() ? DefaultId(file) : std::move(id);
            entry.order = order == 0 ? DefaultOrder(index) : order;
            desired.push_back(std::move(entry));
            ++index;
        }
        // Keep watching excluded manifest entries too: an external replacement can make one eligible.
        std::erase_if(external_changes, [&](const auto& entry) { return !external_directories.contains(entry.first); });
        return true;
    }

    [[nodiscard]] std::vector<DesiredPak> Desired(CatalogSnapshot* selection = nullptr) {
        const auto settings = ReadSettings();
        if (PakModCompatibilityMode(settings) != options.compatibility_mode)
            throw std::runtime_error("pak loading mode changed; restart the game to apply it");
        const auto states = ReadPakModStates(settings);
        // Validate even when no containers exist; a corrupt selection must never unload the set.
        ValidatePakModStates(states);
        // A patch mod ships the same body as the mod it patches, so the player can ask for the
        // overlapping mounts to be kept: the engine's effective read priority selects shared paths.
        const bool force_load = PakModForceLoad(settings);
        const auto directory = ResolvePakModDirectory(settings, default_mod_directory);
        if (EnginePathKey(directory) != EnginePathKey(default_mod_directory) &&
            !std::filesystem::is_directory(directory))
            throw std::runtime_error("custom mod directory is unavailable: " + Narrow(directory));
        {
            std::scoped_lock lock(mutex);
            options.mod_directory = directory;
            enabled = true;
            configuration_source = "scan";
            last_error.clear();
            conflicting_mods.clear();
            forced_conflicts.clear();
        }
        std::vector<DesiredPak> desired;
        // Keyed before the set is planned: the conflict pass compares these keys with the catalogue's
        // and the mount paths need them when a mod is frozen or replaced.
        const auto mod_keys = BuildLayout();
        if (!CollectManifest(desired, settings)) {
            desired.clear();
            CollectDirectory(desired);
        }
        // Reserve slots before applying ON/OFF. Toggling one mod must not change
        // higher priorities and remount every subsequent container.
        AssignMountOrders(desired);
        // A selection is stored under the mod's path, so a folder moved by hand leaves it behind.
        // Resolving the leftover entry by mod name is what keeps a switched-off variant off: reading
        // it as enabled would mount it again, and the conflict it was switched off for would return.
        std::map<std::string, std::size_t> mod_names;
        for (const auto& key : mod_keys) ++mod_names[PakModSelectionName(key)];
        const PakModSelections selections(states);
        std::erase_if(desired, [&](const DesiredPak& entry) {
            auto relative = Narrow(entry.file.lexically_relative(
                std::filesystem::absolute(options.mod_directory).lexically_normal()));
            std::replace(relative.begin(), relative.end(), '\\', '/');
            if (LowerAscii(entry.file.extension().string()) == ".anomod")
                relative.replace(relative.size() - 7, 7, ".pak");
            const auto name = PakModSelectionName(ModKey(entry.file));
            return !selections.Enabled(NormalizePakModKey(std::move(relative)), name, mod_names[name] == 1);
        });
        // Validate only the effective mount set, after master switch and explicit manifest filtering.
        // An unselected variant on disk must never prevent disabling all mods.
        if (!enabled) desired.clear();
        std::set<std::string> conflicts;
        if (!desired.empty()) {
            const auto catalog = catalog_cache.Read(options.mod_directory, settings);
            if (selection) *selection = catalog;
            std::erase_if(desired, [&](const auto& pak) {
                return PakModNameRestricted(pak.id) || Restricted(pak.file, *catalog);
            });
            std::set<std::string> selected_keys;
            for (const auto& pak : desired) selected_keys.insert(ModKey(pak.file));
            std::vector<const PakModCatalogEntry*> active;
            for (const auto& row : *catalog) {
                if (selected_keys.contains(NormalizePakModKey(row.key))) active.push_back(&row);
            }
            for (std::size_t i = 0; i < active.size(); ++i)
                for (std::size_t j = i + 1; j < active.size(); ++j)
                    if (PakModsConflict(*active[i], *active[j])) {
                        conflicts.insert(NormalizePakModKey(active[i]->key));
                        conflicts.insert(NormalizePakModKey(active[j]->key));
                    }
        }
        std::set<std::string> ids;
        std::set<std::wstring> paths;
        for (const auto& entry : desired) {
            auto path = entry.file.wstring();
            std::transform(path.begin(), path.end(), path.begin(),
                [](wchar_t value) { return static_cast<wchar_t>(std::towlower(value)); });
            if (!ids.insert(entry.id).second || !paths.insert(path).second) {
                throw std::runtime_error("duplicate pak id or path: " + entry.id);
            }
        }
        std::scoped_lock lock(mutex);
        if (force_load) {
            // Keep both containers; the engine's effective read priority selects their shared paths.
            // The set is still reported so the state file says what is being overridden.
            forced_conflicts = std::move(conflicts);
        } else {
            conflicting_mods = std::move(conflicts);
        }
        if (!conflicting_mods.empty()) {
            // Freeze only the conflicting mods at their currently mounted versions. Other
            // selections and file replacements must still reach the engine in this pass.
            std::erase_if(desired, [&](const auto& pak) { return conflicting_mods.contains(ModKey(pak.file)); });
            for (const auto& entry : entries)
                if (entry.state == PakModState::Mounted && conflicting_mods.contains(ModKey(entry.file))) {
                    desired.push_back({entry.id, entry.file, entry.order, entry.bytes, entry.stamp, entry.fingerprint});
                    desired.back().mount_order = entry.mount_order;
                }
        }
        if (!enabled) {
            desired.clear();
        }
        return desired;
    }

    // ------------------------------------------------------------------ engine calls

    std::string PrepareMount() {
        const std::uintptr_t engine = Engine();
        if (engine == 0 || !options.mount_pak) return "pak platform file is unavailable";
        EnsureCacheVerify();
        if (options.apply_cache_verify && cache_verify_state != CacheVerifyState::Detoured) {
            return "cache verification support is unavailable";
        }
        if (signature_state != SignatureState::Cleared && options.clear_signature_requirement) {
            signature_state = options.clear_signature_requirement(engine)
                ? SignatureState::Cleared
                : SignatureState::Unavailable;
            Log(signature_state == SignatureState::Cleared
                    ? LogLevel::Info
                    : LogLevel::Warning,
                signature_state == SignatureState::Cleared
                    ? "pak_mods.signature_requirement=cleared"
                    : "pak_mods.signature_requirement=unavailable");
        }
        if (options.clear_signature_requirement && signature_state != SignatureState::Cleared) {
            return "signature support is unavailable";
        }
        return {};
    }

    void PrepareContainer(DesiredPak& desired) {
        desired.mount_file = desired.file;
        if (LowerAscii(desired.file.extension().string()) != ".anomod") {
            desired.pak_only = IsPakFileContainer(desired.file);
            return;
        }
        auto package = std::make_shared<ModContainerView>(desired.file);
        auto filename = desired.file.filename(); filename.replace_extension(L".pak");
        desired.mount_file = MemoryFileDirectory(desired.file.parent_path()) / filename;
        std::vector<MemoryFile> files;
        for (const auto [part, extension] : {std::pair{ModContainerPart::Pak, L".pak"},
                {ModContainerPart::Utoc, L".utoc"}, {ModContainerPart::Ucas, L".ucas"}}) {
            auto path = desired.mount_file; path.replace_extension(extension);
            files.push_back({path, package, package->Bytes(part)});
        }
        desired.memory_files = std::make_shared<MemoryFileSet>(std::move(files));
    }

    PakModMountOutcome Mount(const DesiredPak& desired) {
        Ue5PakMountRequest request{};
        request.pak_file = desired.mount_file.wstring();
        request.order = desired.mount_order;
        request.mount_point = options.mount_point;
        request.pak_only = desired.pak_only;

        {
            // Announced before the engine call: if that call takes the process down, the last line
            // in the log still says which container was being mounted.
            std::scoped_lock lock(mutex);
            if (announced_mounts.insert(desired.id).second) {
                Log(LogLevel::Info,
                    "pak_mods.mount_enter id=" + desired.id +
                        " order=" + std::to_string(desired.order) +
                        (request.pak_only ? " mode=pak" : " mode=container"));
            }
        }
        return options.mount_pak(platform_file, request);
    }

    bool Unmount(const std::filesystem::path& file) {
        const std::uintptr_t engine = Engine();
        if (engine == 0 || !options.unmount_pak) return false;
        return options.unmount_pak(engine, file.wstring());
    }

    // ------------------------------------------------------------------ reconcile

    std::wstring EnginePathKey(const std::filesystem::path& file) const {
        auto path = file;
        if (path.is_relative()) {
            if (options.engine_base_directory.empty()) throw std::runtime_error("engine base directory unavailable");
            path = options.engine_base_directory / path;
        }
        auto key = path.lexically_normal().generic_wstring();
        std::transform(key.begin(), key.end(), key.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
        return key;
    }

    std::wstring EngineDirectoryKey(const std::filesystem::path& directory) const {
        auto key = EnginePathKey(directory);
        if (!key.ends_with(L'/')) key += L'/';
        return key;
    }

    bool OwnsContainer(std::uintptr_t container) const {
        return std::any_of(containers.begin(), containers.end(), [&](const auto& own) {
            return own.second == container;
        });
    }

    std::filesystem::path MountedSource(const PakModEntrySnapshot& entry) const {
        const auto memory = memory_containers.find(entry.id);
        return memory == memory_containers.end() ? entry.file : memory->second.file;
    }

    void RememberPackages(const std::filesystem::path& file) {
        if (!options.remember_world_packages || world_reload || stopped) return;
        try { options.remember_world_packages(file); }
        catch (const std::exception& error) {
            incomplete_history = true;
            Log(LogLevel::Warning, "pak_mods.reload_history_incomplete " + std::string(error.what()));
        }
    }

    void ReleaseUnownedMounts(const std::vector<DesiredPak>& desired,
        const std::set<std::wstring>& preserved = {}) {
        const auto engine = Engine();
        if (!engine || !options.mounted_files || !options.unmount_pak)
            throw std::runtime_error("mounted pak list unavailable");
        ++mounted_list_reads;
        const auto mounted = options.mounted_files(engine);
        if (!mounted) throw std::runtime_error("cannot read mounted pak list");
        const auto root = EngineDirectoryKey(options.mod_directory);
        const auto native_root = EngineDirectoryKey(default_mod_directory);
        std::set<std::wstring> requested;
        for (const auto& entry : desired) requested.insert(EnginePathKey(entry.file));
        for (const auto& file : *mounted) {
            // Strong references identify our own entries even when another mount uses an alias
            // of the same filename. Never infer ownership from the path alone.
            if (OwnsContainer(file.container)) continue;
            const auto path = EnginePathKey(file.filename);
            if (!path.starts_with(root) && !path.starts_with(native_root) && !requested.contains(path)) continue;
            if (preserved.contains(path)) continue;
            // Startup mounts of a conflicting mod are frozen too. Do not tear them down
            // merely to process an unrelated mod's replacement.
            if (conflicting_mods.contains(ModKey(std::filesystem::path(path)))) continue;
            // Unmount compares the stored filename literally. Use the native spelling, which
            // may be relative, and also remove startup mounts excluded by the saved selection.
            RememberPackages(std::filesystem::path(path));
            if (!options.unmount_pak(engine, file.filename))
                throw std::runtime_error("cannot release startup pak: " + NarrowText(file.filename));
            { std::scoped_lock lock(mutex); ++unmounts; }
            Log(LogLevel::Info, "pak_mods.startup_unmounted file=" + NarrowText(file.filename));
        }
    }

    [[nodiscard]] std::vector<PakModEntrySnapshot> Mounted() const {
        std::vector<PakModEntrySnapshot> result;
        std::scoped_lock lock(mutex);
        for (const auto& entry : entries) {
            if (entry.state == PakModState::Mounted) result.push_back(entry);
        }
        return result;
    }

    // Normal reads need no diagnostic allocation or runtime lock. Report exceptional attribution
    // only once and cap the session total so logging cannot stall the engine's I/O completion.
    void ReportCacheVerify(const Ue5PakCacheVerifySample& sample) noexcept {
        if (sample.element == 1) return;
        try {
            {
                std::scoped_lock lock(mutex);
                if (cache_verify_reports.size() >= kMaximumVerifyReports ||
                    !cache_verify_reports.insert({sample.cache, sample.container, sample.index, sample.element}).second) return;
            }
            const std::string_view state = sample.element == 0   ? std::string_view{"null"}
                : sample.element == 1                            ? std::string_view{"set"}
                                                                 : std::string_view{"unreadable"};
            char text[256]{};
            const int written = std::snprintf(text, sizeof(text),
                "pak_mods.cache_verify id=0x%llX container=0x%llX handle=0x%llX index=%u "
                "tag=0x%08X element=%.*s request=%u",
                static_cast<unsigned long long>(sample.cache),
                static_cast<unsigned long long>(sample.container),
                static_cast<unsigned long long>(sample.handle), sample.index, sample.tag,
                static_cast<int>(state.size()), state.data(), sample.request);
            if (written <= 0) return;
            Log(LogLevel::Warning,
                std::string_view(text,
                    (std::min)(static_cast<std::size_t>(written), sizeof(text) - 1)));
        } catch (...) {
        }
    }

    static void __fastcall CacheVerifyThunk(
        void* context, const Ue5PakCacheVerifySample& sample) noexcept {
        static_cast<Impl*>(context)->ReportCacheVerify(sample);
    }

    // Installs before any mount; missing support blocks new mounts and is retried after Profile startup.
    void EnsureCacheVerify() {
        if (cache_verify_state == CacheVerifyState::Detoured) return;
        if (!options.apply_cache_verify) return;
        std::uintptr_t target{};
        const Ue5PakCacheVerifyStatus status =
            options.apply_cache_verify(&Impl::CacheVerifyThunk, this, target);
        const bool detoured = status == Ue5PakCacheVerifyStatus::Detoured ||
            status == Ue5PakCacheVerifyStatus::AlreadyInstalled;
        // The Profile may not be ready on the first poll. Retry unavailable bindings.
        const auto previous = cache_verify_state;
        cache_verify_state = detoured ? CacheVerifyState::Detoured : CacheVerifyState::Unavailable;
        if (previous == cache_verify_state) return;
        std::string line{"pak_mods.cache_verify="};
        line += status == Ue5PakCacheVerifyStatus::Detoured     ? "detoured"
            : status == Ue5PakCacheVerifyStatus::AlreadyInstalled ? "already"
                                                                  : "unavailable";
        if (detoured && target != 0) {
            char address[32]{};
            std::snprintf(address, sizeof(address), " target=0x%llX",
                static_cast<unsigned long long>(target));
            line += address;
        }
        Log(detoured ? LogLevel::Info : LogLevel::Warning, line);
    }

    void Apply(bool force = true) {
        std::scoped_lock operation_lock(operation_mutex);
        static_cast<void>(ApplyLocked(force));
    }

    Ue5ModInspection InspectMod(const std::filesystem::path& file,
        const std::vector<std::filesystem::path>& sources, Ue5ModCompatibilityPolicy policy,
        std::span<const PakModEntrySnapshot> outgoing = {}) {
        if (!options.inspect_mod) return {};
        return options.inspect_mod(file, sources, {options.mod_directory, outgoing}, policy);
    }

    // A new mod can turn a running leaf Blueprint into a parent.
    bool ExistingLeavesSafe(const std::vector<PakModEntrySnapshot>& mounted,
        const std::vector<std::filesystem::path>& sources, const std::vector<DesiredPak>* desired = nullptr) {
        for (const auto& entry : mounted) {
            if (!entry.checked_peers) continue;
            // Reordering an existing parent schedules a remount, but its old
            // classes are still resident and must also be checked against new peers.
            if (desired && std::none_of(desired->begin(), desired->end(), [&](const auto& want) {
                    return want.file == entry.file && want.fingerprint == entry.fingerprint;
                })) continue;
            if (InspectMod(MountedSource(entry), sources, Ue5ModCompatibilityPolicy::Hot).requires_world_reload)
                return false;
        }
        return true;
    }

    // A folder is one mod even when it ships several paks. An external manifest
    // entry has no catalog key and must not group every other external file with it.
    std::string SelectionKey(const std::filesystem::path& file) const {
        auto key = ModKey(file);
        return key.empty() ? NarrowText(EnginePathKey(file)) : key;
    }

    // Propagate a deferred provider to its consumers, including indirect imports.
    // Merely importing the same game asset does not couple two otherwise independent mods.
    void HoldDependencies(const std::vector<DesiredPak>& candidates,
        const std::vector<Ue5ModInspection>& inspections, HotStates& held) const {
        if (held.empty()) return;
        std::map<std::uint64_t, std::vector<std::size_t>> providers;
        std::map<std::filesystem::path, std::size_t> sources;
        std::vector<std::string> keys;
        for (std::size_t i{}; i < candidates.size(); ++i) {
            keys.push_back(SelectionKey(candidates[i].file));
            sources.emplace(candidates[i].mount_file, i);
            for (const auto id : inspections[i].packages) providers[id].push_back(i);
        }
        std::map<std::string, std::set<std::string>> consumers;
        for (std::size_t i{}; i < candidates.size(); ++i) {
            const auto link = [&](std::uint64_t id) {
                if (const auto found = providers.find(id); found != providers.end())
                    for (auto index : found->second)
                        if (keys[index] != keys[i]) consumers[keys[index]].insert(keys[i]);
            };
            for (auto id : inspections[i].packages) link(id); // overlapping replacements, even with forceLoad
            for (auto id : inspections[i].imports) link(id);
            // A rejected replacement may still have an older version mounted
            // at the same path, but no inspection result of its own.
            for (const auto& parent : candidates[i].parent_sources)
                if (const auto found = sources.find(parent); found != sources.end())
                    consumers[keys[found->second]].insert(keys[i]);
        }
        std::vector<std::string> pending;
        for (const auto& [key, state] : held) pending.push_back(key);
        while (!pending.empty()) {
            auto key = std::move(pending.back());
            pending.pop_back();
            for (const auto& consumer : consumers[key])
                if (held.try_emplace(consumer, held.at(key)).second) pending.push_back(consumer);
        }
    }

    std::vector<DesiredPak> ApplyLocked(bool force) {
        if (stopped) return {};
        if (world_reload) {
            if (status_dirty.exchange(false)) PublishStatus();
            return {};
        }
        // Consume each source independently, even on a forced pass. Nothing in the mounted set can
        // change on an ordinary idle poll, so avoid discovery, conflict checks and the engine pak lock.
        bool changed = mod_changes.Changed(options.mod_directory);
        changed = settings_changes.Changed(ConfigPath().parent_path()) || changed;
        const auto fallback = options.runtime_root / L"config";
        if (fallback != ConfigPath().parent_path())
            changed = fallback_settings_changes.Changed(fallback) || changed;
        for (auto& [directory, monitor] : external_changes)
            changed = monitor->Changed(directory) || changed;
        if (!force && !changed && !reconcile_pending) return {};
        hot_catalog.reset();
        hot_states.clear();
        reconcile_pending = true;
        ++reconcile_passes;
        if (full_fidelity) {
            // After a world commit, future script changes also require teardown.
            try {
                auto desired = Desired();
                const auto mounted = Mounted();
                const bool pending = world_reload_failed ||
                    mounted.size() != desired.size() ||
                    std::any_of(desired.begin(), desired.end(), [&](const auto& want) {
                        return std::none_of(mounted.begin(), mounted.end(), [&](const auto& have) {
                            return have.id == want.id && have.file == want.file && have.order == want.order &&
                                have.fingerprint == want.fingerprint;
                        });
                    });
                world_reload_pending = pending;
                if (world_reload_failed) {
                    std::scoped_lock lock(mutex);
                    last_error = "full reload failed; retry world reload";
                }
                reconcile_pending = false;
                PublishStatus();
                return desired;
            } catch (const std::exception& error) {
                { std::scoped_lock lock(mutex); last_error = error.what(); }
                PublishStatus(); return {};
            }
        }
        if (options.compatibility_mode) {
            PublishStatus();
            return {};
        }
        // Before the first mount of the session, exactly like the signature requirement: the detour has
        // to be in place before the engine can schedule a verification for a container we mounted.
        std::vector<DesiredPak> desired;
        CatalogSnapshot selection;
        const auto previous_directory = options.mod_directory;
        const auto previous_layout = layout_.load();
        try {
            desired = Desired(&selection);
            if (check_startup_selection) {
                std::map<std::string, const nlohmann::json*> saved;
                for (const auto& row : startup_selection.at("mods"))
                    saved.emplace(row.at("id").get<std::string>(), &row);
                startup_choices.clear();
                for (const auto& item : desired) {
                    const auto found = saved.find(item.id);
                    if (found == saved.end()) continue;
                    const auto& row = *found->second;
                    if (row.at("file") == Narrow(item.file) && row.at("order") == item.order &&
                        row.value("fingerprint", "") == item.fingerprint)
                        startup_choices.push_back(item);
                }
                // A stale or missing member invalidates the batch. Mounting just
                // the rest would put the session into full fidelity prematurely.
                if (startup_choices.size() != saved.size()) startup_choices.clear();
                startup_selection.clear();
                check_startup_selection = false;
                restart_prepared = startup_pending = !startup_choices.empty();
            }
            if (startup_pending) {
                // Platform discovery may retry, but never admit a newly selected generation
                // or carry the startup privilege past the first Game dispatch.
                const auto unchanged = [&](const DesiredPak& saved) {
                    return std::any_of(desired.begin(), desired.end(), [&](const DesiredPak& item) {
                        return item.id == saved.id && item.file == saved.file && item.order == saved.order &&
                            item.fingerprint == saved.fingerprint;
                    });
                };
                if (!StartupOpen() || !std::all_of(startup_choices.begin(), startup_choices.end(), unchanged)) {
                    // No unmasked startup container has been mounted; fall back to normal hot loading.
                    startup_pending = false;
                    restart_prepared = false;
                    startup_choices.clear();
                }
            }
            const bool switching_directory = EnginePathKey(previous_directory) != EnginePathKey(options.mod_directory);
            if (switching_directory) {
                // Validate the new selection first, then drain every old mount before its directory
                // can become the baseline for compatibility checks or share ids with the new set.
                const auto failure = ReleaseBatch(Mounted());
                PruneRemoved({});
                if (!failure.empty()) throw std::runtime_error("cannot switch mod directory: " + failure);
                std::scoped_lock lock(mutex);
                announced_mounts.clear();
            }
        } catch (const std::exception& error) {
            {
                std::scoped_lock lock(mutex);
                options.mod_directory = previous_directory;
                last_error = error.what();
            }
            layout_.store(previous_layout);
            PublishStatus();
            return {};
        }
        try {
            // Prepare before adopting a working startup mount, so unavailable signature/cache
            // support cannot remove it and then prevent its replacement from mounting.
            if (!desired.empty()) {
                const auto error = PrepareMount();
                if (!error.empty()) throw std::runtime_error(error);
            }
        } catch (const std::exception& error) {
            { std::scoped_lock lock(mutex); last_error = error.what(); }
            PublishStatus();
            return {};
        }
        const bool startup = startup_pending;
        const bool staged_extras = startup && startup_choices.size() != desired.size();
        if (startup) {
            // One admission only. Even a partial failure must not reopen this window.
            startup_pending = false;
            desired = std::move(startup_choices);
        }
        std::vector<PakModEntrySnapshot> releases;
        std::vector<DesiredPak> to_mount;
        {
            std::scoped_lock lock(mutex);
            const auto entry_for = [&](std::string_view id) -> PakModEntrySnapshot* {
                for (auto& entry : entries) {
                    if (entry.id == id) return &entry;
                }
                return nullptr;
            };
            for (const auto& candidate : desired) {
                PakModEntrySnapshot* existing = entry_for(candidate.id);
                const bool same_file = existing != nullptr &&
                    existing->file == candidate.file && existing->stamp == candidate.stamp &&
                    existing->bytes == candidate.bytes && existing->order == candidate.order &&
                    existing->fingerprint == candidate.fingerprint && existing->mount_order == candidate.mount_order;
                if (same_file && (existing->state == PakModState::Mounted ||
                                     existing->state == PakModState::Released ||
                                     (existing->native_fault && !force))) {
                    continue;
                }
                if (existing != nullptr && existing->state == PakModState::Mounted) {
                    releases.push_back(*existing);
                }
                to_mount.push_back(candidate);
            }
            for (const auto& entry : entries) {
                if (entry.state != PakModState::Mounted) continue;
                const bool wanted = std::any_of(desired.begin(), desired.end(),
                    [&](const DesiredPak& candidate) { return candidate.id == entry.id; });
                if (!wanted) releases.push_back(entry);
            }
        }
        std::vector<std::filesystem::path> sources;
        HotStates held;
        std::set<std::wstring> preserved;
        bool refused{};
        const auto refuse = [&](const DesiredPak& candidate, const std::exception& error) {
            refused = true;
            held[SelectionKey(candidate.file)] = ANOMALY_MOD_HOT_V1_FAILED;
            RecordMountResult(candidate, {}, "compatibility preflight failed: " + std::string(error.what()),
                "pak_mods.compatibility_refused");
        };
        // Open every memory-backed sibling before inspecting any candidate.
        for (auto& candidate : to_mount) {
            try {
                PrepareContainer(candidate);
                sources.push_back(candidate.mount_file);
            } catch (const std::exception& error) {
                candidate.mount_file.clear();
                refuse(candidate, error);
            }
        }
        const auto mounted_before = Mounted();
        for (const auto& entry : mounted_before)
            if (std::none_of(releases.begin(), releases.end(), [&](const auto& old) { return old.id == entry.id; }))
                sources.push_back(MountedSource(entry));
        std::vector<Ue5ModInspection> inspections(to_mount.size());
        for (std::size_t i{}; i < to_mount.size(); ++i) {
            auto& candidate = to_mount[i];
            if (candidate.mount_file.empty()) continue;
            try {
                auto& inspection = inspections[i];
                inspection = InspectMod(candidate.mount_file, sources,
                    startup ? Ue5ModCompatibilityPolicy::ValidatedStartup : Ue5ModCompatibilityPolicy::Hot, releases);
                candidate.checked_peers = inspection.checked_peers;
                candidate.parent_sources = std::move(inspection.parent_sources);
                if (inspection.requires_world_reload)
                    held.try_emplace(SelectionKey(candidate.file), ANOMALY_MOD_HOT_V1_RELOAD_REQUIRED);
            } catch (const std::exception& error) { refuse(candidate, error); }
        }
        if (startup && (refused || !StartupOpen())) {
            // Never commit a partial preflight. Retry the selection through normal hot loading.
            restart_prepared = false;
            reconcile_pending = true;
            PublishStatus();
            return desired;
        }
        if (!startup && !to_mount.empty()) {
            HoldDependencies(to_mount, inspections, held);
            sources.clear();
            for (const auto& entry : mounted_before) sources.push_back(MountedSource(entry));
            const auto mounted_count = sources.size();
            for (const auto& candidate : to_mount)
                if (!held.contains(SelectionKey(candidate.file))) sources.push_back(candidate.mount_file);
            bool isolate{};
            try {
                isolate = sources.size() > mounted_count && !ExistingLeavesSafe(mounted_before, sources, &desired);
            } catch (const std::exception&) {
                // A malformed reference can fail only when checked against a resident class.
                isolate = true;
            }
            if (isolate) {
                // Keep each accepted addition in the next check so even a combination
                // that changes a running leaf into a parent cannot slip through.
                sources.resize(mounted_count);
                for (const auto& candidate : to_mount) {
                    const auto key = SelectionKey(candidate.file);
                    if (held.contains(key)) continue;
                    sources.push_back(candidate.mount_file);
                    try {
                        if (ExistingLeavesSafe(mounted_before, sources, &desired)) continue;
                        held.emplace(key, ANOMALY_MOD_HOT_V1_RELOAD_REQUIRED);
                    } catch (const std::exception& error) { refuse(candidate, error); }
                    sources.pop_back();
                }
                HoldDependencies(to_mount, inspections, held);
            }
        }
        if (selection && !held.empty()) {
            // Enabling a variant may have switched off its predecessor. Keep that
            // mount until the replacement is safe, even if the ids differ.
            for (const auto& row : *selection) {
                const auto blocked = held.find(row.key);
                if (blocked == held.end() || !row.enabled) continue;
                for (const auto& old : *selection)
                    if (!old.enabled && PakModsConflict(row, old)) {
                        held.try_emplace(old.key, blocked->second);
                        for (const auto& file : old.containers) preserved.insert(EnginePathKey(file));
                    }
            }
        }
        // A retained parent can itself depend on a mount visited earlier.
        bool retained_parent{};
        do {
            retained_parent = false;
            for (const auto& entry : mounted_before) {
                if (entry.parent_sources.empty()) continue;
                if (!held.contains(SelectionKey(entry.file)) && std::any_of(releases.begin(), releases.end(),
                        [&](const auto& old) { return old.id == entry.id; })) continue;
                for (const auto& old : releases) {
                    if (!UsesParent(entry, MountedSource(old))) continue;
                    if (!held.try_emplace(SelectionKey(old.file), ANOMALY_MOD_HOT_V1_FAILED).second) continue;
                    retained_parent = true;
                    std::scoped_lock lock(mutex);
                    if (last_error.empty()) last_error = old.id + " is required by " + entry.id;
                }
            }
            if (retained_parent) HoldDependencies(to_mount, inspections, held);
        } while (retained_parent);
        std::set<std::string> staged;
        std::set<std::string> held_ids;
        for (const auto& candidate : to_mount) {
            const auto blocked = held.find(SelectionKey(candidate.file));
            if (blocked == held.end()) continue;
            held_ids.insert(candidate.id);
            preserved.insert(EnginePathKey(candidate.file));
            if (blocked->second == ANOMALY_MOD_HOT_V1_RELOAD_REQUIRED) staged.insert(candidate.id);
        }
        try {
            ReleaseUnownedMounts(desired, preserved);
        } catch (const std::exception& error) {
            { std::scoped_lock lock(mutex); last_error = error.what(); }
            Log(LogLevel::Warning, "pak_mods.startup_release_failed reason=" + std::string(error.what()));
            PublishStatus(); return desired;
        }
        std::erase_if(releases, [&](const auto& entry) {
            return held_ids.contains(entry.id) || held.contains(SelectionKey(entry.file));
        });
        const auto release_error = ReleaseBatch(std::move(releases));
        // A failed release could leave a conflicting variant active under another id.
        if (release_error.empty()) {
            std::erase_if(to_mount, [&](const auto& candidate) { return held_ids.contains(candidate.id); });
            MountPrepared(to_mount, startup);
        } else {
            std::scoped_lock lock(mutex);
            if (last_error.empty()) last_error = release_error;
        }
        // Admission can also close between preflight and the first mount.
        const bool retry_hot = startup && !full_fidelity;
        if (retry_hot) restart_prepared = false;
        PruneRemoved(desired);
        // Ordinary failures retry; native faults require a changed file or an explicit operation.
        reconcile_pending = retry_hot || !release_error.empty() || refused;
        if (!startup && release_error.empty() && selection) {
            hot_states = std::move(held);
            for (const auto& row : *selection)
                if (!row.enabled) hot_states.try_emplace(row.key, ANOMALY_MOD_HOT_V1_APPLIED);
            for (const auto& want : desired) {
                const auto key = SelectionKey(want.file);
                if (held_ids.contains(want.id) || conflicting_mods.contains(key)) continue;
                if (!containers.contains(want.id)) hot_states[key] = ANOMALY_MOD_HOT_V1_FAILED;
                else hot_states.try_emplace(key, ANOMALY_MOD_HOT_V1_APPLIED);
            }
            hot_catalog = std::move(selection);
        }
        {
            std::scoped_lock lock(mutex);
            reconcile_pending = reconcile_pending || std::any_of(entries.begin(), entries.end(),
                [](const auto& entry) { return entry.state == PakModState::Failed && !entry.native_fault; });
        }
        const bool startup_incomplete = startup && full_fidelity && (staged_extras || Mounted().size() != desired.size());
        {
            std::scoped_lock lock(mutex);
            world_reload_pending = startup_incomplete || !staged.empty();
            staged_mods = std::move(staged);
        }
        PublishStatus();
        return desired;
    }

    void SetEntryState(std::string_view id, const PakModState state, std::string message) {
        std::scoped_lock lock(mutex);
        for (auto& entry : entries) {
            if (entry.id != id) continue;
            entry.state = state;
            entry.message = std::move(message);
            return;
        }
    }

    static bool UsesParent(const PakModEntrySnapshot& entry, const std::filesystem::path& source) {
        return std::find(entry.parent_sources.begin(), entry.parent_sources.end(), source) != entry.parent_sources.end();
    }

    // Release children first, including after a retry changed the order of the
    // entries. An unsuccessful unmount leaves its ancestors in use.
    std::string ReleaseBatch(std::vector<PakModEntrySnapshot> pending) {
        std::string error;
        while (!pending.empty()) {
            const auto before = pending.size();
            std::string blocked;
            std::erase_if(pending, [&](const auto& entry) {
                const auto source = MountedSource(entry);
                for (const auto& child : entries) {
                    if (child.state != PakModState::Mounted || !UsesParent(child, source)) continue;
                    blocked = entry.id + " is required by " + child.id;
                    return false;
                }
                if (!ReleaseEntry(entry) && error.empty())
                    error = entry.id + " [" + Narrow(entry.file.filename()) + "]: engine refused to unmount the container";
                return true;
            });
            if (pending.size() == before) return error.empty() ? blocked : error;
        }
        return error;
    }

    bool ReleaseEntry(const PakModEntrySnapshot& entry) {
        const auto found = containers.find(entry.id);
        const bool source_present = found != containers.end();
        const auto memory_mount = memory_containers.find(entry.id);
        const bool unmounted = !source_present || Unmount(memory_mount == memory_containers.end() ? entry.file : memory_mount->second.file);
        if (unmounted && source_present) {
            if (found != containers.end() && options.release_container) {
                options.release_container(found->second);
            }
            std::scoped_lock lock(mutex);
            ++unmounts;
            // The container object the mount produced is gone with the unmount, so nothing may keep
            // pointing at it.
            containers.erase(entry.id);
            memory_containers.erase(entry.id);
        }
        // Keep ownership if the engine refuses or the unload safety barrier is unavailable;
        // reporting the entry as released would silently leave a mounted container behind.
        SetEntryState(entry.id,
            unmounted ? PakModState::Released : PakModState::Mounted,
            unmounted ? std::string{} : std::string{"engine refused unmount or async-load barrier unavailable"});
        // Failures are retried on every scan, so only a state transition is worth a log line.
        if (entry.state == PakModState::Mounted &&
            (unmounted || entry.message != "engine refused unmount or async-load barrier unavailable")) {
            Log(unmounted ? LogLevel::Info : LogLevel::Warning,
                unmounted ? "pak_mods.unmounted id=" + entry.id
                          : "pak_mods.unmount_failed id=" + entry.id);
        }
        return unmounted;
    }

    // Frameworks need not sort before their consumers on disk. A successful
    // engine mount, not a successful inspection, makes the parent available.
    void MountPrepared(const std::vector<DesiredPak>& batch, bool startup) {
        std::set<std::filesystem::path> ready;
        for (const auto& entry : Mounted()) ready.insert(MountedSource(entry));
        std::vector<const DesiredPak*> pending;
        for (const auto& entry : batch) pending.push_back(&entry);
        while (!pending.empty()) {
            const auto before = pending.size();
            for (auto& entry : pending) {
                if (!std::all_of(entry->parent_sources.begin(), entry->parent_sources.end(),
                        [&](const auto& source) { return ready.contains(source); })) continue;
                if (startup && !StartupOpen()) return;
                if (startup) full_fidelity = true;
                if (MountEntry(*entry)) ready.insert(entry->mount_file);
                entry = nullptr;
            }
            std::erase(pending, nullptr);
            if (pending.size() == before) {
                for (const auto* entry : pending)
                    RecordMountResult(*entry, {}, "required Blueprint parent is not mounted", "pak_mods.parent_unavailable");
                break;
            }
        }
    }

    bool MountEntry(const DesiredPak& desired) {
        PakModMountOutcome outcome;
        try { outcome = Mount(desired); }
        catch (const std::exception& error) { outcome.detail = error.what(); }
        // Capture while the inspected generation (including a memory-backed .anomod)
        // is still accessible. A later OFF, deletion or replacement cannot erase it.
        if (outcome.mounted && !full_fidelity) RememberPackages(desired.mount_file);
        if (outcome.mounted && desired.memory_files)
            memory_containers.insert_or_assign(desired.id, MemoryAttachment{desired.mount_file, desired.memory_files});
        else if (outcome.native_fault) RetainMemoryFiles(desired.memory_files);
        if (!outcome.mounted && outcome.detail.empty()) outcome.detail = "engine rejected the container";
        RecordMountResult(desired, outcome, outcome.detail, "pak_mods.mount_failed");
        return outcome.mounted;
    }

    void RecordMountResult(const DesiredPak& desired, const PakModMountOutcome& outcome,
        const std::string& detail, std::string_view failure_event) {
        const bool mounted = outcome.mounted;
        PakModState previous_state{PakModState::Pending};
        std::string previous_message;
        {
            std::scoped_lock lock(mutex);
            PakModEntrySnapshot* existing{};
            for (auto& entry : entries) {
                if (entry.id == desired.id) existing = &entry;
            }
            if (existing == nullptr) {
                entries.push_back(PakModEntrySnapshot{});
                existing = &entries.back();
            }
            previous_state = existing->state;
            previous_message = existing->message;
            if (mounted || previous_state != PakModState::Mounted) {
                existing->id = desired.id;
                existing->file = desired.file;
                existing->order = desired.order;
                existing->mount_order = desired.mount_order;
                existing->checked_peers = desired.checked_peers;
                existing->parent_sources = desired.parent_sources;
                existing->bytes = desired.bytes;
                existing->stamp = desired.stamp;
                existing->fingerprint = desired.fingerprint;
                existing->state = mounted ? PakModState::Mounted : PakModState::Failed;
                existing->native_fault = outcome.native_fault;
                if (mounted) {
                    ++mounts;
                    containers.insert_or_assign(desired.id, outcome.container);
                }
            }
            existing->message = detail;
            if (!mounted && last_error.empty()) {
                last_error = desired.id + " [" + Narrow(desired.file.filename()) + "]: " + detail;
            }
            if (previous_state == existing->state && previous_message == existing->message) {
                return;  // A retried attempt that ends in the same place is not news.
            }
        }
        if (mounted) {
            Log(LogLevel::Info, "pak_mods.mounted id=" + desired.id + " order=" +
                    std::to_string(desired.order));
        } else {
            Log(LogLevel::Warning, std::string(failure_event) + " id=" + desired.id +
                " file=" + Narrow(desired.file) + " reason=" + detail);
        }
    }

    void PruneRemoved(const std::vector<DesiredPak>& desired) {
        std::scoped_lock lock(mutex);
        std::erase_if(entries, [&](const PakModEntrySnapshot& entry) {
            if (entry.state == PakModState::Mounted) return false;
            if (std::any_of(desired.begin(), desired.end(),
                    [&](const DesiredPak& candidate) { return candidate.id == entry.id; })) {
                return false;
            }
            containers.erase(entry.id);
            return true;
        });
    }

    // ------------------------------------------------------------------ status

    [[nodiscard]] nlohmann::json SnapshotJson() const {
        nlohmann::json result = nlohmann::json::object();
        std::scoped_lock lock(mutex);
        result["schemaVersion"] = 1;
        result["pid"] = GetCurrentProcessId();
        result["mode"] = options.compatibility_mode ? "compatibility" : "hot";
        result["modsDirectory"] = Narrow(options.mod_directory);
        result["residentAssetsReloaded"] = false;
        result["fullFidelity"] = full_fidelity.load();
        result["restartPrepared"] = restart_prepared.load();
        result["worldReloadActive"] = world_reload_active.load();
        result["worldReloadPending"] = world_reload_pending.load();
        if (!staged_mods.empty()) result["worldReloadMods"] = staged_mods;
        result["worldReloadFailed"] = world_reload_failed.load();
        result["enabled"] = enabled;
        result["available"] = platform_file != 0;
        result["source"] = configuration_source;
        result["mods"] = nlohmann::json::array();
        for (const auto& entry : entries) {
            nlohmann::json item = nlohmann::json::object();
            item["id"] = entry.id;
            item["file"] = Narrow(entry.file);
            item["order"] = entry.order;
            item["bytes"] = entry.bytes;
            item["state"] = std::string(StateName(entry.state));
            if (!entry.message.empty()) item["message"] = entry.message;
            if (entry.native_fault) item["nativeFault"] = true;
            result["mods"].push_back(std::move(item));
        }
        result["mounts"] = mounts;
        result["unmounts"] = unmounts;
        if (!last_error.empty()) result["lastError"] = last_error;
        else if (world_reload_pending)
            result["lastError"] = "mod selection is staged; reload the world to apply it";
        if (!forced_conflicts.empty()) result["forcedConflicts"] = forced_conflicts;
        if (!conflicting_mods.empty()) {
            result["conflicts"] = conflicting_mods;
            if (last_error.empty()) {
                std::string names;
                for (const auto& key : conflicting_mods) {
                    if (!names.empty()) names += " / ";
                    names += key;
                }
                result["lastError"] = "conflicting enabled mods: " + names;
            }
        }
        return result;
    }

    void PublishStatus() const noexcept {
        try {
            const std::string text = SnapshotJson().dump(2) + "\n";
            // Keep the temporary file and rename in the same critical section; cache only success.
            std::scoped_lock lock(publish_mutex);
            if (text == published_status) return;
            const auto path = StatusPath();
            std::error_code error;
            std::filesystem::create_directories(path.parent_path(), error);
            const auto temporary = path.parent_path() / (path.filename().wstring() + L".tmp-" +
                std::to_wstring(GetCurrentProcessId()));
            {
                std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
                if (!output) return;
                output << text;
                output.flush();
                if (!output) {
                    output.close();
                    static_cast<void>(DeleteFileW(temporary.c_str()));
                    return;
                }
            }
            if (MoveFileExW(temporary.c_str(), path.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) published_status = text;
        } catch (...) {
        }
    }

    // ------------------------------------------------------------------ commands

    [[nodiscard]] static nlohmann::json Failure(std::string message) {
        nlohmann::json result = nlohmann::json::object();
        result["ok"] = false;
        result["error"] = std::move(message);
        return result;
    }

    [[nodiscard]] std::string ExecuteRelease(const std::string& id) {
        std::optional<PakModEntrySnapshot> target;
        {
            std::scoped_lock lock(mutex);
            for (const auto& entry : entries) {
                if (entry.id == id && entry.state == PakModState::Mounted) target = entry;
            }
        }
        if (!target) return Failure("no mounted container with that id").dump();
        if (const auto failure = ReleaseBatch({*target}); !failure.empty()) {
            PublishStatus();
            return Failure(failure).dump();
        }
        PublishStatus();
        return SnapshotJson().dump();
    }

    [[nodiscard]] std::string ExecuteMount(const std::string& relative, std::uint32_t order) {
        std::filesystem::path file = Widen(relative);
        if (file.is_relative()) file = options.mod_directory / file;
        std::error_code error;
        if (!std::filesystem::is_regular_file(file, error)) {
            return Failure("container is missing: " + Narrow(file)).dump();
        }
        DesiredPak desired{};
        desired.stamp = FileStamp(file, &desired.bytes);
        if (!IsContainerFile(file)) return Failure("container must be a pak file").dump();
        desired.id = DefaultId(file);
        desired.file = std::filesystem::absolute(file).lexically_normal();
        ValidatePakModLocation(desired.file, default_mod_directory);
        static_cast<void>(BuildLayout());
        const auto catalog = catalog_cache.Read(options.mod_directory, ReadSettings());
        if (Restricted(desired.file, *catalog)) return Failure("mod is restricted").dump();
        desired.fingerprint = ContainerFingerprint(desired.file);
        desired.order = order == 0 ? options.base_order : order;
        const auto mounted = Mounted();
        std::uint32_t minimum{}, maximum = INT32_MAX - 1;
        for (const auto& entry : mounted) {
            if (entry.id == desired.id || entry.file == desired.file) continue;
            if (entry.order <= desired.order) minimum = (std::max)(minimum, entry.mount_order + 1);
            else {
                if (entry.mount_order == 0) return Failure("no lower mod priority available").dump();
                maximum = (std::min)(maximum, entry.mount_order - 1);
            }
        }
        if (minimum > maximum) return Failure("cannot insert this priority without reordering mounted mods").dump();
        desired.mount_order = std::clamp(desired.order, minimum, maximum);
        if (const auto failure = PrepareMount(); !failure.empty()) return Failure(failure).dump();
        PrepareContainer(desired);
        std::vector<std::filesystem::path> sources{desired.mount_file};
        for (const auto& entry : mounted) sources.push_back(MountedSource(entry));
        const auto inspection = InspectMod(desired.mount_file, sources, Ue5ModCompatibilityPolicy::Hot);
        if (inspection.requires_world_reload || !ExistingLeavesSafe(mounted, sources))
            return Failure("Blueprint change requires world reload").dump();
        ReleaseUnownedMounts({desired});
        // Replacing a mounted container needs the release first; the engine would otherwise hold
        // two containers under one path.
        for (const auto& entry : mounted)
            if (entry.id == desired.id || entry.file == desired.file)
                if (const auto failure = ReleaseBatch({entry}); !failure.empty()) return Failure(failure).dump();
        desired.checked_peers = inspection.checked_peers;
        desired.parent_sources = inspection.parent_sources;
        MountEntry(desired);
        PublishStatus();
        return SnapshotJson().dump();
    }

    // Re-runs the post-mount priming read for one mounted entry. Diagnostic: it reports the stage and
    // changes no state, so it can be repeated from the pipe while the game runs.
    [[nodiscard]] std::string ExecutePrime(const std::string& id) {
        std::uintptr_t container{};
        {
            std::scoped_lock lock(mutex);
            const auto found = containers.find(id);
            if (found == containers.end()) {
                return Failure("no mounted container with that id").dump();
            }
            container = found->second;
        }
        if (!options.prime_pak) return Failure("pak priming is unavailable").dump();
        const std::uintptr_t engine = Engine();
        if (engine == 0) return Failure("the pak platform file is unavailable").dump();
        const PakModPrimeOutcome outcome = options.prime_pak(engine, container);
        // Same rule as the mount path: "ok" may only appear under the success tag.
        const bool stage_ok = outcome.stage == "ok";
        const bool primed = outcome.primed && stage_ok;
        const std::string stage =
            outcome.primed == stage_ok ? outcome.stage : std::string{"inconsistent-report"};
        nlohmann::json result = nlohmann::json::object();
        result["ok"] = primed;
        result["id"] = id;
        result["stage"] = stage;
        result["detail"] = outcome.detail;
        Log(primed ? LogLevel::Info : LogLevel::Warning,
            std::string(primed ? "pak_mods.primed id=" : "pak_mods.prime_failed id=") + id +
                " stage=" + stage + ' ' + outcome.detail);
        return result.dump();
    }

    void Run(std::stop_token stop) noexcept {
        std::mutex wait_mutex;
        std::condition_variable_any wake;
        while (!stop.stop_requested()) {
            try {
                Apply(false);
            } catch (...) {
                Log(LogLevel::Warning, "pak_mods.scan_failed");
            }
            try {
                const auto interval = (std::max)(options.poll_interval, std::chrono::milliseconds(50));
                std::unique_lock lock(wait_mutex);
                wake.wait_for(lock, stop, interval, [] { return false; });
                if (stop.stop_requested()) break;
            } catch (...) {
                Log(LogLevel::Warning, "pak_mods.watcher_failed");
                return;
            }
        }
    }

    void StopWorker() noexcept {
        if (!worker.joinable()) return;
        worker.request_stop();
        worker.join();
    }

    void UnmountAll() {
        static_cast<void>(ReleaseBatch(Mounted()));
        PublishStatus();
    }
};

PakModRuntime::PakModRuntime(PakModRuntimeOptions options)
    : impl_(std::make_unique<Impl>(std::move(options))) {}

PakModRuntime::~PakModRuntime() { Stop(); }

bool PakModRuntime::Start() {
    std::scoped_lock worker_lock(impl_->worker_mutex);
    std::scoped_lock operation_lock(impl_->operation_mutex);
    if (impl_->stopped) return false;
    if (impl_->options.compatibility_mode) {
        impl_->PublishStatus();
        return true;
    }
    if (impl_->worker.joinable()) return true;
    impl_->worker =
        std::jthread([impl = impl_.get()](std::stop_token stop) { impl->Run(stop); });
    return impl_->worker.joinable();
}

void PakModRuntime::Stop() noexcept {
    std::scoped_lock worker_lock(impl_->worker_mutex);
    if (impl_->shutdown_complete) return;
    try {
        {
            std::scoped_lock lock(impl_->operation_mutex);
            impl_->stopped = true;
        }
        impl_->StopWorker();
        std::scoped_lock lock(impl_->operation_mutex);
        impl_->UnmountAll();
    } catch (...) {
        impl_->Log(LogLevel::Warning, "pak_mods.stop_failed");
    }
    // A failed unmount still has the engine's ownership. Drop our additional output reference
    // after stopping diagnostics instead of leaking it when the session map is destroyed.
    try {
        if (impl_->options.remove_cache_verify &&
            impl_->cache_verify_state == Impl::CacheVerifyState::Detoured)
            impl_->options.remove_cache_verify();
        std::scoped_lock operation_lock(impl_->operation_mutex);
        for (const auto& [id, container] : impl_->containers) {
            if (impl_->options.release_container) impl_->options.release_container(container);
        }
        for (const auto& [id, attachment] : impl_->memory_containers) RetainMemoryFiles(attachment.memory_files);
        impl_->memory_containers.clear();
        std::scoped_lock lock(impl_->mutex);
        impl_->containers.clear();
    } catch (...) {
        impl_->Log(LogLevel::Warning, "pak_mods.cleanup_failed");
    }
    impl_->shutdown_complete = true;
}

PakModRuntimeOptions PakModRuntime::Options() const {
    std::scoped_lock lock(impl_->operation_mutex);
    return impl_->options;
}

std::string PakModRuntime::StatusJson() const { return impl_->SnapshotJson().dump(); }
const AnomalyModsServiceV1* PakModRuntime::Service() const noexcept { return &impl_->service; }

std::string PakModRuntime::Execute(std::string_view arguments) noexcept {
    try {
        std::string_view text = arguments;
        const auto shift = [](std::string_view& input) {
            while (!input.empty() && input.front() == ' ') input.remove_prefix(1);
            if (!input.empty() && input.front() == '"') {
                input.remove_prefix(1);
                const auto end = input.find('"');
                if (end == std::string_view::npos) throw std::runtime_error("unterminated quoted argument");
                std::string token(input.substr(0, end));
                input.remove_prefix(end + 1);
                return token;
            }
            const auto space = input.find(' ');
            if (space == std::string_view::npos) {
                std::string token(input);
                input = {};
                return token;
            }
            std::string token(input.substr(0, space));
            input.remove_prefix(space + 1);
            return token;
        };
        const std::string command = shift(text);
        if (command.empty() || command == "status") return impl_->SnapshotJson().dump();
        if (command == "performance") {
            std::scoped_lock lock(impl_->operation_mutex);
            return nlohmann::json{{"ok", true}, {"reconcilePasses", impl_->reconcile_passes},
                {"mountedListReads", impl_->mounted_list_reads},
                {"catalogMetadataScans", impl_->catalog_cache.MetadataScans()},
                {"retryPending", impl_->reconcile_pending}}.dump();
        }
        if (impl_->options.compatibility_mode)
            return Impl::Failure("compatibility mode uses engine startup loading; restart required").dump();
        if (command == "reload" || command == "rescan") {
            impl_->Apply();
            return impl_->SnapshotJson().dump();
        }
        std::scoped_lock operation_lock(impl_->operation_mutex);
        if (impl_->stopped) return Impl::Failure("pak runtime is stopped").dump();
        if ((impl_->world_reload || impl_->full_fidelity || impl_->startup_pending || impl_->check_startup_selection) && command != "prime")
            return Impl::Failure("use world reload to change the full-fidelity mod selection").dump();
        // Explicit diagnostic mutations are reconciled on the next watcher pass as before.
        if (command == "unmountall" || command == "unload" || command == "release" ||
            command == "unmount" || command == "mount") {
            impl_->reconcile_pending = true;
            impl_->hot_catalog.reset();
        }
        if (command == "unmountall" || command == "unload") {
            impl_->UnmountAll();
            return impl_->SnapshotJson().dump();
        }
        const std::string name = shift(text);
        if (name.empty()) return Impl::Failure("missing container name").dump();
        if (command == "release" || command == "unmount") return impl_->ExecuteRelease(name);
        // Re-runs the priming read for one mounted container without touching the mount itself, so
        // the stage can be re-checked after a fix without restarting the game.
        if (command == "prime") return impl_->ExecutePrime(name);
        if (command == "mount") {
            std::uint32_t order{};
            const std::string order_text = shift(text);
            if (!order_text.empty()) {
                const auto [end, error] = std::from_chars(
                    order_text.data(), order_text.data() + order_text.size(), order);
                if (error != std::errc{} || end != order_text.data() + order_text.size())
                    return Impl::Failure("invalid pak order").dump();
            }
            return impl_->ExecuteMount(name, order);
        }
        return Impl::Failure("unknown pak command").dump();
    } catch (...) {
        return "{\"ok\":false,\"error\":\"pak command failed\"}";
    }
}

}  // namespace anomaly
