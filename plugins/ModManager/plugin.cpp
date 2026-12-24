#include "world_reload.hpp"
#include "visual_reload.hpp"
#include <anomaly/sdk/localization.hpp>
#include <nlohmann/json.hpp>
#include <windows.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {
using namespace anomaly::sdk;
using Reload = mod_manager::WorldReload;
using Visual = mod_manager::VisualReload;

constexpr std::string_view kSettingsId = "anomaly.mod-manager.settings";
constexpr std::string_view kSettingsSchema = R"({"type":"object","properties":{"groupByFolder":{"type":"boolean"}},"required":["groupByFolder"],"additionalProperties":false})";
constexpr std::uint32_t kSettingsVersion = 1;

struct Row {
    std::string key, name, parent_folder;
    std::vector<std::string> groups;  // the categories the mod replaces, one section per set of them
    std::string skins;                // the variants inside those categories, shown on the mod's row
    bool enabled{}, disabled{}, complete{};
    std::uint64_t revision{};
    std::uint32_t hot_state{};
    bool operator==(const Row&) const = default;
};
struct RowCollection { std::vector<Row> values; bool failed{}; };
struct AssetCollection { std::set<std::string> values; bool failed{}; };
enum class Kind { Toggle, ReloadWorld };
struct Action { Kind kind; std::vector<std::string> keys; bool enabled{}; };
struct Prepared {
    bool reload_world{};
    std::vector<std::string> packages;
    AnomalyGenerationHandleV1 transaction{};
    bool keep_mount_error{};
};

struct Context {
    Localizer localizer;
    const AnomalyHostApiV1* api{};
    const AnomalyModsServiceV1* mods{};
    const AnomalySchedulerServiceV1* scheduler{};
    const AnomalyWindowServiceV1* windows{};
    const AnomalyConfigServiceV1* config{};
    AnomalyGenerationHandleV1 task{}, window{};
    std::mutex mutex;
    bool stopping{true}, busy{}, compatibility{}, profile_valid{}, services_ready{}, visual_ready{}, catalog_seen{};
    bool settings_ready{}, group_by_folder{}, saved_group_by_folder{}, settings_save_failed{};
    const AnomalyNteSessionServiceV1* session{};
    std::map<std::string, std::set<std::string>> pending_visual;
    std::map<std::string, std::set<std::string>> visual_index;
    std::vector<Row> rows;
    std::optional<Action> action;
    std::optional<Prepared> prepared;
    std::string status, save_error;
    // The Chinese names of the categories, keyed by the container identifier they classify. The
    // table is read once at load, so the panel never touches the file system while drawing.
    std::map<std::string, std::string, std::less<>> category_names;
    // Only the draw callback owns the search and batch selection.
    std::string filter;
    std::set<std::string> selected_keys;
    mod_manager::NativeAccess native;
    Reload reload;
    Visual visual;
} g;

std::string Copy(AnomalyStringViewV1 value) { return value.data ? std::string(value.data, value.size) : std::string{}; }
std::string ErrorText(AnomalyStatusV1 value) { return value.message.size ? Copy(value.message) : std::to_string(value.code); }

AnomalyByteSpanV1 Bytes(const std::string_view text) {
    return {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()};
}

bool LoadSettings() {
    AnomalyGenerationHandleV1 schema{};
    const auto id = StringView(kSettingsId);
    if (g.config->register_schema(g.config->user, id, kSettingsVersion, Bytes(kSettingsSchema), &schema).code)
        return false;
    std::array<std::uint8_t, 128> buffer{};
    auto size = buffer.size();
    std::uint32_t version{};
    const auto status = g.config->read(g.config->user, id, &version, {buffer.data(), buffer.size()}, &size);
    if (status.code == ANOMALY_STATUS_V1_NOT_FOUND) return true;
    if (status.code || version != kSettingsVersion || size > buffer.size()) return false;
    const auto settings = nlohmann::json::parse(buffer.begin(), buffer.begin() + size, nullptr, false);
    const auto group = settings.find("groupByFolder");
    if (group == settings.end() || !group->is_boolean()) return false;
    g.saved_group_by_folder = g.group_by_folder = group->get<bool>();
    return true;
}

bool SaveSettings() {
    bool by_folder;
    {
        std::scoped_lock lock(g.mutex);
        by_folder = g.group_by_folder;
        if (by_folder == g.saved_group_by_folder) return true;
    }
    const auto document = by_folder ? R"({"groupByFolder":true})" : R"({"groupByFolder":false})";
    const bool saved = g.config->write_atomic(g.config->user, StringView(kSettingsId),
        kSettingsVersion, Bytes(document)).code == ANOMALY_STATUS_V1_OK;
    std::scoped_lock lock(g.mutex);
    if (saved) g.saved_group_by_folder = by_folder;
    g.settings_save_failed = !saved && g.group_by_folder != g.saved_group_by_folder;
    return saved;
}

std::string ParentFolder(const AnomalyModEntryV1& entry, std::string_view key) {
    if (entry.struct_size >= offsetof(AnomalyModEntryV1, parent_folder) + sizeof(entry.parent_folder))
        return Copy(entry.parent_folder);
    if (key.ends_with('/')) key.remove_suffix(1);
    const auto slash = key.rfind('/');
    return slash == std::string_view::npos ? std::string{} : std::string(key.substr(0, slash));
}
// The ABI carries the classification as `group/skin` tokens separated by ", ". The panel names the
// group in the section header and the variants on the mod's own row, so two outfits of one character
// stay one section instead of becoming a section of their own. Content directories are the only
// tokens that start with '/', which is what tells a group apart from its skin without guessing.
std::pair<std::vector<std::string>, std::string> SplitGroups(const std::string_view text) {
    std::vector<std::string> groups, skins;
    std::size_t at{};
    while (at < text.size()) {
        auto end = text.find(',', at);
        if (end == std::string_view::npos) end = text.size();
        auto token = text.substr(at, end - at);
        at = end + 1;
        while (!token.empty() && token.front() == ' ') token.remove_prefix(1);
        while (!token.empty() && token.back() == ' ') token.remove_suffix(1);
        if (token.empty()) continue;
        auto group = token;
        std::string_view skin;
        if (token.front() != '/') {
            if (const auto slash = token.find('/'); slash != std::string_view::npos) {
                group = token.substr(0, slash);
                skin = token.substr(slash + 1);
            }
        }
        const std::string value(group);
        if (std::find(groups.begin(), groups.end(), value) == groups.end()) groups.push_back(value);
        if (!skin.empty() && std::find(skins.begin(), skins.end(), skin) == skins.end())
            skins.emplace_back(skin);
    }
    std::string variants;
    for (const auto& skin : skins) {
        if (!variants.empty()) variants += " · ";
        variants += skin;
    }
    return {std::move(groups), std::move(variants)};
}
void LocalizedStatus(std::string_view key, std::string_view fallback, std::string_view detail = {}) {
    const std::array<std::string_view, 1> args{detail};
    auto text = fallback.find("{0}") == std::string_view::npos ? g.localizer.Text(key, fallback) : g.localizer.Format(key, fallback, args);
    std::scoped_lock lock(g.mutex); g.status = std::move(text);
}
void ReportMountFailure(AnomalyStatusV1 status) {
    if (status.code == ANOMALY_STATUS_V1_CONFLICT) {
        LocalizedStatus("status.world_reload_needed", "Selection saved; reload the world to apply mod logic");
        return;
    }
    if (status.message.size) {
        LocalizedStatus("status.mount_pending", "Could not apply all selected mods: {0}", Copy(status.message));
    } else {
        LocalizedStatus("status.mount_no_detail",
            "Could not apply all selected mods. Check the runtime log for details.");
    }
}
int ANOMALY_CALL Collect(void* user, const AnomalyModEntryV1* entry) noexcept {
    auto& result = *static_cast<RowCollection*>(user);
    try {
        if (!entry || entry->struct_size < offsetof(AnomalyModEntryV1, resource_groups)) {
            result.failed = true; return 0;
        }
        const auto groups = Copy(entry->struct_size >= offsetof(AnomalyModEntryV1, resource_groups) + sizeof(entry->resource_groups)
            ? entry->resource_groups : entry->vehicles);
        const auto classification = SplitGroups(groups);
        auto key = Copy(entry->key);
        auto folder = ParentFolder(*entry, key);
        result.values.push_back({std::move(key), Copy(entry->name), std::move(folder),
            classification.first, classification.second,
            entry->enabled != 0, entry->disabled_files != 0, entry->index_complete != 0,
            entry->struct_size >= offsetof(AnomalyModEntryV1, catalog_revision) + sizeof(entry->catalog_revision)
                ? entry->catalog_revision : 0,
            entry->struct_size >= offsetof(AnomalyModEntryV1, hot_state) + sizeof(entry->hot_state)
                ? entry->hot_state : 0});
        return 1;
    } catch (...) { result.failed = true; return 0; }
}
int ANOMALY_CALL CollectAsset(void* user, AnomalyStringViewV1 path) noexcept {
    auto& result = *static_cast<AssetCollection*>(user);
    try { result.values.insert(Copy(path)); return 1; }
    catch (...) { result.failed = true; return 0; }
}

// The panel groups a mod by the containers it replaces, so a section header is the identifier the
// classification matched on: `Player_051`, `Vehicle_037`, a content directory. Those identifiers are
// the classification key and never change; the names the game itself gives those actors are data, and
// the package carries the Chinese ones in `assets/mod-groups.json`. The table declares the locale it
// is written for and is read only while the UI is that locale, so an English UI keeps the generated
// "Character 051" / "Vehicle 037" spelling instead of a Chinese name.
std::wstring PackagePath(const wchar_t* relative_path) {
    std::array<wchar_t, 4096> buffer{};
    HMODULE module{};
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&PackagePath), &module) == FALSE ||
        module == nullptr)
        return {};
    const DWORD size = GetModuleFileNameW(module, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (size == 0 || size >= buffer.size()) return {};
    auto path = std::filesystem::path(std::wstring(buffer.data(), size)).parent_path() / relative_path;
    // The host may load an extended-length (\\?\) path, which does not normalize '/'.
    path.make_preferred();
    std::error_code error;
    return std::filesystem::is_regular_file(path, error) ? path.wstring() : std::wstring{};
}

// The locale the host resolved for this process; empty when the service cannot report it, which
// leaves the identifiers unnamed rather than guessing a language.
std::string ActiveLocale(const AnomalyLocalizationServiceV1* localization) {
    if (localization == nullptr || localization->locale == nullptr) return {};
    std::array<char, 32> buffer{};
    std::size_t size = buffer.size();
    if (localization->locale(localization->user, buffer.data(), &size).code != ANOMALY_STATUS_V1_OK ||
        size == 0 || size > buffer.size())
        return {};
    return std::string(buffer.data(), size - 1U);
}

void LoadCategoryNames(const std::string_view locale) {
    if (locale.empty()) return;
    const auto path = PackagePath(L"assets/mod-groups.json");
    if (path.empty()) return;
    std::ifstream stream(path, std::ios::binary);
    if (!stream) return;
    const auto document = nlohmann::json::parse(stream, nullptr, false);
    if (document.is_discarded() || !document.is_object()) return;
    const auto version = document.find("schemaVersion");
    if (version == document.end() || !version->is_number_integer() || version->get<int>() != 1) return;
    const auto named = document.find("locale");
    if (named == document.end() || !named->is_string() || named->get_ref<const std::string&>() != locale)
        return;
    const auto table = document.find("groups");
    if (table == document.end() || !table->is_object()) return;
    for (const auto& [key, value] : table->items()) {
        if (key.empty() || !value.is_string()) continue;
        auto name = value.get<std::string>();
        if (name.empty()) continue;
        g.category_names.insert_or_assign(key, std::move(name));
    }
}

void ANOMALY_CALL Worker(void*, AnomalyGenerationHandleV1) noexcept {
    try {
        g.visual.ReportStall();
        std::optional<Action> action;
        bool services_ready{}, binding_pending{}, busy{}, visual_ready{}, compatibility{};
        std::vector<Row> previous;
        {
            std::scoped_lock lock(g.mutex);
            if (g.stopping) return;
            g.task = {};
            action = std::exchange(g.action, {});
            services_ready = g.services_ready; binding_pending = g.session != nullptr;
            busy = g.busy; visual_ready = g.visual_ready; compatibility = g.compatibility;
            previous = g.rows;
        }
        SaveSettings();
        if (g.native.ReflectionAvailable() && !services_ready && !binding_pending) {
            const Host host(g.api);
            const auto session = host.Query<AnomalyNteSessionServiceV1>(ANOMALY_NTE_SESSION_SERVICE_V1_ID).get();
            if (session && g.native.BindServices(g.api)) {
                std::scoped_lock lock(g.mutex);
                g.session = session;
            }
        }

        bool ok = true;
        std::optional<AnomalyStatusV1> synchronized;
        if (action && action->kind == Kind::Toggle) {
            ok = false;
            std::string save_error;
            for (const auto& key : action->keys) {
                const auto saved = g.mods->set_enabled(g.mods->user, StringView(key), action->enabled);
                if (!saved.code) ok = true;
                else if (save_error.empty()) {
                    const auto detail = ErrorText(saved);
                    const std::array<std::string_view, 2> args{key, detail};
                    save_error = g.localizer.Format("status.save_failed", "Could not save {0}: {1}", args);
                }
            }
            const bool all_saved = save_error.empty();
            if (!all_saved) {
                std::scoped_lock lock(g.mutex);
                g.save_error = std::move(save_error);
                g.status.clear();
            }
            if (ok) {
                synchronized = g.mods->synchronize(g.mods->user);
                if (synchronized->code) ReportMountFailure(*synchronized);
                else if (all_saved) LocalizedStatus("status.saved", "Applied");
            }
        }

        RowCollection collection;
        auto listing = g.mods->enumerate(g.mods->user, Collect, &collection);
        if (collection.failed && !listing.code) listing = {ANOMALY_STATUS_V1_FAILED};
        const bool listed = listing.code == 0;
        auto rows = std::move(collection.values);
        if (!listed) { rows.clear(); LocalizedStatus("status.catalog_failed", "Read failed: {0}", ErrorText(listing)); }
        // One section per set of categories, so the order is the categories, then the variants, then
        // the mod's own name: every row of a section stays together as the rows are drawn.
        std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
            return std::tie(a.groups, a.skins, a.name) < std::tie(b.groups, b.skins, b.name);
        });

        if (listed && !compatibility) {
            const bool replaced = !previous.empty() && !rows.empty() && previous.front().revision != rows.front().revision;
            std::unordered_map<std::string_view, const Row*> previous_rows;
            previous_rows.reserve(previous.size());
            for (const auto& old : previous) previous_rows.emplace(old.key, &old);
            std::unordered_set<std::string_view> current_keys;
            current_keys.reserve(rows.size());
            bool index_failed{};
            for (const auto& row : rows) {
                current_keys.insert(row.key);
                const auto old = previous_rows.find(row.key);
                // First discovery establishes the selection/index baseline. Startup-enabled mods
                // are already handled by mounting; only subsequent changes need a live refresh.
                const auto* prior = old == previous_rows.end() ? nullptr : old->second;
                // A Launcher edit invalidates the previous result before synchronize.
                // Include previously blocked dependents in the refresh candidates;
                // the post-sync result below decides whether they actually recovered.
                const bool retry = prior && row.enabled &&
                    (prior->hot_state == ANOMALY_MOD_HOT_V1_FAILED ||
                     prior->hot_state == ANOMALY_MOD_HOT_V1_RELOAD_REQUIRED) &&
                    (row.hot_state == ANOMALY_MOD_HOT_V1_APPLIED ||
                     (!busy && row.hot_state == ANOMALY_MOD_HOT_V1_UNKNOWN));
                const bool changed = g.catalog_seen && (prior ? prior->enabled != row.enabled || retry : row.enabled);
                const bool refresh = changed || (replaced && row.enabled);
                if (!replaced && !changed && g.visual_index.contains(row.key)) continue;
                if (refresh) if (const auto cached = g.visual_index.find(row.key); cached != g.visual_index.end())
                    g.pending_visual[row.key].insert(cached->second.begin(), cached->second.end());
                AssetCollection assets;
                if (!row.complete || g.mods->assets(g.mods->user, StringView(row.key), CollectAsset, &assets).code || assets.failed) {
                    g.visual_index.erase(row.key);
                    if (refresh) { g.pending_visual.erase(row.key); index_failed = true; }
                    continue;
                }
                if (refresh && !assets.values.empty())
                    g.pending_visual[row.key].insert(assets.values.begin(), assets.values.end());
                g.visual_index[row.key] = std::move(assets.values);
            }
            if (g.catalog_seen) for (const auto& old : previous)
                if (!current_keys.contains(old.key)) {
                    if (old.enabled) if (const auto cached = g.visual_index.find(old.key); cached != g.visual_index.end())
                        g.pending_visual[old.key].insert(cached->second.begin(), cached->second.end());
                    g.visual_index.erase(old.key);
                }
            g.catalog_seen = true;
            if (index_failed && (!synchronized || !synchronized->code)) {
                LocalizedStatus("status.visual_unavailable", "Local refresh unavailable; reload world");
            }
        }
        if (!ok) g.pending_visual.clear();

        std::optional<Prepared> prepared;
        const bool reload = action && action->kind == Kind::ReloadWorld;
        if (reload) {
            if (!compatibility && services_ready) {
                AssetCollection packages;
                AnomalyGenerationHandleV1 transaction{};
                const auto plan = g.mods->prepare_world_reload(g.mods->user, CollectAsset, &packages, &transaction);
                if (!plan.code && !packages.failed) {
                    prepared = Prepared{true, {packages.values.begin(), packages.values.end()}, transaction};
                    g.pending_visual.clear();
                } else {
                    if (transaction.id) g.mods->finish_world_reload(g.mods->user, transaction);
                    LocalizedStatus("status.reload_prepare_failed", "World reload preparation failed: {0}", ErrorText(plan));
                }
            } else LocalizedStatus("status.reload_unavailable", "World reload unavailable");
        }

        bool auto_visual = services_ready && listed && !reload && !g.pending_visual.empty() && ok && (!busy || (action && action->kind == Kind::Toggle));
        if (auto_visual && !action) {
            std::scoped_lock lock(g.mutex);
            if (g.busy) auto_visual = false; else g.busy = true;
        }
        if (auto_visual) {
            const auto mounted = synchronized ? *synchronized : g.mods->synchronize(g.mods->user);
            if (mounted.code) {
                if (!synchronized) {
                    ReportMountFailure(mounted);
                    // Launcher edits are first observed before synchronize. Read the
                    // results of this pass before deciding which assets can refresh.
                    RowCollection current;
                    if (g.mods->enumerate(g.mods->user, Collect, &current).code || current.failed)
                        g.pending_visual.clear();
                    else {
                        std::unordered_map<std::string_view, const Row*> by_key;
                        for (const auto& row : current.values) by_key.emplace(row.key, &row);
                        for (auto& row : rows) {
                            const auto it = by_key.find(row.key);
                            row.hot_state = it != by_key.end() && it->second->revision == row.revision &&
                                it->second->enabled == row.enabled ? it->second->hot_state : 0;
                        }
                    }
                }
                // Old hosts have no per-mod result: keep the original fail-closed behavior.
                std::erase_if(g.pending_visual, [&](const auto& item) {
                    return std::none_of(rows.begin(), rows.end(), [&](const auto& row) {
                        return row.key == item.first && row.hot_state == ANOMALY_MOD_HOT_V1_APPLIED;
                    });
                });
            }
            if (!g.pending_visual.empty()) {
                if (visual_ready) {
                    std::set<std::string> packages;
                    for (auto& [key, assets] : g.pending_visual) packages.merge(assets);
                    if (!packages.empty()) prepared = Prepared{false, {packages.begin(), packages.end()}, {},
                        mounted.code != 0 && mounted.code != ANOMALY_STATUS_V1_CONFLICT};
                } else LocalizedStatus("status.visual_unavailable", "Local refresh unavailable; reload world");
            }
            g.pending_visual.clear();
        }
        {
            std::scoped_lock lock(g.mutex);
            if (g.stopping) {
                if (prepared && prepared->transaction.id) g.mods->finish_world_reload(g.mods->user, prepared->transaction);
                return;
            }
            if (listed && g.rows != rows) g.rows.swap(rows);
            if (prepared) { g.prepared = std::move(prepared); g.busy = true; }
            else if (action || auto_visual) g.busy = false;
            const std::uint32_t next_delay_ms = g.action.has_value() ? 0U : 1000U;
            if (g.scheduler->schedule(g.scheduler->user, next_delay_ms, Worker, nullptr, &g.task).code)
                g.status = g.localizer.Text("status.worker_failed", "Refresh stopped; reload plugin.");
        }
    } catch (...) {
        std::scoped_lock lock(g.mutex); g.busy = false;
        g.status = g.localizer.Text("status.worker_failed", "Refresh stopped; reload plugin.");
    }
}
void Request(Action action) {
    AnomalyGenerationHandleV1 pending_task{};
    {
        std::scoped_lock lock(g.mutex);
        if (g.stopping || g.busy || g.compatibility) return;
        g.action = std::move(action); g.busy = true;
        g.save_error.clear();
        g.status = g.localizer.Text("status.queued", "Queued");
        pending_task = std::exchange(g.task, {});
    }
    // Reschedule the worker immediately instead of waiting up to 1000 ms for the poll timer.
    if (pending_task.id != 0 && g.scheduler != nullptr) {
        static_cast<void>(g.scheduler->cancel(g.scheduler->user, pending_task));
        AnomalyGenerationHandleV1 immediate{};
        if (g.scheduler->schedule(g.scheduler->user, 0, Worker, nullptr, &immediate).code == 0) {
            std::scoped_lock lock(g.mutex);
            if (!g.stopping && g.task.id == 0) g.task = immediate;
        }
    }
}
void ReportReload(Reload::Result result) {
    switch (result) {
    case Reload::Result::Waiting: LocalizedStatus("status.reload_wait", "Reloading world..."); break;
    case Reload::Result::Reloaded: LocalizedStatus("status.reloaded", "World reloaded; original mod packages applied"); break;
    case Reload::Result::DifferentWorld: LocalizedStatus("status.reload_changed", "Entered another scene; reload not confirmed"); break;
    case Reload::Result::Timeout: LocalizedStatus("status.reload_timeout", "World reload not confirmed"); break;
    case Reload::Result::Retained: LocalizedStatus("status.reload_retained", "Old game data is still resident; restart the game to apply the saved mod selection"); break;
    case Reload::Result::RestartRequired:
        if (g.reload.Detail().empty()) LocalizedStatus("status.reload_restart", "Restart the game to apply startup or retained mod resources");
        else LocalizedStatus("status.reload_restart_detail", "Restart the game to apply: {0}", g.reload.Detail());
        break;
    case Reload::Result::MountFailed:
        if (g.reload.Detail().empty()) LocalizedStatus("status.reload_mount_no_detail", "World changed, but mod loading failed. Check the runtime log for details.");
        else LocalizedStatus("status.reload_mount_failed", "World changed, but mod loading failed: {0}", g.reload.Detail());
        break;
    case Reload::Result::CameraBusy: LocalizedStatus("status.reload_camera_busy", "Finish the camera transition, then reload the world again"); break;
    default: LocalizedStatus("status.reload_unavailable", "World reload unavailable"); break;
    }
}
void ANOMALY_CALL Update(void*, double) noexcept {
    try {
        std::optional<Prepared> prepared;
        {
            std::unique_lock lock(g.mutex, std::try_to_lock);
            if (!lock || g.stopping) return;
            if (g.session) {
                g.reload.Bind(&g.native, g.session);
                g.visual_ready = g.visual.Bind(&g.native);
                g.session = nullptr; g.services_ready = true;
            }
            if (!g.reload.Busy()) prepared = std::exchange(g.prepared, {});
        }
        const auto now = Reload::Clock::now();
        if (prepared && !prepared->reload_world) {
            const auto result = g.visual.Run(prepared->packages);
            switch (result) {
            case Visual::Result::Updated:
                if (!prepared->keep_mount_error) LocalizedStatus("status.visual_updated", "Resources refreshed");
                break;
            case Visual::Result::Partial: LocalizedStatus("status.visual_partial", "Resources refreshed; world reload needed for: {0}", g.visual.Detail()); break;
            case Visual::Result::NotResident:
                if (!prepared->keep_mount_error) LocalizedStatus("status.saved", "Applied");
                break;
            case Visual::Result::HudBusy: LocalizedStatus("status.hud_busy", "HUD unchanged; finish the camera transition and toggle the mod again"); break;
            case Visual::Result::Unsupported: LocalizedStatus("status.visual_unsupported", "Use world reload for: {0}", g.visual.Detail()); break;
            case Visual::Result::Unavailable: LocalizedStatus("status.visual_unavailable", "Local refresh unavailable; reload world"); break;
            default: LocalizedStatus("status.visual_failed", "Local refresh failed: {0}", g.visual.Detail()); break;
            }
            std::scoped_lock lock(g.mutex); g.visual_ready = g.visual.Available(); g.busy = g.prepared.has_value() || g.action.has_value();
            return;
        }
        if ((prepared && prepared->reload_world) || g.reload.Busy()) {
            const auto before = g.reload.State();
            const auto result = prepared ? g.reload.Begin(now, prepared->packages, g.mods, prepared->transaction) : g.reload.Poll(now);
            if (prepared || before != result) ReportReload(result);
            if (!g.reload.Busy()) { std::scoped_lock lock(g.mutex); g.busy = g.prepared.has_value() || g.action.has_value(); }
        }
    } catch (...) {
        g.reload.Cancel(); LocalizedStatus("status.unavailable", "Game service unavailable.");
        std::scoped_lock lock(g.mutex); g.busy = false;
    }
}
// The digits an identifier of the given family ends in: the number the game's own tables use for the
// actor ("051" in "Player_051"). Empty when the token belongs to another family or carries no number,
// which keeps a content directory and a folder a mod author chose in their own spelling.
std::string_view CategoryNumber(const std::string_view token, const std::string_view prefix) {
    if (!token.starts_with(prefix)) return {};
    const auto number = token.substr(prefix.size());
    if (number.empty() || number.find_first_not_of("0123456789") != std::string_view::npos) return {};
    return number;
}

// The name a section header reads. The identifier stays the classification key; a name only renames
// what the header shows, and one the table does not name still reads as a category instead of a bare
// id. Only the zh-CN table ships, so the Chinese names appear while the UI is Chinese; the English
// catalogs carry the generated spelling and an unmapped id falls back to it in either language.
std::string CategoryLabel(const std::string_view token) {
    if (token.empty()) return g.localizer.Text("group.unknown", "Unclassified resources");
    if (const auto named = g.category_names.find(token); named != g.category_names.end())
        return named->second;
    if (const auto number = CategoryNumber(token, "Player_"); !number.empty()) {
        const std::array<std::string_view, 1> arguments{number};
        return g.localizer.Format("category.player", "Character {0}", arguments);
    }
    if (const auto number = CategoryNumber(token, "Vehicle_"); !number.empty()) {
        const std::array<std::string_view, 1> arguments{number};
        return g.localizer.Format("category.vehicle", "Vehicle {0}", arguments);
    }
    if (const auto number = CategoryNumber(token, "Pendant_"); !number.empty()) {
        const std::array<std::string_view, 1> arguments{number};
        return g.localizer.Format("category.pendant", "Pendant {0}", arguments);
    }
    return std::string(token);
}

std::vector<std::string> CategoryLabels(const Row& row) {
    // A mod whose containers name no category at all is the one case with no token to name.
    if (row.groups.empty()) return {CategoryLabel({})};
    std::vector<std::string> labels;
    labels.reserve(row.groups.size());
    for (const auto& token : row.groups) labels.push_back(CategoryLabel(token));
    return labels;
}

std::string JoinNames(const std::vector<std::string>& values) {
    std::string text;
    for (const auto& value : values) {
        if (!text.empty()) text += " · ";
        text += value;
    }
    return text;
}

// Everything a row can be found by: the mod's own name and key, the variants it carries, and every
// category it replaces under both the identifier and the name it is shown as. Searching both is what
// makes a Chinese input and an English one find the same row.
std::string SearchText(const Row& row, const std::vector<std::string>& labels) {
    std::string text = row.name + " " + row.key + " " + row.parent_folder + " " + row.skins;
    for (std::size_t index = 0; index < row.groups.size(); ++index)
        text += " " + row.groups[index] + " " + labels[index];
    return text;
}

// A Core older than the host filter leaves the search working rather than empty: the same
// case-insensitive byte search the host performs, which matches a UTF-8 Chinese input verbatim.
bool ContainsFolded(const std::string_view text, const std::string_view filter) {
    const auto folded = [](const char left, const char right) {
        return std::tolower(static_cast<unsigned char>(left)) ==
            std::tolower(static_cast<unsigned char>(right));
    };
    return std::search(text.begin(), text.end(), filter.begin(), filter.end(), folded) != text.end();
}

bool UiFieldAvailable(const AnomalyUiServiceV1* ui, const std::size_t offset, const std::size_t size) {
    return ui != nullptr && ui->struct_size >= offset + size;
}

void ANOMALY_CALL Draw(void*, const AnomalyUiServiceV1* ui) noexcept {
    if (!ui || !g.windows || !g.window.id) return;
    try {
        AnomalyWindowStateV1 state{sizeof(state)};
        if (g.windows->state(g.windows->user, g.window, &state).code || !state.open) return;
        int visible{}; if (g.windows->begin(g.windows->user, g.window, 0, &visible).code) return;
        struct End { ~End() { g.windows->end(g.windows->user, g.window); } } end;
        if (!visible) return;
        std::vector<Row> rows;
        std::string status, save_error;
        bool busy{}, services_ready{}, by_folder{}, settings_save_failed{};
        {
            std::unique_lock lock(g.mutex, std::try_to_lock);
            if (!lock) return;
            rows = g.rows; status = g.status; busy = g.busy; services_ready = g.services_ready;
            save_error = g.save_error;
            by_folder = g.group_by_folder;
            settings_save_failed = g.settings_save_failed;
        }
        const auto TextLocalized = [&](std::string_view key, std::string_view fallback) {
            ui->text(ui->user, StringView(g.localizer.Text(key, fallback)));
        };
        if (g.compatibility) TextLocalized("mode.compatibility", "Compatibility mode");
        else TextLocalized("mode.hot", "Hot mode");
        if (!g.compatibility && !g.profile_valid)
            TextLocalized("status.profile_unavailable", "Profile mismatch; refresh unavailable");
        else if (!g.compatibility && !services_ready)
            TextLocalized("status.services_pending", "Waiting for game services.");
        const auto draw_status = [&](const std::string& message) {
            if (message.empty()) return;
            if (UiFieldAvailable(ui, offsetof(AnomalyUiServiceV1, text_wrapped), sizeof(ui->text_wrapped)) &&
                ui->text_wrapped) ui->text_wrapped(ui->user, StringView(message));
            else ui->text(ui->user, StringView(message));
        };
        draw_status(status);
        draw_status(save_error);
        if (ui->button_enabled(ui->user, StringView(g.localizer.Text("action.reload_world", "Reload world")), 0, 0, !busy && !g.compatibility && services_ready))
            Request({Kind::ReloadWorld, {}});

        if (g.settings_ready) {
            int checked = by_folder;
            if (ui->checkbox(ui->user, StringView(g.localizer.Text("view.group_by_folder", "Group by folder")), &checked)) {
                std::scoped_lock lock(g.mutex);
                if (!g.stopping) {
                    by_folder = g.group_by_folder = checked != 0;
                    g.settings_save_failed = settings_save_failed = false;
                }
            }
        } else TextLocalized("status.view_load_failed", "Could not load the grouping preference.");
        if (settings_save_failed) TextLocalized("status.view_save_failed", "Could not save the grouping preference.");
        if (by_folder) std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
            return std::tie(a.parent_folder, a.name, a.key) < std::tie(b.parent_folder, b.name, b.key);
        });

        // The search box filters which rows the page lists; the whole set is drawn otherwise, so a
        // list of a couple of dozen mods needs no pager.
        if (UiFieldAvailable(ui, offsetof(AnomalyUiServiceV1, input_text),
                sizeof(decltype(AnomalyUiServiceV1::input_text))) && ui->input_text) {
            std::array<char, 128> buffer{};
            const auto length = (std::min)(g.filter.size(), buffer.size() - 1U);
            std::copy_n(g.filter.data(), length, buffer.data());
            const auto hint = g.localizer.Text("search.hint", "Search character, vehicle or mod");
            if (ui->input_text(ui->user, StringView(hint), buffer.data(), buffer.size(), 0U))
                g.filter.assign(buffer.data());
        }
        const bool host_filter = UiFieldAvailable(ui, offsetof(AnomalyUiServiceV1, filter_match),
            sizeof(decltype(AnomalyUiServiceV1::filter_match))) && ui->filter_match;
        const bool has_rows = !rows.empty();
        if (!g.filter.empty()) {
            std::erase_if(rows, [&](const Row& row) {
                const auto search = SearchText(row, CategoryLabels(row));
                return host_filter
                    ? ui->filter_match(ui->user, StringView(g.filter), StringView(search)) == 0
                    : !ContainsFolded(search, g.filter);
            });
        }

        const bool select_all = rows.empty() || std::any_of(rows.begin(), rows.end(), [](const Row& row) {
            return !g.selected_keys.contains(row.key);
        });
        const auto selection_label = select_all ? g.localizer.Text("action.select_all", "Select all")
            : g.localizer.Text("action.deselect_all", "Deselect all");
        if (ui->button_enabled(ui->user, StringView(selection_label + "###mod-batch-selection"), 0, 0, !rows.empty())) {
            for (const auto& row : rows) {
                if (select_all) g.selected_keys.insert(row.key);
                else g.selected_keys.erase(row.key);
            }
        }
        const auto draw_batch_toggle = [&](const std::string& label, const bool enabled) {
            const auto eligible = [&](const Row& row) {
                return row.enabled != enabled && (!enabled || !row.disabled) && g.selected_keys.contains(row.key);
            };
            ui->same_line(ui->user, 0, -1);
            const bool available = !busy && !g.compatibility && std::any_of(rows.begin(), rows.end(), eligible);
            if (ui->button_enabled(ui->user, StringView(label), 0, 0, available)) {
                Action action{Kind::Toggle, {}, enabled};
                for (const auto& row : rows) {
                    if (eligible(row)) action.keys.push_back(row.key);
                }
                Request(std::move(action));
            }
        };
        draw_batch_toggle(g.localizer.Text("action.bulk_enable", "Enable selected"), true);
        draw_batch_toggle(g.localizer.Text("action.bulk_disable", "Disable selected"), false);
        // Keep the controls above the scrolling list.
        const bool has_list = UiFieldAvailable(ui, offsetof(AnomalyUiServiceV1, begin_child),
                                  sizeof(decltype(AnomalyUiServiceV1::begin_child))) &&
            ui->begin_child && UiFieldAvailable(ui, offsetof(AnomalyUiServiceV1, end_child),
                                  sizeof(decltype(AnomalyUiServiceV1::end_child))) &&
            ui->end_child;
        struct ListScope {
            const AnomalyUiServiceV1* ui{};
            bool visible{true};
            ~ListScope() { if (ui) ui->end_child(ui->user); }
        } list;
        if (has_list) {
            list.ui = ui;
            list.visible = ui->begin_child(ui->user, StringView("##mod-list"), 0.0f, 0.0f,
                               ANOMALY_UI_CHILD_V1_NONE) != 0;
        }
        const Row* section{};
        if (list.visible) {
            const bool square_checkbox = UiFieldAvailable(ui, offsetof(AnomalyUiServiceV1, checkbox_square),
                sizeof(ui->checkbox_square)) && ui->checkbox_square;
            for (const auto& row : rows) {
                if (!section || (by_folder ? row.parent_folder != section->parent_folder : row.groups != section->groups)) {
                    ui->separator(ui->user);
                    section = &row;
                    if (by_folder) {
                        const auto folder = row.parent_folder.empty()
                            ? g.localizer.Text("group.root_folder", "Mods root") : row.parent_folder;
                        ui->text(ui->user, StringView(folder));
                    } else {
                        ui->text(ui->user, StringView(JoinNames(CategoryLabels(row))));
                    }
                }
                int selected = g.selected_keys.contains(row.key);
                const auto label = "###selected-" + row.key;
                bool changed{};
                if (square_checkbox) {
                    changed = ui->checkbox_square(ui->user, StringView(label), &selected) != 0;
                } else if (ui->button_enabled(ui->user, StringView((selected ? "[x]" : "[ ]") + label), 0, 0, 1)) {
                    selected = !selected;
                    changed = true;
                }
                if (changed) {
                    if (selected) g.selected_keys.insert(row.key);
                    else g.selected_keys.erase(row.key);
                }
                ui->same_line(ui->user, 0, -1);
                int enabled = row.enabled;
                if (ui->checkbox(ui->user, StringView("##enabled-" + row.key), &enabled) && !busy && !g.compatibility && (row.enabled || !row.disabled))
                    Request({Kind::Toggle, {row.key}, enabled != 0});
                ui->same_line(ui->user, 0, -1); ui->text(ui->user, StringView(row.name));
                // The variants this mod replaces, on its own row: the section is the character.
                if (!row.skins.empty()) { ui->same_line(ui->user, 0, -1); ui->text(ui->user, StringView(row.skins)); }
                if (!row.complete) TextLocalized("row.incomplete", "Index unavailable.");
                if (row.disabled) TextLocalized("row.disabled_files", "Files disabled; restore in Launcher.");
                if (row.hot_state == ANOMALY_MOD_HOT_V1_RELOAD_REQUIRED)
                    TextLocalized("row.reload_needed", "Reload the world to apply this change");
                if (row.hot_state == ANOMALY_MOD_HOT_V1_FAILED)
                    TextLocalized("row.failed", "Could not apply this mod");
            }
            if (rows.empty() && has_rows) TextLocalized("search.empty", "No matching mods.");
        }
    } catch (...) {}
}
AnomalyStatusV1 ANOMALY_CALL Load(const AnomalyHostApiV1* api, void** context) noexcept {
    try {
        const Host host(api);
        g.api = api; g.localizer = Localizer(api);
        g.mods = host.Query<AnomalyModsServiceV1>(ANOMALY_MODS_SERVICE_V1_ID).get();
        g.scheduler = host.Query<AnomalySchedulerServiceV1>(ANOMALY_SCHEDULER_SERVICE_V1_ID).get();
        g.windows = host.Query<AnomalyWindowServiceV1>(ANOMALY_WINDOW_SERVICE_V1_ID).get();
        g.config = host.Query<AnomalyConfigServiceV1>(ANOMALY_CONFIG_SERVICE_V1_ID).get();
        if (!context || !g.mods || g.mods->struct_size < sizeof(*g.mods) || !g.mods->synchronize ||
            !g.mods->prepare_world_reload || !g.mods->commit_world_reload || !g.mods->finish_world_reload ||
            !g.mods->assets || !g.mods->enumerate || !g.mods->set_enabled || !g.mods->compatibility_mode ||
            !g.scheduler || g.scheduler->struct_size < sizeof(*g.scheduler) ||
            !g.scheduler->schedule || !g.scheduler->cancel || !g.windows ||
            !g.config || g.config->struct_size < offsetof(AnomalyConfigServiceV1, migrate) ||
            !g.config->register_schema || !g.config->read || !g.config->write_atomic ||
            g.windows->struct_size < sizeof(*g.windows) || !g.windows->register_window ||
            !g.windows->release_window || !g.windows->state || !g.windows->begin || !g.windows->end)
            return {ANOMALY_STATUS_V1_UNAVAILABLE};
        g.compatibility = g.mods->compatibility_mode(g.mods->user) != 0;
        g.saved_group_by_folder = g.group_by_folder = false;
        g.settings_save_failed = false;
        g.settings_ready = LoadSettings();
        LoadCategoryNames(ActiveLocale(
            host.Query<AnomalyLocalizationServiceV1>(ANOMALY_LOCALIZATION_SERVICE_V1_ID).get()));
        try { g.profile_valid = !g.compatibility && g.native.Load(api); } catch (...) { g.profile_valid = false; }
        AnomalyWindowSpecV1 spec{sizeof(spec)};
        const auto title = g.localizer.Text("window.title", "Mod Manager");
        spec.id = StringView("mod-manager"); spec.title = StringView(title);
        spec.initial_width = 900; spec.initial_height = 650;
        spec.minimum_width = 650; spec.minimum_height = 400;
        const auto status = g.windows->register_window(g.windows->user, &spec, &g.window);
        if (status.code) return status;
        *context = &g; return Ok();
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED}; }
}
AnomalyStatusV1 ANOMALY_CALL Start(void*) noexcept {
    try { if (!g.compatibility && g.native.ReflectionAvailable()) g.reload.Install(g.api, &g.native); } catch (...) {}
    std::scoped_lock lock(g.mutex);
    g.stopping = false;
    return g.scheduler->schedule(g.scheduler->user, 0, Worker, nullptr, &g.task);
}
AnomalyStatusV1 ANOMALY_CALL Stop(void*, uint32_t) noexcept {
    AnomalyGenerationHandleV1 task{};
    { std::scoped_lock lock(g.mutex); g.stopping = true; task = g.task; }
    if (task.id) g.scheduler->cancel(g.scheduler->user, task);
    if (!SaveSettings()) {
        const auto core = Host(g.api).Query<AnomalyCoreServiceV1>(ANOMALY_CORE_SERVICE_V1_ID);
        if (core && core->struct_size >= offsetof(AnomalyCoreServiceV1, log) + sizeof(core->log) && core->log)
            core->log(core->user, ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
                StringView("Mod Manager: grouping preference flush failed"));
    }
    return g.reload.Stop();
}
void ANOMALY_CALL Unload(void*) noexcept {
    if (g.window.id) g.windows->release_window(g.windows->user, g.window);
    g.window = {}; g.reload.Cancel();
}
}
ANOMALY_SDK_EXPORT AnomalyStatusV1 ANOMALY_CALL AnomalyPluginEntryV1(AnomalyPluginDescriptorV1* descriptor) {
    if (!descriptor || descriptor->struct_size < sizeof(*descriptor)) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    *descriptor = {sizeof(*descriptor), ANOMALY_PLUGIN_API_V1_MAJOR, ANOMALY_PLUGIN_API_V1_MINOR,
        StringView("anomaly.mod-manager"), StringView("Mod Manager"), StringView("Anomaly"), StringView("0.1.0"),
        Load, Start, Stop, Unload, Update, Draw};
    return Ok();
}
