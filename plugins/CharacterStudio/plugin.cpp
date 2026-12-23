#include "studio.hpp"
#include "follow_config.hpp"
#include "parts_config.hpp"
#include "../common/outfit_labels.hpp"
#include "../common/character_studio_ipc.hpp"
#include <Windows.h>
#include <array>
#include <atomic>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>

namespace {
using namespace character_studio;
using anomaly::sdk::StringView;
namespace studio_ipc = anomaly::plugins::character_ipc;

template<class T> const T* Query(const AnomalyHostApiV1* host, const char* id,
                                 std::size_t minimum = sizeof(T)) {
    const auto* service = anomaly::sdk::Host(host).Query<T>(id, 1).get();
    return service && service->struct_size >= minimum ? service : nullptr;
}
bool Executable(Address address) {
    MEMORY_BASIC_INFORMATION info{};
    return address && VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof(info)) &&
        info.State == MEM_COMMIT && !(info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) &&
        (info.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ |
                         PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
}
// SEH guard contains no C++ object with an unwinding destructor.
bool InvokeNative(Address entry, Address object, Address function, void* data) noexcept {
    __try {
        reinterpret_cast<void(__fastcall*)(void*, void*, void*)>(entry)(
            reinterpret_cast<void*>(object), reinterpret_cast<void*>(function), data);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
struct NativeString {
    Address data;
    std::int32_t count, capacity;
};
// FText::ToString returns a borrowed FString reference owned by the engine.
Address InvokeTextToString(Address entry, Address text) noexcept {
    __try {
        return reinterpret_cast<Address(__fastcall*)(const void*)>(entry)(
            reinterpret_cast<const void*>(text));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}
struct LiveProcess final : Process {
    const AnomalyCoreServiceV1* core{};
    const AnomalyUe5NamesServiceV1* names{};
    const AnomalyUe5ObjectsServiceV1* objects{};
    const AnomalyUe5FrameworkServiceV1* framework{};
    Address entry{}, text_to_string{};
    bool faulted{};

    bool Read(Address address, void* data, std::size_t size) override {
        return core && core->read_memory && address &&
            core->read_memory(core->user, address,
                {static_cast<std::uint8_t*>(data), size}).code == ANOMALY_STATUS_V1_OK;
    }
    std::string ResolveName(std::uint32_t index) override {
        if (!names || !names->resolve_utf8) return {};
        return String([&](char* out, std::size_t* size) {
            return names->resolve_utf8(names->user, index, out, size);
        });
    }
    std::string ResolveText(Address address) override {
        // The engine refreshes FText history before returning the display string.
        // The SDK reader can fall back to source text even when a translation exists.
        constexpr std::string_view missing_entry = "<MISSING STRING TABLE ENTRY>";
        if (auto localized = LocalizedText(address); !localized.empty() && localized != missing_entry)
            return localized;
        if (!names || !names->resolve_ftext_utf8) return {};
        auto cached = String([&](char* out, std::size_t* size) {
            return names->resolve_ftext_utf8(names->user, address, out, size);
        });
        if (cached == missing_entry) cached.clear();
        return cached;
    }
    std::string LocalizedText(Address address) {
        if (!text_to_string || !IsGameThread()) return {};
        const auto borrowed = InvokeTextToString(text_to_string, address);
        if (!borrowed) {
            text_to_string = 0; // Disable this binding for the generation after a native fault.
            return {};
        }
        NativeString value{};
        if (!Read(borrowed, &value, sizeof(value)) || !value.data || value.count < 2 ||
            value.count > 512 || value.count > value.capacity) return {};
        std::wstring wide(value.count, L'\0');
        if (!Read(value.data, wide.data(), wide.size() * sizeof(wchar_t)) ||
            wide.back() != L'\0') return {};
        const int count = value.count - 1;
        const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
            wide.data(), count, nullptr, 0, nullptr, nullptr);
        if (size <= 0) return {};
        std::string result(size, '\0');
        if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), count,
            result.data(), size, nullptr, nullptr) != size) return {};
        return result;
    }
    template<class Copy> static std::string String(Copy copy) {
        std::array<char, 512> first{};
        std::size_t size = first.size();
        auto status = copy(first.data(), &size);
        if (status.code == ANOMALY_STATUS_V1_OK && size && size <= first.size())
            return {first.data(), size - 1};
        if (status.code != ANOMALY_STATUS_V1_BUFFER_TOO_SMALL || !size || size > 65536)
            return {};
        std::string result(size, '\0');
        const auto capacity = size;
        status = copy(result.data(), &size);
        if (status.code != ANOMALY_STATUS_V1_OK || !size || size > capacity) return {};
        result.resize(size - 1);
        return result;
    }
    Handle Find(std::string_view path) override {
        Handle result{};
        if (objects && objects->find_exact &&
            objects->find_exact(objects->user, StringView(path), &result).code == 0) return result;
        return {};
    }
    std::uint64_t Generation() override {
        return objects && objects->generation ? objects->generation(objects->user) : 0;
    }
    bool IsGameThread() const {
        return framework && framework->is_game_thread && framework->is_game_thread(framework->user);
    }
    bool Invoke(Address object, Address function, void* data, std::size_t size) override {
        if (faulted || !entry || !IsGameThread()) return false;
        if (!InvokeNative(entry, object, function, size ? data : nullptr)) {
            // A native fault disables further calls in this generation. Never continue
            // stepping through a guessed initialization chain after an engine exception.
            faulted = true;
            return false;
        }
        return true;
    }
};
enum class Action { refresh, spawn, destroy, clear, move, cancel, set_part };
inline constexpr double DefaultSpacing = 120.0; // Unreal world units: centimeters.
struct Command {
    Action action{};
    Handle world{};
    Name character{};
    std::uint64_t model{};
    std::uint32_t count{1};
    Vector position{};
    double yaw{};
    double spacing{DefaultSpacing};
    Name fashion{};
    std::uint64_t spawn_request{};
    bool recast{};
    std::uint64_t part_asset{};
    studio_ipc::PartMode part_mode{};
    std::string owner_plugin;
};
struct Batch {
    Name character{};
    std::uint32_t remaining{};
    Vector position{};
    double yaw{};
    Vector right{}, forward{};
    std::uint32_t placed{};
    Name fashion{};
    std::uint64_t spawn_request{};
    std::string owner_plugin;
};
struct View {
    Handle world{};
    std::shared_ptr<const std::vector<Character>> characters =
        std::make_shared<const std::vector<Character>>();
    std::vector<Model> models;
    std::uint64_t queued{};
    bool ready{};
    // Language-independent "the last status is a failure" flag: the panel decides what
    // to show from this, never from the text, which changes with the active locale.
    bool failed{};
    std::string status;
};
struct RenderState {
    FollowSettings follow;
    Handle world{};
    char filter[128]{};
    std::uint32_t count{1};
    Vector offset{200, 0, -90}, position{};
    double facing_offset{};
    double spacing{DefaultSpacing};
    double model_yaw{};
    Name fashion{};
    Name character{};
    std::uint64_t selected{};
    std::size_t character_page{}, model_page{};
    bool window_initialized{};
};
struct Context {
    const AnomalyHostApiV1* host{};
    // 插件唯一的一份本地化来源：Render 域直接用它，Game 域把同一引用交给 Engine/Studio。
    anomaly::sdk::Localizer localizer;
    LiveProcess process;
    const AnomalyNteSessionServiceV1* session{};
    const AnomalyNtePlayerServiceV1* player{};
    std::unique_ptr<Engine> engine;
    std::unique_ptr<Studio> studio;
    FollowConfig config;
    PartsConfig parts_config;
    const AnomalyGameLifecycleServiceV1* lifecycle{};
    Handle cleanup{};
    studio_ipc::EndpointSet<11> endpoints;
    std::atomic<std::shared_ptr<const FollowSettings>> follow{
        std::make_shared<const FollowSettings>()};
    std::shared_ptr<const FollowSettings> applied_follow;
    bool follow_failed{};
    Address world_slot{};
    Handle session_world{};
    std::atomic<std::shared_ptr<const View>> view{std::make_shared<const View>()};
    std::mutex mutex;
    std::vector<Command> requests;
    std::deque<Batch> batches;
    std::shared_ptr<const std::vector<Character>> catalog =
        std::make_shared<const std::vector<Character>>();
    std::string status;
    bool status_failed{};
    bool outfit_error{};
    double until_refresh{};
    bool needs_catalog{true}, active{}, player_ready{};
    RenderState render;
};
void Publish(Context& c, bool ready) {
    auto view = std::make_shared<View>();
    if (c.studio) {
        view->world = c.session_world;
        view->models = c.studio->models();
    }
    view->characters = c.catalog;
    for (const auto& batch : c.batches) view->queued += batch.remaining;
    view->ready = ready;
    view->failed = c.status_failed;
    view->status = c.status;
    c.view.store(std::move(view));
}
// IPC can only address this plugin's local model snapshots. Moving a model
// is queued through the same world-checked path as Apply in the editor.
void Request(Context& c, Command command);

studio_ipc::StudioModel DescribeModel(const Model& model, std::uint64_t generation) {
    studio_ipc::StudioModel result{};
    result.generation = generation;
    result.id = model.id;
    result.position_cm = {model.position.x, model.position.y, model.position.z};
    result.yaw_degrees = model.yaw;
    if (model.label.size() < result.label.size())
        std::memcpy(result.label.data(), model.label.data(), model.label.size());
    return result;
}

AnomalyStatusV1 ANOMALY_CALL HandleCatalog(void* user, const AnomalyIpcRequestContextV1*,
    AnomalyByteSpanV1 request, AnomalyMutableByteSpanV1 response, std::size_t* size) noexcept {
    if (size) *size = 0;
    std::uint32_t start{};
    if (!user || !size || !studio_ipc::Read(request, start)) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    const auto& c = *static_cast<Context*>(user);
    const auto view = c.view.load();
    if (!view->ready) return {ANOMALY_STATUS_V1_UNAVAILABLE};
    studio_ipc::CatalogPage page{};
    page.generation = c.endpoints.Generation();
    const auto& catalog = *view->characters;
    while (start < catalog.size() && page.count < page.entries.size()) {
        const auto& item = catalog[start++];
        auto& entry = page.entries[page.count++];
        if (item.code.empty() || item.code.size() >= entry.code.size())
            return {ANOMALY_STATUS_V1_FAILED};
        std::memcpy(entry.code.data(), item.code.data(), item.code.size());
        if (item.display_name.size() < entry.name.size())
            std::memcpy(entry.name.data(), item.display_name.data(), item.display_name.size());
    }
    page.more = start < catalog.size();
    return studio_ipc::Write(response, size, page);
}

const Model* FindStudioModel(const std::vector<Model>& models, std::uint64_t id) {
    for (const auto& model : models)
        if (model.id == id) return &model;
    return nullptr;
}

AnomalyStatusV1 ANOMALY_CALL HandleFashions(void* user, const AnomalyIpcRequestContextV1*,
    AnomalyByteSpanV1 request, AnomalyMutableByteSpanV1 response, std::size_t* size) noexcept {
    if (size) *size = 0;
    studio_ipc::FashionQuery query{};
    if (!user || !size || !studio_ipc::Read(request, query) || query.character.code.back() || query.reserved)
        return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    const auto& c = *static_cast<Context*>(user);
    const auto view = c.view.load();
    if (!view->ready || query.character.generation != c.endpoints.Generation())
        return {ANOMALY_STATUS_V1_UNAVAILABLE};
    const auto* model = FindStudioModel(view->models, query.model_id);
    if (query.model_id && !model) return {ANOMALY_STATUS_V1_NOT_FOUND};
    const auto& catalog = *view->characters;
    const auto found = std::find_if(catalog.begin(), catalog.end(), [&](const Character& item) {
        return model ? item.id == model->character : item.code == query.character.code.data();
    });
    if (found == catalog.end()) return {ANOMALY_STATUS_V1_NOT_FOUND};
    studio_ipc::FashionPage page{};
    if (found->code.size() >= page.code.size() || (model && model->appearance.size() >= page.current.size()))
        return {ANOMALY_STATUS_V1_FAILED};
    std::memcpy(page.code.data(), found->code.data(), found->code.size());
    if (model) std::memcpy(page.current.data(), model->appearance.data(), model->appearance.size());
    auto start = query.offset;
    while (start < found->fashions.size() && page.count < page.options.size()) {
        const auto& label = found->fashions[start++].label;
        auto& option = page.options[page.count++];
        if (label.empty() || label.size() >= option.size()) return {ANOMALY_STATUS_V1_FAILED};
        std::memcpy(option.data(), label.data(), label.size());
    }
    page.more = start < found->fashions.size();
    return studio_ipc::Write(response, size, page);
}

std::string_view CallerId(const AnomalyIpcRequestContextV1* call) noexcept {
    if (!call || !call->caller_plugin_id.data) return {};
    return {call->caller_plugin_id.data, call->caller_plugin_id.size};
}

// Both IPC handlers and batch processing run on Game. Only the incoming
// command list also has a UI producer.
bool SpawnPending(Context& c, std::string_view caller, std::uint64_t request = 0) {
    const auto matches = [&](const auto& item) {
        return item.owner_plugin == caller && (!request || item.spawn_request == request);
    };
    if (std::any_of(c.batches.begin(), c.batches.end(), matches)) return true;
    std::scoped_lock lock(c.mutex);
    return std::any_of(c.requests.begin(), c.requests.end(), matches);
}

AnomalyStatusV1 QueueStudioSpawn(void* user, const AnomalyIpcRequestContextV1* call,
    const studio_ipc::FashionSpawn& choice, AnomalyMutableByteSpanV1 response, std::size_t* size,
    bool recast = false) noexcept {
    const auto& spawn = choice.character;
    const auto caller = CallerId(call);
    if (!user || caller.empty() || !call->request_id || !size || spawn.code.back() || choice.fashion.back())
        return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    auto& c = *static_cast<Context*>(user);
    const auto view = c.view.load();
    if (!view->ready || !c.player_ready || spawn.generation != c.endpoints.Generation())
        return {ANOMALY_STATUS_V1_UNAVAILABLE};
    if (c.follow.load()->enabled)
        return {ANOMALY_STATUS_V1_CONFLICT};
    const auto& catalog = *view->characters;
    const auto found = std::find_if(catalog.begin(), catalog.end(), [&](const Character& item) {
        return item.code == spawn.code.data();
    });
    if (found == catalog.end()) return {ANOMALY_STATUS_V1_NOT_FOUND};
    auto replace_id = choice.replace_id;
    if (replace_id) {
        const auto* old = FindStudioModel(view->models, replace_id);
        if (!old || (!recast && old->character != found->id)) return {ANOMALY_STATUS_V1_NOT_FOUND};
        if (recast && old->owner_plugin != caller) replace_id = 0;
        if (!recast && !old->owner_plugin.empty() && old->owner_plugin != caller)
            return {ANOMALY_STATUS_V1_CONFLICT};
    }
    Name fashion{};
    if (choice.fashion[0]) {
        const auto& options = found->fashions;
        const auto selected = std::find_if(options.begin(), options.end(), [&](const Fashion& item) {
            return item.label == choice.fashion.data();
        });
        if (selected == options.end()) return {ANOMALY_STATUS_V1_NOT_FOUND};
        fashion = selected->id;
    }
    const studio_ipc::SpawnReceipt receipt{spawn.generation, call->request_id};
    const auto result = recast ? studio_ipc::Write(response, size, studio_ipc::RecastReceipt{receipt, replace_id})
                               : studio_ipc::Write(response, size, receipt);
    if (result.code) return result;
    try {
        if (SpawnPending(c, caller)) return {ANOMALY_STATUS_V1_CONFLICT};
        Command command{Action::spawn, view->world, found->id, 0, 1, {200,0,-90}};
        command.model = replace_id;
        command.recast = recast;
        command.fashion = fashion;
        command.spawn_request = call->request_id;
        command.owner_plugin = caller;
        Request(c, std::move(command));
        return result;
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED}; }
}

AnomalyStatusV1 ANOMALY_CALL HandleSpawn(void* user, const AnomalyIpcRequestContextV1* call,
    AnomalyByteSpanV1 request, AnomalyMutableByteSpanV1 response, std::size_t* size) noexcept {
    if (size) *size = 0;
    studio_ipc::FashionSpawn choice{};
    if (!studio_ipc::Read(request, choice.character)) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    return QueueStudioSpawn(user, call, choice, response, size);
}

AnomalyStatusV1 ANOMALY_CALL HandleSpawnFashion(void* user, const AnomalyIpcRequestContextV1* call,
    AnomalyByteSpanV1 request, AnomalyMutableByteSpanV1 response, std::size_t* size) noexcept {
    if (size) *size = 0;
    studio_ipc::FashionSpawn choice{};
    if (!studio_ipc::Read(request, choice)) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    return QueueStudioSpawn(user, call, choice, response, size);
}

AnomalyStatusV1 ANOMALY_CALL HandleRecast(void* user, const AnomalyIpcRequestContextV1* call,
    AnomalyByteSpanV1 request, AnomalyMutableByteSpanV1 response, std::size_t* size) noexcept {
    if (size) *size = 0;
    studio_ipc::FashionSpawn choice{};
    if (!studio_ipc::Read(request, choice) || !choice.replace_id) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    return QueueStudioSpawn(user, call, choice, response, size, true);
}

AnomalyStatusV1 ANOMALY_CALL HandleSpawnResult(void* user, const AnomalyIpcRequestContextV1* call,
    AnomalyByteSpanV1 request, AnomalyMutableByteSpanV1 response, std::size_t* size) noexcept {
    if (size) *size = 0;
    const auto caller = CallerId(call);
    studio_ipc::SpawnReceipt receipt{};
    if (!user || caller.empty() || !size || !studio_ipc::Read(request, receipt) || !receipt.request)
        return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    auto& c = *static_cast<Context*>(user);
    if (receipt.generation != c.endpoints.Generation()) return {ANOMALY_STATUS_V1_NOT_FOUND};
    try {
        const auto view = c.view.load();
        for (const auto& model : view->models)
            if (model.origin.request == receipt.request && model.origin.caller == caller)
                return studio_ipc::Write(response, size, DescribeModel(model, receipt.generation));
        if (SpawnPending(c, caller, receipt.request))
            return studio_ipc::Write(response, size, studio_ipc::StudioModel{});
        return {ANOMALY_STATUS_V1_NOT_FOUND};
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED}; }
}

AnomalyStatusV1 ANOMALY_CALL HandleParts(void* user, const AnomalyIpcRequestContextV1*,
    AnomalyByteSpanV1 request, AnomalyMutableByteSpanV1 response, std::size_t* size) noexcept {
    if (size) *size = 0;
    studio_ipc::PartsRequest query{};
    if (!user || !size || !studio_ipc::Read(request, query) || !query.model.id)
        return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    auto& c = *static_cast<Context*>(user);
    if (!c.studio || !c.view.load()->ready || query.model.generation != c.endpoints.Generation())
        return {ANOMALY_STATUS_V1_UNAVAILABLE};
    studio_ipc::PartsPage page{};
    if (!response.data || response.size < sizeof(page)) {
        *size = sizeof(page);
        return {ANOMALY_STATUS_V1_BUFFER_TOO_SMALL};
    }
    try {
        if (!c.studio->Parts(query, page)) return {ANOMALY_STATUS_V1_NOT_FOUND};
        if (query.count) Publish(c, true);
        return studio_ipc::Write(response, size, page);
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED}; }
}

AnomalyStatusV1 ANOMALY_CALL HandleReset(void* user, const AnomalyIpcRequestContextV1* call,
    AnomalyByteSpanV1 request, AnomalyMutableByteSpanV1 response, std::size_t* size) noexcept {
    if (size) *size = 0;
    const auto caller = CallerId(call);
    if (!user || caller.empty() || request.size != 0 || response.size != 0)
        return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    auto& c = *static_cast<Context*>(user);
    if (!c.studio) return {ANOMALY_STATUS_V1_UNAVAILABLE};
    try {
        // Cancel queued work too, so a reload cannot spawn an orphan on the next tick.
        const auto cancel = [&](const auto& pending) {
            return pending.owner_plugin == caller;
        };
        {
            std::scoped_lock lock(c.mutex);
            std::erase_if(c.requests, cancel);
        }
        std::erase_if(c.batches, cancel);
        if (c.studio->DestroyOwned(caller)) c.status.clear();
        c.status_failed = false;
        Publish(c, !c.catalog->empty());
        return anomaly::sdk::Ok();
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED}; }
}

AnomalyStatusV1 ANOMALY_CALL HandleActor(void* user, const AnomalyIpcRequestContextV1*,
    AnomalyByteSpanV1 request, AnomalyMutableByteSpanV1 response, std::size_t* size) noexcept {
    if (size) *size = 0;
    studio_ipc::ModelRef ref{};
    if (!user || !size || !studio_ipc::Read(request, ref)) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    const auto& c = *static_cast<Context*>(user);
    const auto view = c.view.load();
    if (!view->ready || ref.generation != c.endpoints.Generation())
        return {ANOMALY_STATUS_V1_UNAVAILABLE};
    for (const auto& model : view->models)
        if (model.id == ref.id) return studio_ipc::Write(response, size, model.actor);
    return {ANOMALY_STATUS_V1_NOT_FOUND};
}

AnomalyStatusV1 ANOMALY_CALL HandleModel(void* user, const AnomalyIpcRequestContextV1*,
    AnomalyByteSpanV1 request, AnomalyMutableByteSpanV1 response, std::size_t* size) noexcept {
    if (size) *size = 0;
    studio_ipc::StudioModelQuery query;
    if (!user || !size || !studio_ipc::Read(request, query))
        return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    const auto& c = *static_cast<Context*>(user);
    const auto view = c.view.load();
    if (!view->ready) return {ANOMALY_STATUS_V1_UNAVAILABLE, 0, {}};
    const Model* next{};
    for (const auto& model : view->models) {
        if (model.id > query.after_id && (!next || model.id < next->id)) next = &model;
    }
    if (!next) return {ANOMALY_STATUS_V1_NOT_FOUND, 0, {}};
    const auto result = DescribeModel(*next, c.endpoints.Generation());
    return studio_ipc::Write(response, size, result);
}

AnomalyStatusV1 ANOMALY_CALL HandlePlace(void* user, const AnomalyIpcRequestContextV1*,
    AnomalyByteSpanV1 request, AnomalyMutableByteSpanV1, std::size_t* size) noexcept {
    if (size) *size = 0;
    studio_ipc::StudioPlacement move;
    if (!user || !size || !studio_ipc::Read(request, move) || !move.id ||
        !std::isfinite(move.yaw_degrees) ||
        !std::all_of(move.position_cm.begin(), move.position_cm.end(),
                     [](double v) { return std::isfinite(v); }))
        return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {}};

    auto& c = *static_cast<Context*>(user);
    const auto view = c.view.load();
    if (!view->ready) return {ANOMALY_STATUS_V1_UNAVAILABLE, 0, {}};
    if (move.generation != c.endpoints.Generation())
        return {ANOMALY_STATUS_V1_NOT_FOUND, 0, {}};
    const auto found = std::find_if(view->models.begin(), view->models.end(), [&](const Model& model) {
        return model.id == move.id;
    });
    if (found == view->models.end()) return {ANOMALY_STATUS_V1_NOT_FOUND, 0, {}};
    if (found->can_follow && c.follow.load()->enabled)
        return {ANOMALY_STATUS_V1_CONFLICT, 0, {}};
    try {
        Request(c, {Action::move, view->world, {}, found->id, 1,
            {move.position_cm[0], move.position_cm[1], move.position_cm[2]}, move.yaw_degrees});
        return anomaly::sdk::Ok();
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED, 0, {}}; }
}

void RegisterEndpoints(Context& c) noexcept {
    static constexpr studio_ipc::Binding bindings[]{
        {studio_ipc::kStudioModel, HandleModel},
        {studio_ipc::kStudioPlacement, HandlePlace},
        {studio_ipc::kCatalog, HandleCatalog},
        {studio_ipc::kSpawn, HandleSpawn},
        {studio_ipc::kSpawnResult, HandleSpawnResult},
        {studio_ipc::kRecast, HandleRecast},
        {studio_ipc::kFashions, HandleFashions},
        {studio_ipc::kSpawnFashion, HandleSpawnFashion},
        {studio_ipc::kParts, HandleParts},
        {studio_ipc::kClearOwned, HandleReset},
        {studio_ipc::kActor, HandleActor},
    };
    const auto* service = Query<AnomalyIpcServiceV1>(c.host, ANOMALY_IPC_SERVICE_V1_ID);
    c.endpoints.Start(service, &c, bindings);
}

void Status(Context& c, std::string text, bool warning = false) {
    if (c.status == text && c.status_failed == warning) return;
    c.status = std::move(text);
    c.status_failed = warning;
    if (c.process.core && c.process.core->log)
        c.process.core->log(c.process.core->user,
            warning ? ANOMALY_CORE_LOG_LEVEL_V1_WARNING : ANOMALY_CORE_LOG_LEVEL_V1_INFO,
            StringView("Character Studio: " + c.status));
}
std::string CharacterLabel(const Character& character,
                           const anomaly::sdk::Localizer& localizer) {
    if (character.code.find("046") != std::string::npos) {
        const std::array arguments{std::string_view(character.display_name)};
        return localizer.Format("label.protagonist_male", "{0} (male protagonist)", arguments);
    }
    if (character.code.find("051") != std::string::npos) {
        const std::array arguments{std::string_view(character.display_name)};
        return localizer.Format("label.protagonist_female", "{0} (female protagonist)", arguments);
    }
    return character.display_name;
}
Address ResolveSymbol(Context& c, const AnomalySignatureServiceV1* signatures,
                      const anomaly::sdk::Profile& profile, std::string_view name) {
    const auto result = anomaly::sdk::ResolveProfileSymbol(signatures,c.process.core,profile,name);
    if (!result) return 0;
    const auto& values = result.candidate->values;
    const auto offset = values.at("displacementOffset");
    const auto size = values.at("instructionSize");
    const auto subtract = values.at("subtract");
    if (offset > size || size - offset < sizeof(std::int32_t) || size > 16 || subtract > 256) return 0;
    std::int32_t displacement{};
    if (!c.process.Read(result.address+offset,&displacement,sizeof(displacement))) return 0;
    return result.address+size+displacement-subtract;
}
Address ProcessEvent(Context& c, const AnomalySignatureServiceV1* signatures,
                     const anomaly::sdk::Profile& profile) {
    const auto result = anomaly::sdk::ResolveProfileSymbol(signatures,c.process.core,profile,"ue5.ProcessEvent");
    if (!result) return 0;
    const auto skip = result.candidate->values.at("entryOffset");
    if (skip != 5 || result.address <= skip) return 0; // Host E9 rel32 detour ABI.
    const auto entry = result.address - skip;
    for (const auto& candidate : profile.symbol("ue5.ProcessEvent.prologue").candidates)
        if (candidate.entry.size() <= skip) return 0; // Require bytes beyond the observer jump.
    return Executable(entry) && anomaly::sdk::MatchesProfileEntry(
        c.process.core, profile, "ue5.ProcessEvent.prologue", entry, true) ? entry : 0;
}
AnomalyStatusV1 ANOMALY_CALL Load(const AnomalyHostApiV1* host, void** output) noexcept {
    if (!output) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    *output = nullptr;
    try {
        auto c = std::make_unique<Context>();
        c->host = host;
        c->localizer = anomaly::sdk::Localizer(host);
        c->process.core = Query<AnomalyCoreServiceV1>(host, ANOMALY_CORE_SERVICE_V1_ID);
        c->process.names = Query<AnomalyUe5NamesServiceV1>(host,
            ANOMALY_UE5_NAMES_SERVICE_V1_ID, offsetof(AnomalyUe5NamesServiceV1, find_utf8));
        c->process.objects = Query<AnomalyUe5ObjectsServiceV1>(host,
            ANOMALY_UE5_OBJECTS_SERVICE_V1_ID);
        c->process.framework = Query<AnomalyUe5FrameworkServiceV1>(host,
            ANOMALY_UE5_FRAMEWORK_SERVICE_V1_ID);
        c->session = Query<AnomalyNteSessionServiceV1>(host, ANOMALY_NTE_SESSION_SERVICE_V1_ID);
        c->player = Query<AnomalyNtePlayerServiceV1>(host, ANOMALY_NTE_PLAYER_SERVICE_V1_ID,
            offsetof(AnomalyNtePlayerServiceV1, hold_engage));
        const auto* signatures = Query<AnomalySignatureServiceV1>(host,
            ANOMALY_SIGNATURE_SERVICE_V1_ID);
        auto* core = c->process.core;
        auto loaded = anomaly::sdk::LoadProfile(anomaly::sdk::Host(host), "compatibility.profile.json",
            {"nte", "HTGame.exe", ".text", "character-studio-v1"});
        if (!loaded) return {ANOMALY_STATUS_V1_UNAVAILABLE,0,{}};
        auto resource = std::move(loaded).value();
        const auto registry = ResolveSymbol(*c,signatures,resource,"ue5.GObjects");
        c->world_slot = ResolveSymbol(*c,signatures,resource,"ue5.GWorld");
        c->process.entry = ProcessEvent(*c,signatures,resource);
        if (registry && c->world_slot && c->process.entry && core->read_memory &&
            c->process.names && c->process.names->resolve_utf8 &&
            c->process.names->resolve_ftext_utf8 && c->process.objects &&
            c->process.objects->find_exact && c->process.objects->generation &&
            c->process.framework &&
            c->process.framework->is_game_thread && c->session && c->session->snapshot) {
            const auto text = anomaly::sdk::ResolveProfileSymbol(
                signatures, core, resource, "ue5.FText.ToString");
            c->engine = std::make_unique<Engine>(c->process, std::move(resource), registry,
                                                 c->localizer);
            const auto& layout = c->engine->data_layout();
            if (layout.array_size == sizeof(NativeString) &&
                layout.array_data == offsetof(NativeString, data) &&
                layout.array_count == offsetof(NativeString, count) &&
                layout.array_capacity == offsetof(NativeString, capacity) &&
                Executable(text.address)) c->process.text_to_string = text.address;
            c->studio = std::make_unique<Studio>(*c->engine, c->localizer);
            Status(*c, c->localizer.Text("status.engine_ready",
                "Engine interfaces initialized; waiting for a world update"));
        } else {
            std::string missing;
            const auto require = [&](bool available, const char* label) {
                if (!available) { if (!missing.empty()) missing += ", "; missing += label; }
            };
            require(registry != 0, "GObjects");
            require(c->world_slot != 0, "GWorld");
            require(c->process.entry != 0, "ProcessEvent");
            require(core->read_memory != nullptr, "core.read_memory");
            require(c->process.names && c->process.names->resolve_utf8 &&
                    c->process.names->resolve_ftext_utf8, "ue5.names");
            require(c->process.objects && c->process.objects->find_exact &&
                    c->process.objects->generation,
                    "ue5.objects");
            require(c->process.framework && c->process.framework->is_game_thread, "ue5.framework");
            require(c->session && c->session->snapshot, "nte.session");
            const std::array arguments{std::string_view(missing)};
            Status(*c, c->localizer.Format("status.init_missing",
                "Initialization is missing: {0}; reload the plugin once the world is ready",
                arguments), true);
        }
        Publish(*c, false);
        *output = c.release();
        return anomaly::sdk::Ok();
    } catch (...) {
        // The status view must outlive this call, so the message stays a fixed literal.
        return {ANOMALY_STATUS_V1_UNAVAILABLE, 0,
            StringView("Character Studio failed to initialize: "
                       "check the layout resource and the log")};
    }
}
AnomalyStatusV1 ANOMALY_CALL CleanupGame(void* context) noexcept {
    if (!context) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    try {
        auto& c = *static_cast<Context*>(context);
        if (c.studio) c.studio->DestroyAll();
        c.batches.clear();
        return anomaly::sdk::Ok();
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED, 0, {}}; }
}
AnomalyStatusV1 ANOMALY_CALL Start(void* context) noexcept {
    if (!context) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    try {
        auto& c = *static_cast<Context*>(context);
        if (!c.config.Load(c.host, c.render.follow) || !c.parts_config.Initialize(c.host))
            return {ANOMALY_STATUS_V1_UNAVAILABLE, 0, {}};
        if (!c.parts_config.LoadDefaults())
            Status(c, c.localizer.Text("parts.load_failed", "Could not read accessory settings. Using defaults"), true);
        c.lifecycle = Query<AnomalyGameLifecycleServiceV1>(c.host, ANOMALY_GAME_LIFECYCLE_SERVICE_V1_ID);
        if (!c.lifecycle || !c.lifecycle->register_stop_cleanup || !c.lifecycle->unregister_stop_cleanup)
            return {ANOMALY_STATUS_V1_UNAVAILABLE, 0, {}};
        const auto registered = c.lifecycle->register_stop_cleanup(
            c.lifecycle->user, CleanupGame, &c, &c.cleanup);
        if (!anomaly::sdk::Succeeded(registered)) return registered;
        c.follow.store(std::make_shared<const FollowSettings>(c.render.follow));
        c.active = true;
        RegisterEndpoints(c);
        return anomaly::sdk::Ok();
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED, 0, {}}; }
}
AnomalyStatusV1 ANOMALY_CALL Stop(void* context, std::uint32_t) noexcept {
    if (!context) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    // The host has drained ordinary callbacks and run CleanupGame on Game before
    // entering Stop. Never call UE or schedule new game work on Lifecycle here.
    auto& c = *static_cast<Context*>(context);
    c.active = false;
    c.endpoints.Stop();
    if (c.studio && !c.studio->models().empty()) return {ANOMALY_STATUS_V1_FAILED, 0, {}};
    const bool parts_saved = c.parts_config.Flush();
    return c.config.Flush() && parts_saved ? anomaly::sdk::Ok() : AnomalyStatusV1{ANOMALY_STATUS_V1_FAILED, 0, {}};
}
void ANOMALY_CALL Unload(void* context) noexcept {
    auto* c = static_cast<Context*>(context);
    if (!c) return;
    c->endpoints.Stop();
    if (c->cleanup.id) static_cast<void>(c->lifecycle->unregister_stop_cleanup(c->lifecycle->user, c->cleanup));
    delete c;
}

LeaderPose FollowLeader(Context& c, Address world) {
    auto& ue = *c.engine;
    const auto pawn = ue.Call("/Script/Engine.GameplayStatics.GetPlayerPawn",
        ue.Find("/Script/Engine.Default__GameplayStatics"), [&](Engine::Parameters& p) {
            p.Put("WorldContextObject", world);
            p.Put("PlayerIndex", std::int32_t{0});
        }).Get<Address>("ReturnValue");
    if (!ue.IsA(pawn, "Character")) return {}; // No walking target while possessing a vehicle.
    const auto mesh = ue.ObjectField(pawn, "Mesh");
    const auto root = ue.ObjectField(pawn, "RootComponent");
    if (!ue.IsA(mesh, "SkeletalMeshComponent") || !ue.IsA(root, "SceneComponent")) return {};
    LeaderPose pose;
    pose.actor = ue.Pin(pawn);
    pose.position = ue.Call("/Script/Engine.SceneComponent.K2_GetComponentLocation", mesh)
        .Get<Vector>("ReturnValue");
    pose.mesh_yaw = ue.Call("/Script/Engine.SceneComponent.K2_GetComponentRotation", mesh)
        .Get<Vector>("ReturnValue").y;
    pose.yaw = ue.Call("/Script/Engine.SceneComponent.K2_GetComponentRotation", root)
        .Get<Vector>("ReturnValue").y;
    const auto movement = ue.ObjectField(pawn, "CharacterMovement");
    if (!ue.IsA(movement, "CharacterMovementComponent")) return {};
    const auto mode = ue.Value<std::uint8_t>(movement, ue.Class(movement),
        "MovementMode", "ByteProperty|EnumProperty");
    pose.grounded = mode == 1 || mode == 2; // UE MOVE_Walking / MOVE_NavWalking.
    return pose.position.finite() && std::isfinite(pose.yaw) && std::isfinite(pose.mesh_yaw)
        ? pose : LeaderPose{};
}

void ANOMALY_CALL Update(void* context, double delta) noexcept {
    if (!context) return;
    auto& c = *static_cast<Context*>(context);
    if (!c.active || !c.studio || !c.process.framework->is_game_thread ||
        !c.process.framework->is_game_thread(c.process.framework->user)) return;
    try {
        const auto follow = c.follow.load();
        if (follow != c.applied_follow) {
            c.applied_follow = follow;
            c.follow_failed = false;
            c.status_failed = false;
            c.studio->RetryFollow();
        }
        AnomalyNteSessionSnapshotV1 session{sizeof(session)};
        AnomalyNtePlayerSnapshotV1 player{sizeof(player)};
        const bool ready = c.session->snapshot(c.session->user, &session).code == 0 &&
            session.state == ANOMALY_NTE_SESSION_V1_WORLD_READY && session.world.id;
        // Re-query after loading/world transitions: the table may be unpublished or
        // retired, and querying the current service arms the Host player sampler.
        if (ready)
            c.player = Query<AnomalyNtePlayerServiceV1>(c.host, ANOMALY_NTE_PLAYER_SERVICE_V1_ID,
                offsetof(AnomalyNtePlayerServiceV1, hold_engage));
        const bool player_ready = ready && c.player && c.player->snapshot &&
            c.player->snapshot(c.player->user, &player).code == 0 &&
            (player.flags & ANOMALY_NTE_SNAPSHOT_V1_VALID) &&
            !(player.flags & ANOMALY_NTE_SNAPSHOT_V1_STALE);
        const Handle world = ready ? session.world : Handle{};
        // Session.world is {1, world_generation}, NOT an encoded UObject handle.
        // Keep that lifecycle token separate from the pinned native UWorld.
        if (!Same(world, c.session_world)) {
            c.studio->World({});
            c.session_world = world;
            c.catalog = std::make_shared<const std::vector<Character>>();
            c.batches.clear();
            c.needs_catalog = true;
            c.until_refresh = 0;
            c.player_ready = false;
            c.follow_failed = false;
            Status(c, ready ? c.localizer.Text("status.reading_catalog",
                                "Reading the complete character catalog")
                            : c.localizer.Text("status.waiting_world",
                                "Waiting for the world to be ready"));
            Publish(c, false);
        }
        std::vector<Command> commands;
        {
            std::scoped_lock lock(c.mutex);
            commands.swap(c.requests);
        }
        if (!ready) {
            const std::string state = std::to_string(session.state);
            const std::array arguments{std::string_view(state)};
            Status(c, c.localizer.Format("status.waiting_world_session",
                "Waiting for the world to be ready; session state={0}", arguments));
            Publish(c, false);
            return; // Loading commands are discarded, not replayed into a new world.
        }
        const auto native_world = c.engine->Read<Address>(c.world_slot);
        if (!c.engine->IsA(native_world, "World"))
            throw std::runtime_error(c.localizer.Text("error.world_invalid",
                "GWorld does not expose a valid UWorld yet; refresh the catalog"));
        const auto object_world = c.engine->Pin(native_world);
        if (!object_world.id)
            throw std::runtime_error(c.localizer.Text("error.world_handle_invalid",
                "The UWorld object handle failed validation; refresh the catalog"));
        if (!Same(object_world, c.studio->world())) {
            c.studio->World(object_world);
            c.needs_catalog = true;
            c.follow_failed = false;
        }
        for (const auto& cmd : commands)
            if (cmd.action == Action::refresh && Same(cmd.world, world)) c.needs_catalog = true;
        bool changed = false;
        if (c.needs_catalog) {
            c.needs_catalog = false; // A failed catalog is retried only on explicit refresh.
            c.studio->Catalog();
            c.catalog = std::make_shared<const std::vector<Character>>(c.studio->characters());
            // Check the reported failing contract at world readiness, without
            // creating or moving an actor. Keep a usable catalog on failure.
            const auto& movement = c.engine->Bind("/Script/Engine.Actor.K2_SetActorLocationAndRotation");
            if (c.process.core && c.process.core->log)
                c.process.core->log(c.process.core->user, ANOMALY_CORE_LOG_LEVEL_V1_INFO,
                    StringView("Character Studio: K2_SetActorLocationAndRotation contract "
                               "validated, ParmsSize=" + std::to_string(movement.size)));
            const std::string characters = std::to_string(c.catalog->size());
            const std::string catalog_state = player_ready
                ? c.localizer.Text("status.spawn_ready", "local models can be spawned repeatedly")
                : c.localizer.Text("status.player_pending",
                    "the player position is not ready, browsing stays available");
            const std::array arguments{std::string_view(characters), std::string_view(catalog_state)};
            Status(c, c.localizer.Format("status.catalog_loaded",
                "Catalog loaded: {0} characters; {1}", arguments));
            changed = true;
        }
        if (player_ready != c.player_ready) {
            c.player_ready = player_ready;
            Status(c, player_ready
                ? c.localizer.Text("status.player_ready",
                    "The player position is ready, so characters can be spawned")
                : c.localizer.Text("status.player_pending",
                    "the player position is not ready, browsing stays available"));
            changed = true;
        }
        for (const auto& cmd : commands) {
            if (!Same(cmd.world, world)) continue;
            changed = true;
            switch (cmd.action) {
            case Action::refresh:
                break;
            case Action::spawn: {
                if (!player_ready)
                    throw std::runtime_error(c.localizer.Text("error.player_not_ready",
                        "The player position is not ready; the catalog can be browsed, spawn later"));
                if (!cmd.count || !cmd.position.finite() || !std::isfinite(cmd.yaw) ||
                    !std::isfinite(cmd.spacing) || cmd.spacing <= 0)
                    throw std::runtime_error(c.localizer.Text("error.spawn_arguments_invalid",
                        "The count, position, angle or spacing is not valid"));
                if (cmd.spawn_request && cmd.model) {
                    const auto* previous = FindStudioModel(c.studio->models(), cmd.model);
                    if (!previous || follow->enabled ||
                        (cmd.recast ? previous->owner_plugin != cmd.owner_plugin : previous->character != cmd.character)) {
                        break;
                    }
                    // Spawn may reallocate the model list. Only use the id afterwards.
                    const auto id = c.studio->Spawn(cmd.character, cmd.fashion, previous->position,
                                                    previous->yaw, previous->owner_plugin,
                                                    {cmd.spawn_request, cmd.owner_plugin});
                    try {
                        c.studio->Destroy(cmd.model);
                    } catch (...) {
                        c.studio->Destroy(id);
                        throw;
                    }
                    break;
                }
                AnomalyNteCameraSnapshotV1 camera{sizeof(camera)};
                if (!c.player->camera_snapshot ||
                    c.player->camera_snapshot(c.player->user, &camera).code != 0 ||
                    !(camera.flags & ANOMALY_NTE_SNAPSHOT_V1_VALID) ||
                    (camera.flags & (ANOMALY_NTE_SNAPSHOT_V1_STALE | ANOMALY_NTE_SNAPSHOT_V1_PARTIAL)) ||
                    !Same(camera.world, world) || !Same(camera.player, player.handle) ||
                    !std::isfinite(camera.rotation[1]))
                    throw std::runtime_error(c.localizer.Text("error.camera_not_ready",
                        "The player camera is not ready; spawn later"));
                const auto pawn = c.engine->Call(
                    "/Script/Engine.GameplayStatics.GetPlayerPawn",
                    c.engine->Find("/Script/Engine.Default__GameplayStatics"),
                    [&](Engine::Parameters& p) {
                        p.Put("WorldContextObject", native_world);
                        p.Put("PlayerIndex", std::int32_t{0});
                    }).Get<Address>("ReturnValue");
                if (!c.engine->IsA(pawn, "Character"))
                    throw std::runtime_error(c.localizer.Text("error.pawn_not_ready",
                        "The player character is not ready; spawn later"));
                const auto mesh = c.engine->ObjectField(pawn, "Mesh");
                if (!c.engine->IsA(mesh, "SkeletalMeshComponent"))
                    throw std::runtime_error(c.localizer.Text("error.player_mesh_not_ready",
                        "The player body mesh is not ready; spawn later"));
                // Match the visible mesh, including its rotation relative to the Pawn.
                // Placement and grid axes below remain camera-relative.
                const auto facing = c.engine->Call(
                    "/Script/Engine.SceneComponent.K2_GetComponentRotation", mesh)
                    .Get<Vector>("ReturnValue");
                if (!std::isfinite(facing.y))
                    throw std::runtime_error(c.localizer.Text("error.player_facing_not_ready",
                        "The player body facing is not ready; spawn later"));
                const auto yaw = std::remainder(
                    std::remainder(facing.y, 360.0) + std::remainder(cmd.yaw, 360.0), 360.0);
                const auto radians = std::remainder(camera.rotation[1], 360.0) *
                    3.14159265358979323846 / 180.0;
                const auto cosine = std::cos(radians), sine = std::sin(radians);
                c.batches.push_back({cmd.character, cmd.count,
                    {player.position[0] + cosine * cmd.position.x - sine * cmd.position.y,
                     player.position[1] + sine * cmd.position.x + cosine * cmd.position.y,
                     player.position[2] + cmd.position.z}, yaw,
                    {-sine * cmd.spacing, cosine * cmd.spacing, 0},
                    {cosine * cmd.spacing, sine * cmd.spacing, 0}, 0, cmd.fashion, cmd.spawn_request, cmd.owner_plugin});
                c.status_failed = false;
                c.status = c.localizer.Text("status.spawning",
                    "Spawning frame by frame; the plugin sets no total limit");
                break;
            }
            case Action::set_part: {
                const auto* model = FindStudioModel(c.studio->models(), cmd.model);
                if (!model || !model->part_names.contains(cmd.part_asset)) break;
                if (!c.studio->SetPart(cmd.model, cmd.part_asset, cmd.part_mode)) {
                    Status(c, c.localizer.Text("parts.failed", "Could not update this accessory"), true);
                    break;
                }
                const auto key = model->body_name + "/" + model->part_names.at(cmd.part_asset);
                if (!c.parts_config.Save(key, cmd.part_mode))
                    Status(c, c.localizer.Text("parts.save_failed", "Applied, but could not save the accessory setting"), true);
                else
                    Status(c, c.localizer.Text("parts.applied", "Accessory updated"));
                break;
            }
            case Action::destroy:
                c.studio->Destroy(cmd.model);
                c.status_failed = false;
                c.status = c.localizer.Text("status.destroy_requested",
                    "Destruction of the selected model requested");
                break;
            case Action::clear:
                c.batches.clear();
                c.studio->DestroyAll();
                c.status_failed = false;
                c.status = c.localizer.Text("status.clear_requested",
                    "Queue cancelled; destroying every model from this plugin requested");
                break;
            case Action::move:
                c.studio->Move(cmd.model, cmd.position, cmd.yaw);
                c.status_failed = false;
                c.status = c.localizer.Text("status.move_confirmed",
                    "Model position read back and confirmed");
                break;
            case Action::cancel:
                c.batches.clear();
                c.status_failed = false;
                c.status = c.localizer.Text("status.cancel_requested",
                    "Pending spawn queue cancelled");
                break;
            }
        }
        if (!c.batches.empty()) {
            auto& batch = c.batches.front();
            const auto column = batch.placed % 3, row = batch.placed / 3;
            const Vector position{
                batch.position.x + column * batch.right.x + row * batch.forward.x,
                batch.position.y + column * batch.right.y + row * batch.forward.y,
                batch.position.z};
            c.studio->Spawn(batch.character, batch.fashion, position, batch.yaw, batch.owner_plugin,
                             {batch.spawn_request, batch.owner_plugin}, &c.parts_config.defaults);
            ++batch.placed;
            if (!--batch.remaining) c.batches.pop_front();
            changed = true;
            if (c.batches.empty()) {
                const std::string models = std::to_string(c.studio->models().size());
                const std::array arguments{std::string_view(models)};
                Status(c, c.localizer.Format("status.spawn_done",
                    "Spawning finished: {0} models present", arguments));
            }
        }
        if (std::isfinite(delta) && delta > 0) c.until_refresh -= delta;
        if (player_ready && (c.until_refresh <= 0 || changed)) {
            try {
                const auto report = c.studio->SyncOutfit(native_world);
                if (!report.empty() && c.process.core && c.process.core->log)
                    c.process.core->log(c.process.core->user, ANOMALY_CORE_LOG_LEVEL_V1_INFO,
                        StringView("Character Studio: outfit " + report));
                c.outfit_error = false;
            } catch (const std::exception& error) {
                if (!c.outfit_error && c.process.core && c.process.core->log)
                    c.process.core->log(c.process.core->user, ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
                        StringView(std::string("Character Studio: outfit sync: ") + error.what()));
                c.outfit_error = true;
            }
        }
        if (c.until_refresh <= 0) {
            const auto removed = c.studio->RefreshModels();
            if (removed) {
                const auto count = std::to_string(removed);
                const std::array arguments{std::string_view(count)};
                Status(c, c.localizer.Format("status.models_unavailable",
                    "The engine no longer exposes {0} models; their entries were removed", arguments), true);
            }
            c.until_refresh = RefreshSeconds;
            changed = true;
        }
        auto frame = c.studio->BeginFrame();
        if (!c.follow_failed) {
            try {
                const auto leader = follow->enabled && player_ready && !c.studio->models().empty()
                    ? FollowLeader(c, native_world) : LeaderPose{};
                c.studio->Follow(*follow, leader.actor.id ? &leader : nullptr, delta, frame);
                for (const auto& model : c.studio->models()) if (!model.follow_error.empty()) {
                    const auto id = std::to_string(model.id);
                    const std::array arguments{std::string_view(id), std::string_view(model.follow_error)};
                    Status(c, c.localizer.Format("status.follow_model_failed",
                        "Model #{0} stopped following: {1}; other models continue, toggle following to retry",
                        arguments), true);
                    break;
                }
                changed = changed || follow->enabled;
            } catch (const std::exception& error) {
                c.follow_failed = true;
                // A mismatched optional follow binding is tried once per world/settings change.
                try { c.studio->Follow({}, nullptr, delta, frame); } catch (...) {}
                const std::string detail = error.what();
                const std::array arguments{std::string_view(detail)};
                Status(c, c.localizer.Format("status.follow_failed",
                    "Following stopped: {0}; toggle following to retry", arguments), true);
                changed = true;
            }
        }
        c.studio->Animate(delta, frame);
        if (changed) Publish(c, !c.catalog->empty());
    } catch (const std::exception& error) {
        c.batches.clear();
        try {
            const std::string detail = error.what();
            const std::array arguments{std::string_view(detail)};
            Status(c, c.localizer.Format("status.failed", "Operation failed: {0}", arguments),
                   true);
            Publish(c, !c.catalog->empty() && !c.process.faulted);
        } catch (...) {}
    } catch (...) {
        c.batches.clear();
        try {
            c.status_failed = true;
            c.status = c.localizer.Text("status.exception",
                "A model operation raised an exception; the spawn queue was cancelled");
            Publish(c, false);
        } catch (...) {}
    }
}
void Request(Context& c, Command command) {
    std::scoped_lock lock(c.mutex);
    c.requests.push_back(std::move(command));
}
void Text(const AnomalyUiServiceV1* ui, const std::string& text) {
    ui->text(ui->user, StringView(text));
}
bool Button(const AnomalyUiServiceV1* ui, const std::string& label) {
    return ui->button(ui->user, StringView(label), 0, 0) != 0;
}
struct GridScope {
    const AnomalyUiServiceV1* ui;
    bool open;
    ~GridScope() { if (open) ui->end_table(ui->user); }
};
// Leave a small label gutter; only the numeric field grows, never its native step buttons.
void ModelCoordinate(const AnomalyUiServiceV1* ui, const char* label, double& value,
                     double step, double fast_step) {
    if (ui->struct_size >= offsetof(AnomalyUiServiceV1, set_next_item_width) +
            sizeof(ui->set_next_item_width) && ui->set_next_item_width)
        ui->set_next_item_width(ui->user, -52);
    ui->input_double(ui->user, StringView(label), &value, step, fast_step);
}
struct ChildScope {
    const AnomalyUiServiceV1* ui;
    bool open;
    ~ChildScope() { ui->end_child(ui->user); }
};
struct TabBarScope {
    const AnomalyUiServiceV1* ui;
    bool open;
    void Close() {
        if (!open) return;
        open = false;
        ui->end_tab_bar(ui->user);
    }
    ~TabBarScope() { Close(); }
};
struct TabItemScope {
    const AnomalyUiServiceV1* ui;
    bool open;
    ~TabItemScope() { if (open) ui->end_tab_item(ui->user); }
};
std::string FormationLabel(const anomaly::sdk::Localizer& localizer, Formation formation) {
    switch (formation) {
    case Formation::back: return localizer.Text("formation.back", "Staggered behind");
    case Formation::around: return localizer.Text("formation.around", "Circle around");
    case Formation::diamond: return localizer.Text("formation.diamond", "Diamond");
    case Formation::front: return localizer.Text("formation.front", "In front");
    case Formation::line: return localizer.Text("formation.line", "Single file");
    case Formation::columns: return localizer.Text("formation.columns", "Two columns");
    case Formation::wall: return localizer.Text("formation.wall", "Rows behind");
    case Formation::vee: return localizer.Text("formation.vee", "V formation");
    case Formation::wedge: return localizer.Text("formation.wedge", "Triangle behind");
    case Formation::scatter: return localizer.Text("formation.scatter", "Scattered behind");
    case Formation::abreast: return localizer.Text("formation.abreast", "Side by side");
    case Formation::arrow: return localizer.Text("formation.arrow", "Arrowhead");
    case Formation::escort: return localizer.Text("formation.escort", "Flanking escort");
    case Formation::left: return localizer.Text("formation.left", "On the left");
    case Formation::right: return localizer.Text("formation.right", "On the right");
    case Formation::halfback: return localizer.Text("formation.halfback", "Semicircle behind");
    case Formation::halffront: return localizer.Text("formation.halffront", "Semicircle in front");
    case Formation::square: return localizer.Text("formation.square", "Square");
    case Formation::cross: return localizer.Text("formation.cross", "Cross");
    case Formation::star: return localizer.Text("formation.star", "Star");
    case Formation::spiral: return localizer.Text("formation.spiral", "Spiral");
    case Formation::heart: return localizer.Text("formation.heart", "Heart");
    case Formation::count: break;
    }
    return {};
}
void ANOMALY_CALL Draw(void* context, const AnomalyUiServiceV1* ui) noexcept {
    if (!context || !ui || ui->struct_size < offsetof(AnomalyUiServiceV1, end_tab_bar) +
            sizeof(ui->end_tab_bar) ||
        !ui->begin_window || !ui->end_window || !ui->text || !ui->button ||
        !ui->begin_child || !ui->end_child || !ui->same_line ||
        !ui->checkbox || !ui->input_text || !ui->input_uint32 || !ui->input_double ||
        !ui->begin_tab_bar || !ui->begin_tab_item || !ui->end_tab_item || !ui->end_tab_bar) return;
    try {
        auto& c = *static_cast<Context*>(context);
        auto& r = c.render;
        const auto view = c.view.load();
        if (!r.window_initialized && ui->set_next_window_size) {
            ui->set_next_window_size(ui->user, 820, 460, 0);
            r.window_initialized = true;
        }
        int open = 1;
        anomaly::sdk::UiWindow window(ui, c.localizer.Text("window.title", "Character Studio"),
                                      &open);
        if (!window) return;
        if (!Same(r.world, view->world)) {
            r.world = view->world;
            r.selected = 0;
            r.character = {};
            r.character_page = r.model_page = 0;
        }
        const auto same_line = [&] {
            if (ui->struct_size >= offsetof(AnomalyUiServiceV1, same_line) +
                    sizeof(ui->same_line) && ui->same_line) ui->same_line(ui->user, 0, -1);
        };
        const auto enabled_button = [&](const std::string& label, bool enabled) {
            if (ui->struct_size >= offsetof(AnomalyUiServiceV1, button_enabled) +
                    sizeof(ui->button_enabled) && ui->button_enabled)
                return ui->button_enabled(ui->user, StringView(label), 0, 0, enabled) != 0;
            return Button(ui, label) && enabled;
        };
        constexpr std::size_t character_page_size = 12, model_page_size = 8;
        const auto pager = [&](std::size_t& page, std::size_t count, const char* id,
                               std::size_t page_size) {
            const auto pages = (count + page_size - 1) / page_size;
            if (page >= pages) page = pages ? pages - 1 : 0;
            if (enabled_button(c.localizer.Text("action.previous_page", "Previous") + "##" + id,
                               page > 0)) --page;
            same_line();
            Text(ui, std::to_string(pages ? page + 1 : 0) + " / " + std::to_string(pages));
            same_line();
            if (enabled_button(c.localizer.Text("action.next_page", "Next") + "##" + id,
                               page + 1 < pages)) ++page;
        };
        TabBarScope tabs{ui, ui->begin_tab_bar(ui->user, StringView("character-studio-tabs"),
                                             ANOMALY_UI_TAB_BAR_V1_NONE) != 0};
        if (!tabs.open) return;
        {
            TabItemScope tab{ui, ui->begin_tab_item(ui->user,
                                                   StringView(c.localizer.Text("tab.spawn", "Spawn")),
                                                   nullptr, 0, 1) != 0};
            if (tab.open) {
                if (ui->input_text(ui->user, StringView(c.localizer.Text("label.search", "Search")),
                                   r.filter, sizeof(r.filter), 0))
                    r.character_page = 0;
                same_line();
                if (Button(ui, c.localizer.Text("action.refresh", "Refresh")))
                    Request(c, {Action::refresh, view->world});
                std::vector<const Character*> filtered;
                const Character* selected{};
                for (const auto& item : *view->characters) {
                    if (item.display_name.find(r.filter) != std::string::npos ||
                        item.code.find(r.filter) != std::string::npos) {
                        filtered.push_back(&item);
                        if (item.id == r.character) selected = &item;
                    }
                }
                if (!selected && !filtered.empty()) {
                    selected = filtered.front();
                    r.character = selected->id;
                }
                pager(r.character_page, filtered.size(), "characters", character_page_size);
                {
                    GridScope grid{ui, ui->begin_table && ui->end_table && ui->table_next_row &&
                        ui->table_next_column && ui->begin_table(ui->user,
                            StringView("character-grid"), 3,
                            ANOMALY_UI_TABLE_V1_SIZING_STRETCH_PROP, 0, 0) != 0};
                    const auto start = r.character_page * character_page_size;
                    for (std::size_t i = start;
                         i < filtered.size() && i < start + character_page_size; ++i) {
                        if (grid.open) {
                            if ((i - start) % 3 == 0) ui->table_next_row(ui->user);
                            ui->table_next_column(ui->user);
                        } else if ((i - start) % 3 != 0) same_line();
                        const auto& item = *filtered[i];
                        const auto label = CharacterLabel(item, c.localizer) +
                            "###character-" + item.code;
                        int checked = item.id == r.character;
                        if (ui->checkbox(ui->user, StringView(label), &checked) && checked) {
                            selected = &item;
                            r.character = item.id;
                            r.fashion = {};
                        }
                    }
                }
                if (filtered.empty()) {
                    Text(ui, view->characters->empty()
                        ? c.localizer.Text("status.catalog_empty", "The catalog has no characters")
                        : c.localizer.Text("status.no_match", "No character matches the filter"));
                }
                if (selected) {
                    const auto selected_label = CharacterLabel(*selected, c.localizer);
                    const std::array arguments{std::string_view(selected_label)};
                    Text(ui, c.localizer.Format("text.selected", "Selected: {0}", arguments));
                }
                ui->input_uint32(ui->user, StringView(c.localizer.Text("label.count", "Count")),
                                 &r.count, 1, 10);
                Text(ui, c.localizer.Text("label.appearance", "Appearance"));
                int default_fashion = r.fashion.index == 0;
                if (ui->checkbox(ui->user, StringView(c.localizer.Text("label.appearance_default",
                        "Default")), &default_fashion) && default_fashion)
                    r.fashion = {};
                if (selected) {
                    for (const auto& fashion : selected->fashions) {
                        int checked = fashion.id == r.fashion;
                        const auto label = fashion.label + "##fashion-" + std::to_string(fashion.id.index);
                        if (ui->checkbox(ui->user, StringView(label), &checked) && checked)
                            r.fashion = fashion.id;
                    }
                }
                if (enabled_button(c.localizer.Text("action.spawn", "Spawn"),
                                   view->ready && selected && r.count > 0))
                    Request(c, {Action::spawn, view->world, r.character, 0, r.count,
                                r.offset, r.facing_offset, r.spacing, r.fashion});
                if (view->queued) {
                    same_line();
                    const std::string queued = std::to_string(view->queued);
                    const std::array arguments{std::string_view(queued)};
                    if (Button(ui, c.localizer.Format("action.cancel_queue", "Cancel queue ({0})",
                            arguments)))
                        Request(c, {Action::cancel, view->world});
                }
            }
        }
        {
            const std::string model_count = std::to_string(view->models.size());
            const std::array tab_arguments{std::string_view(model_count)};
            const auto tab_label = c.localizer.Format("tab.models", "Spawned ({0})",
                tab_arguments) + "###models";
            TabItemScope tab{ui, ui->begin_tab_item(ui->user, StringView(tab_label),
                                                   nullptr, 0, 1) != 0};
            if (tab.open) {
                if (view->models.empty()) Text(ui, c.localizer.Text("status.no_models", "No models yet"));
                else {
                    const Model* selected{};
                    for (const auto& model : view->models)
                        if (model.id == r.selected) selected = &model;
                    {
                        ChildScope list{ui, ui->begin_child(ui->user,
                            StringView("model-list"), 220, 0, ANOMALY_UI_CHILD_V1_AUTO_RESIZE_Y) != 0};
                        if (list.open) {
                            pager(r.model_page, view->models.size(), "models", model_page_size);
                            for (std::size_t i = r.model_page * model_page_size;
                                 i < view->models.size() && i < (r.model_page + 1) * model_page_size; ++i) {
                                const auto& model = view->models[i];
                                const auto label = model.label.substr(0, model.label.find(" ["));
                                if (Button(ui, "#" + std::to_string(model.id) + " " + label)) {
                                    selected = &model;
                                    r.selected = model.id;
                                    r.position = model.position;
                                    r.model_yaw = model.yaw;
                                }
                            }
                            if (Button(ui, c.localizer.Text("action.clear_all", "Clear all")))
                                Request(c, {Action::clear, view->world});
                        }
                    }
                    same_line();
                    ChildScope editor{ui, ui->begin_child(ui->user,
                        StringView("model-editor"), 0, 0, ANOMALY_UI_CHILD_V1_AUTO_RESIZE_Y) != 0};
                    if (editor.open && selected) {
                        const std::string model_id = std::to_string(selected->id);
                        const std::string pose = selected->animation == "run"
                            ? c.localizer.Text("label.running", " · Running")
                            : selected->animation == "walk"
                            ? c.localizer.Text("label.walking", " · Walking")
                            : selected->animation.starts_with("loop")
                            ? c.localizer.Text("label.idle", " · Idle")
                            : c.localizer.Text("label.reference_pose", " · Reference pose");
                        const std::array arguments{std::string_view(model_id),
                                                   std::string_view(pose)};
                        Text(ui, c.localizer.Format("text.editing", "Edit #{0}{1}", arguments));
                        Text(ui, c.localizer.Text("parts.title", "Outfit accessories"));
                        if (selected->part_names.empty()) {
                            Text(ui, c.localizer.Text("parts.empty", "This outfit has no separate accessories"));
                        } else {
                            std::map<std::string, unsigned> counts;
                            std::map<std::uint64_t, std::string> labels;
                            for (const auto& [key, asset] : selected->part_names) {
                                labels[key] = anomaly::plugins::outfit::PartLabel(c.localizer, asset);
                                ++counts[labels[key]];
                            }
                            for (const auto& [key, asset] : selected->part_names) {
                                const auto found = selected->manual_visibility.find(key);
                                const auto mode = found == selected->manual_visibility.end() ? studio_ipc::PartMode::automatic :
                                    (found->second ? studio_ipc::PartMode::show : studio_ipc::PartMode::hide);
                                const auto suffix = "##part-" + model_id + "-" + std::to_string(key);
                                const auto option = [&](const std::string& label, studio_ipc::PartMode choice) {
                                    int checked = mode == choice;
                                    if (ui->checkbox(ui->user, StringView(label + suffix), &checked) && checked) {
                                        Command command{Action::set_part, view->world, {}, selected->id};
                                        command.part_asset = key;
                                        command.part_mode = choice;
                                        Request(c, command);
                                    }
                                };
                                option(c.localizer.Text("parts.auto", "Auto"), studio_ipc::PartMode::automatic);
                                same_line();
                                option(c.localizer.Text("parts.show", "Show"), studio_ipc::PartMode::show);
                                same_line();
                                option(c.localizer.Text("parts.hide", "Hide"), studio_ipc::PartMode::hide);
                                same_line();
                                const auto& label = labels.at(key);
                                Text(ui, counts.at(label) > 1 ? asset : label);
                            }
                        }
                        if (ui->separator) ui->separator(ui->user);
                        if (!selected->follow_error.empty()) Text(ui, selected->follow_error);
                        if (!selected->can_follow)
                            Text(ui, c.localizer.Text("hint.follow_unavailable",
                                "Following unavailable: matching idle, walk or run animations are missing"));
                        if (r.follow.enabled && selected->can_follow)
                            Text(ui, c.localizer.Text("hint.follow_edit",
                                "Open Follow to stop following before editing this model's position"));
                        ModelCoordinate(ui, "X", r.position.x, 10, 100);
                        ModelCoordinate(ui, "Y", r.position.y, 10, 100);
                        ModelCoordinate(ui, "Z", r.position.z, 10, 100);
                        ModelCoordinate(ui, c.localizer.Text("label.facing", "Facing").c_str(),
                                        r.model_yaw, 5, 45);
                        if (enabled_button(c.localizer.Text("action.apply", "Apply"),
                                !r.follow.enabled || !selected->can_follow))
                            Request(c, {Action::move, view->world, {}, r.selected, 1, r.position, r.model_yaw});
                        same_line();
                        if (Button(ui, c.localizer.Text("action.destroy_selected", "Destroy selected")))
                            Request(c, {Action::destroy, view->world, {}, r.selected});
                    } else if (editor.open) {
                        Text(ui, c.localizer.Text("hint.select_model",
                            "Select a model on the left to edit it"));
                    }
                }
            }
        }
        {
            TabItemScope tab{ui, ui->begin_tab_item(ui->user,
                                                   StringView(c.localizer.Text("tab.follow", "Follow")),
                                                   nullptr, 0, 1) != 0};
            if (tab.open) {
                Text(ui, c.localizer.Text("section.follow", "Player following"));
                int following = r.follow.enabled;
                bool follow_changed = ui->checkbox(ui->user,
                    StringView(c.localizer.Text("settings.follow_enabled", "Follow the player")), &following) != 0;
                r.follow.enabled = following != 0;
                const auto available = std::to_string(std::count_if(view->models.begin(), view->models.end(),
                    [](const Model& model) { return model.can_follow; }));
                const auto total = std::to_string(view->models.size());
                const std::array count_arguments{std::string_view(available), std::string_view(total)};
                Text(ui, c.localizer.Format("text.follow_available", "Available: {0}/{1} models", count_arguments));
                Text(ui, c.localizer.Text("section.follow_formation", "Formation"));
                {
                    GridScope grid{ui, ui->begin_table && ui->end_table && ui->table_next_row &&
                        ui->table_next_column && ui->begin_table(ui->user, StringView("follow-formations"),
                            4, ANOMALY_UI_TABLE_V1_SIZING_STRETCH_PROP, 0, 0) != 0};
                    for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(Formation::count); ++i) {
                        if (grid.open) {
                            if (i % 4 == 0) ui->table_next_row(ui->user);
                            ui->table_next_column(ui->user);
                        } else if (i % 4) same_line();
                        const auto formation = static_cast<Formation>(i);
                        int selected = r.follow.formation == formation;
                        if (ui->checkbox(ui->user, StringView(FormationLabel(c.localizer, formation)), &selected) && selected) {
                            r.follow.formation = formation;
                            follow_changed = true;
                        }
                    }
                }
                follow_changed = (ui->input_double(ui->user,
                    StringView(c.localizer.Text("settings.follow_distance", "Follow distance (cm)")),
                    &r.follow.distance, 10, 100) != 0) || follow_changed;
                follow_changed = (ui->input_double(ui->user,
                    StringView(c.localizer.Text("settings.follow_spacing", "Follower spacing (cm)")),
                    &r.follow.spacing, 10, 100) != 0) || follow_changed;
                int look = r.follow.look_at_player;
                follow_changed = (ui->checkbox(ui->user,
                    StringView(c.localizer.Text("settings.follow_look", "Face the player when stopped")), &look) != 0) || follow_changed;
                r.follow.look_at_player = look != 0;
                if (follow_changed) {
                    const auto previous = c.follow.load();
                    r.follow.distance = std::isfinite(r.follow.distance)
                        ? std::clamp(r.follow.distance, 50.0, 2000.0) : previous->distance;
                    r.follow.spacing = std::isfinite(r.follow.spacing)
                        ? std::clamp(r.follow.spacing, 50.0, 1000.0) : previous->spacing;
                    c.follow.store(std::make_shared<const FollowSettings>(r.follow));
                    c.config.Save(r.follow);
                }
                Text(ui, c.localizer.Text("hint.follow",
                    "Each companion moves and animates independently; rear formations follow the route, other formations surround the player"));
            }
        }
        {
            TabItemScope tab{ui, ui->begin_tab_item(ui->user,
                                                   StringView(c.localizer.Text("tab.settings", "Settings")),
                                                   nullptr, 0, 1) != 0};
            if (tab.open) {
                Text(ui, c.localizer.Text("section.spawn_position",
                    "Spawn position (camera relative, centimeters)"));
                ui->input_double(ui->user, StringView(c.localizer.Text("label.forward_back", "Forward / back")),
                                 &r.offset.x, 10, 100);
                ui->input_double(ui->user, StringView(c.localizer.Text("label.left_right", "Left / right")),
                                 &r.offset.y, 10, 100);
                ui->input_double(ui->user, StringView(c.localizer.Text("label.height", "Height")),
                                 &r.offset.z, 10, 100);
                ui->input_double(ui->user,
                                 StringView(c.localizer.Text("label.spacing", "Spacing (centimeters)")),
                                 &r.spacing, 10, 50);
                Text(ui, c.localizer.Text("section.model_facing",
                    "Model body facing (matches the player by default)"));
                ui->input_double(ui->user,
                                 StringView(c.localizer.Text("label.facing_offset",
                                                             "Body rotation offset (degrees)")),
                                 &r.facing_offset, 5, 45);
            }
        }
        tabs.Close();
        if (!view->ready || view->failed) Text(ui, view->status);
    } catch (...) {
        // SDK callback boundary: no exception may cross into Host rendering.
    }
}
} // namespace

ANOMALY_SDK_EXPORT AnomalyStatusV1 ANOMALY_CALL AnomalyPluginEntryV1(
    AnomalyPluginDescriptorV1* descriptor) {
    if (!descriptor || descriptor->struct_size < sizeof(*descriptor))
        return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    *descriptor = {
        sizeof(*descriptor), ANOMALY_PLUGIN_API_V1_MAJOR, ANOMALY_PLUGIN_API_V1_MINOR,
        StringView("anomaly.character-studio"), StringView("Character Studio"),
        StringView("Anomaly"), StringView("1.0.0"),
        Load, Start, Stop, Unload, Update, Draw};
    return anomaly::sdk::Ok();
}
