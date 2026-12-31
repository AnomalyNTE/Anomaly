#include "analyzer.hpp"
#include "anomaly/core_api.hpp"
#include "anomaly/adapter_service_registry.hpp"
#include "anomaly/embedded_artwork.hpp"
#include "anomaly/nte_profile_runtime.hpp"
#include "anomaly/nte_pak_signature_bypass.hpp"
#include "anomaly/nte_mod_compatibility.hpp"
#include "anomaly/pak_mod_runtime.hpp"
#include "anomaly/pak_mod_catalog.hpp"
#include "anomaly/pak_mod_settings.hpp"
#include "anomaly/memory_files.hpp"
#include "anomaly/repository_coordinator.hpp"
#include "anomaly/runtime_session.hpp"
#include "anomaly/sdk/version.h"
#include "anomaly/service_graph_diagnostics.hpp"
#include "anomaly/websocket_server.hpp"
#include "anomaly/web_server.hpp"
#include "platform_host.hpp"
#include "plugin_manager.hpp"

#include <abc/core_host/core_host.hpp>

#include <Windows.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cwctype>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace {

[[nodiscard]] std::vector<std::uint8_t> LoadNteEscMenuLogoBytes() {
    const auto& bytes = anomaly::artwork::kEscMenuLogo;
    return {bytes.begin(), bytes.end()};
}

struct AnomalyProcessState final {
    std::optional<bool> pak_compatibility_mode;
    std::shared_ptr<anomaly::Ue5PakBinding> pak_binding = std::make_shared<anomaly::Ue5PakBinding>();
    std::vector<HMODULE> host_payloads;
    std::vector<std::wstring> host_payload_keys;
};

struct AnomalySessionState final {
    std::shared_ptr<anomaly::NteProfileRuntime> profile_runtime;
    mutable std::mutex pak_mods_mutex;
    std::shared_ptr<anomaly::PakModRuntime> pak_mods;
    std::shared_ptr<anomaly::Ue5PakBinding> pak_binding;
    bool pak_settings_valid{};
    bool pak_compatibility_mode{};
    bool pak_startup_enabled{true};
    bool pak_process_startup{};

    [[nodiscard]] std::shared_ptr<anomaly::PakModRuntime> PakMods() const {
        std::scoped_lock lock(pak_mods_mutex);
        return pak_mods;
    }
    void PublishPakMods(std::shared_ptr<anomaly::PakModRuntime> runtime) {
        std::scoped_lock lock(pak_mods_mutex);
        pak_mods = std::move(runtime);
    }
    [[nodiscard]] std::shared_ptr<anomaly::PakModRuntime> TakePakMods() {
        std::scoped_lock lock(pak_mods_mutex);
        return std::exchange(pak_mods, {});
    }
};

HMODULE g_core_module{};
std::unique_ptr<abc::CoreHostApp> g_core_host = std::make_unique<abc::CoreHostApp>();
AnomalyProcessState g_process_state;

}  // namespace

// Lives for the whole process: the hook it installs must stay in place while the game runs.
std::unique_ptr<anomaly::NtePakSignatureBypass> pak_signature_bypass;

namespace {

std::filesystem::path ModulePath(HMODULE module) {
    if (module == nullptr) return {};
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) return {};
    path.resize(length);
    return path;
}

std::string NarrowUtf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int length = WideCharToMultiByte(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (length <= 0) return {};
    std::string utf8(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
        utf8.data(), length, nullptr, nullptr);
    return utf8;
}

std::wstring Utf8ToWidePath(std::string_view value) {
    if (value.empty()) return {};
    const int size = MultiByteToWideChar(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    const int written = MultiByteToWideChar(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()), wide.data(), size);
    if (written <= 0) return {};
    wide.resize(static_cast<std::size_t>(written));
    return wide;
}

std::filesystem::path ResolveHostPath(
    const std::filesystem::path& runtime_root, std::wstring_view raw) {
    std::wstring expanded(32768, L'\0');
    const DWORD length = ExpandEnvironmentStringsW(
        std::wstring(raw).c_str(), expanded.data(), static_cast<DWORD>(expanded.size()));
    if (length == 0 || length > expanded.size()) {
        expanded.assign(raw);
    } else {
        expanded.resize(length - 1);
    }
    if (expanded.empty()) return {};
    const std::filesystem::path candidate(expanded);
    return candidate.is_absolute() ? candidate : runtime_root / candidate;
}

std::filesystem::path ResolvePaksDirectory(HMODULE game_module) {
    const std::filesystem::path module = ModulePath(game_module);
    if (module.empty()) return {};
    const std::filesystem::path content = module.parent_path().parent_path().parent_path();
    std::error_code error;
    const std::array<std::filesystem::path, 2> candidates{
        content / L"Content" / L"Paks",
        module.parent_path().parent_path() / L"Content" / L"Paks"};
    for (const auto& candidate : candidates) {
        if (std::filesystem::is_directory(candidate, error)) return candidate;
    }
    return candidates[0];
}

std::vector<std::filesystem::path> HostPayloadCandidates(const abc::CoreHostContext& context) {
    std::vector<std::filesystem::path> candidates;
    const auto config_path = context.runtime_root / L"config" / L"hosts.json";
    std::error_code error;

    if (!std::filesystem::is_regular_file(config_path, error)) {
        const auto legacy = context.runtime_root / L"config" / L"hosts.txt";
        if (std::filesystem::is_regular_file(legacy, error)) {
            context.Log(anomaly::LogLevel::Warning, "hosts.config.legacy_ignored",
                "hosts=legacy-list-ignored path=" + legacy.string() +
                    " expected=" + config_path.string());
        }
        return candidates;
    }

    std::ifstream input(config_path, std::ios::binary);
    if (!input) {
        context.Log(anomaly::LogLevel::Warning, "hosts.config.unreadable",
            "hosts=unreadable path=" + config_path.string());
        return candidates;
    }
    std::string text(
        (std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    try {
        const auto document = nlohmann::json::parse(text);
        if (!document.is_object()) {
            context.Log(anomaly::LogLevel::Warning, "hosts.config.invalid",
                "hosts=invalid path=" + config_path.string() + " reason=root-not-object");
            return candidates;
        }
        const auto version = document.find("schemaVersion");
        if (version != document.end() &&
            (!version->is_number_integer() || version->get<int>() != 1)) {
            context.Log(anomaly::LogLevel::Warning, "hosts.config.invalid",
                "hosts=invalid path=" + config_path.string() + " reason=unsupported-schema");
            return candidates;
        }
        const auto entries = document.find("hosts");
        if (entries == document.end() || !entries->is_array()) {
            context.Log(anomaly::LogLevel::Warning, "hosts.config.invalid",
                "hosts=invalid path=" + config_path.string() + " reason=hosts-not-array");
            return candidates;
        }
        for (const auto& entry : *entries) {
            std::string value;
            bool enabled = true;
            if (entry.is_string()) {
                value = entry.get<std::string>();
            } else if (entry.is_object()) {
                const auto path = entry.find("path");
                if (path != entry.end() && path->is_string()) value = path->get<std::string>();
                const auto flag = entry.find("enabled");
                if (flag != entry.end() && flag->is_boolean()) enabled = flag->get<bool>();
            }
            if (value.empty() || !enabled) continue;
            const auto resolved = ResolveHostPath(context.runtime_root, Utf8ToWidePath(value));
            if (!resolved.empty()) candidates.push_back(resolved);
        }
    } catch (const std::exception& exception) {
        context.Log(anomaly::LogLevel::Warning, "hosts.config.invalid",
            "hosts=invalid path=" + config_path.string() + " reason=" + exception.what());
    }
    return candidates;
}

void LoadHostPayloads(const abc::CoreHostContext& context) {
    const auto candidates = HostPayloadCandidates(context);
    if (candidates.empty()) return;
    if (context.bootstrap_type != ANOMALY_BOOTSTRAP_TYPE_DWMAPI_PROXY) {
        context.Log(anomaly::LogLevel::Info, "hosts.payload.skipped",
            "hosts=skipped reason=bootstrap-type type=" +
                std::to_string(static_cast<unsigned>(context.bootstrap_type)));
        return;
    }

    auto& seen = g_process_state.host_payload_keys;
    for (const auto& candidate : candidates) {
        std::error_code error;
        if (!std::filesystem::is_regular_file(candidate, error)) {
            context.Log(anomaly::LogLevel::Warning, "hosts.payload.missing",
                "hosts=missing path=" + candidate.string());
            continue;
        }
        const auto absolute = std::filesystem::absolute(candidate, error);
        auto key = (error ? candidate : absolute).lexically_normal().wstring();
        std::transform(key.begin(), key.end(), key.begin(), [](wchar_t value) {
            return static_cast<wchar_t>(std::towlower(value));
        });
        if (std::find(seen.begin(), seen.end(), key) != seen.end()) continue;
        seen.push_back(key);

        const HMODULE module = LoadLibraryExW(
            (error ? candidate : absolute).c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (module == nullptr) {
            context.Log(anomaly::LogLevel::Warning, "hosts.payload.failed",
                "hosts=failed path=" + candidate.string() +
                    " error=" + std::to_string(GetLastError()));
            continue;
        }
        HMODULE pinned = module;
        const BOOL pin_result = GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            reinterpret_cast<LPCWSTR>(module), &pinned);
        if (pin_result == FALSE) {
            context.Log(anomaly::LogLevel::Warning, "hosts.payload.unpinned",
                "hosts=unpinned path=" + candidate.string() +
                    " error=" + std::to_string(GetLastError()));
        }
        g_process_state.host_payloads.push_back(module);
        context.Log(anomaly::LogLevel::Info, "hosts.payload.loaded",
            "hosts=loaded path=" + candidate.string() +
                " base=" + std::to_string(reinterpret_cast<std::uintptr_t>(module)) +
                " pinned=" + (pin_result != FALSE ? "true" : "false"));
    }
}

bool WriteDiagnosticsSummary(
    const abc::CoreHostContext& context,
    const AnomalySessionState& state,
    std::string_view runtime_state) noexcept {
    try {
        const std::filesystem::path state_directory = context.runtime_root / L"state";
        const std::filesystem::path destination = state_directory / L"diagnostics-summary.json";
        const std::filesystem::path temporary = state_directory /
            (L"diagnostics-summary.json.tmp-" + std::to_wstring(GetCurrentProcessId()));
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output) return false;
        const std::string repository = context.repository == nullptr
            ? context.repository_diagnostics
            : anomaly::SerializeRepositoryCoordinatorSnapshotJson(
                  context.repository->Snapshot());
        const auto pak_runtime = state.PakMods();
        const std::string pak_mods = pak_runtime == nullptr
            ? std::string{"null"} : pak_runtime->StatusJson();
        output << "{\"schemaVersion\":1,\"runtimeVersion\":\""
               << ANOMALY_SDK_VERSION_STRING << "\",\"runtimeState\":\""
               << runtime_state << "\",\"profile\":"
               << context.profile_diagnostics << ",\"pakMods\":" << pak_mods
               << ",\"repository\":" << repository
               << ",\"plugins\":"
               << context.plugin_stop_diagnostics << "}\n";
        output.flush();
        if (!output) {
            output.close();
            static_cast<void>(DeleteFileW(temporary.c_str()));
            return false;
        }
        output.close();
        if (!output || MoveFileExW(
                temporary.c_str(), destination.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == FALSE) {
            static_cast<void>(DeleteFileW(temporary.c_str()));
            return false;
        }
        return true;
    } catch (...) {
        return false;
    }
}

void WriteDiagnosticsSummaryOrLog(
    const abc::CoreHostContext& context,
    const AnomalySessionState& state,
    std::string_view runtime_state,
    anomaly::LogThreadDomain domain = anomaly::LogThreadDomain::Lifecycle) noexcept {
    if (!WriteDiagnosticsSummary(context, state, runtime_state)) {
        context.Log(anomaly::LogLevel::Warning,
            "diagnostics.summary.write_failed", "diagnostics_summary=unavailable", domain);
    }
}

std::string BuildAnomalyRuntimeStatus(
    const std::shared_ptr<abc::CoreHostContext>& context,
    const std::weak_ptr<abc::ServiceGraph>& services) {
    const auto graph = services.lock();
    std::string runtime = graph == nullptr
        ? std::string("null")
        : anomaly::SerializeServiceGraphSnapshotJson(graph->Snapshot());
    std::string plugin_diagnostics{"{\"schemaVersion\":1,\"plugins\":[]}"};
    try {
        if (const auto plugins = context->PluginHostSnapshot()) {
            plugin_diagnostics = plugins->DiagnosticsJson();
        }
    } catch (...) {
        plugin_diagnostics = "{\"schemaVersion\":1,\"plugins\":[]}";
    }
    if (runtime.empty() || runtime.back() != '}') return runtime;
    runtime.pop_back();
    const std::string repository = context->repository == nullptr
        ? context->repository_diagnostics
        : anomaly::SerializeRepositoryCoordinatorSnapshotJson(
              context->repository->Snapshot());
    runtime += ",\"repository\":" + repository +
        ",\"plugin_diagnostics\":" + plugin_diagnostics + '}';
    return runtime;
}

void RegisterBoundaryNode(
    abc::ServiceGraph& graph,
    std::string id,
    abc::ServiceAffinity affinity,
    std::vector<abc::ServiceDependency> dependencies = {}) {
    abc::ServiceDescriptor descriptor;
    descriptor.id = std::move(id);
    descriptor.lifetime = abc::ServiceLifetime::Provided;
    descriptor.affinity = affinity;
    descriptor.required_dependencies = std::move(dependencies);
    const DWORD registration = graph.Register(std::move(descriptor));
    if (registration != ERROR_SUCCESS) {
        throw std::system_error(
            static_cast<int>(registration), std::system_category(),
            "register production boundary service");
    }
}

DWORD PreparePakMods(
    const std::shared_ptr<abc::CoreHostContext>& context,
    const std::shared_ptr<AnomalySessionState>& state,
    std::stop_token stop_token) {
    if (stop_token.stop_requested()) return ERROR_CANCELLED;
    try {
        if (!state->pak_settings_valid) throw std::runtime_error("invalid pak startup settings");
        anomaly::PakModRuntimeOptions options;
        options.runtime_root = context->runtime_root;
        std::array<wchar_t, 32768> executable{};
        if (GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()))) {
            const auto installed = std::filesystem::path(executable.data()).parent_path() /
                L"Anomaly" / L"config" / L"pak-mods.json";
            options.settings_paths.push_back(installed);
        }
        options.compatibility_mode = state->pak_compatibility_mode;
        options.startup_enabled = state->pak_startup_enabled;
        options.process_startup = state->pak_process_startup;
        options.mod_directory = ResolvePaksDirectory(context->game_module) / L"~mods";
        options.game_module_file = ModulePath(context->game_module);
        options.engine_base_directory = options.game_module_file.parent_path();
        options.log = [context](anomaly::LogLevel level, std::string_view message) {
            context->Log(level, "pak.mods", std::string(message), anomaly::LogThreadDomain::Worker);
        };
        const std::weak_ptr<anomaly::NteProfileRuntime> weak_profile = state->profile_runtime;
        const auto memory_services = context->memory_services;
        const auto pinned_binding = state->pak_binding;
        const auto bind = [weak_profile, memory_services, pinned_binding](anomaly::Ue5PakBinding& binding) {
            if (pinned_binding->Complete()) {
                binding = *pinned_binding;
                return true;
            }
            const auto runtime = weak_profile.lock();
            if (runtime == nullptr) return false;
            const auto resolution = runtime->Resolution();
            if (!resolution || !resolution->FeatureAvailable(anomaly::kUe5PakFeature)) return false;
            const auto evidence = runtime->Evidence();
            if (!evidence.profile) return false;
            std::string error;
            const anomaly::LiveSymbolMemory memory(memory_services);
            if (!anomaly::BindUe5Pak(*evidence.profile, *resolution, binding, error, &memory)) return false;
            *pinned_binding = binding;
            return true;
        };
        options.resolve_pak_platform_file = [bind, memory_services]() -> std::uintptr_t {
            anomaly::Ue5PakBinding binding{};
            if (!bind(binding)) return 0;
            const anomaly::LiveSymbolMemory memory(memory_services);
            return anomaly::FindUe5PakPlatformFile(binding, memory);
        };
        const auto compatibility = std::make_shared<anomaly::Ue5ModCompatibility>();
        const auto weak_session = context->session;
        const auto native_schemas = [weak_profile, weak_session, memory_services,
            vehicle = std::make_shared<anomaly::Ue5CookedSchemas>()](std::string_view native_path)
            -> std::shared_ptr<const anomaly::Ue5CookedSchemas> {
            if (native_path != anomaly::kNteVehicleCookedNativePath) return {};
            if (!vehicle->empty()) return vehicle;
            const auto runtime = weak_profile.lock();
            const auto session = weak_session.lock();
            if (!runtime || !session) throw std::runtime_error("vehicle compatibility session unavailable");
            const auto evidence = runtime->Evidence();
            const auto resolution = runtime->Resolution();
            if (!evidence.profile || !resolution || !resolution->FeatureAvailable(anomaly::kUe5ObjectFindFeature))
                throw std::runtime_error("vehicle compatibility reflection is not ready");
            auto& dispatchers = session->Dispatchers();
            if (dispatchers.BoundThread(anomaly::ExecutionDomain::Game) == std::thread::id{})
                throw std::runtime_error("vehicle compatibility game thread is not ready");
            const anomaly::LiveSymbolMemory memory(memory_services);
            const auto find = anomaly::CreateUe5ObjectLookup(*evidence.profile, *resolution, memory);
            const auto lookup = [&](const wchar_t* path) -> std::uintptr_t {
                std::uintptr_t address{};
                const auto result = dispatchers.Invoke(anomaly::ExecutionDomain::Game,
                    [&] { if (find) address = find(path); }, std::chrono::milliseconds::max());
                if (result != ERROR_SUCCESS) throw std::runtime_error("vehicle compatibility native lookup failed");
                return address;
            };
            *vehicle = anomaly::ReadNteVehicleSchemas(*evidence.profile, *resolution, memory, lookup);
            return vehicle;
        };
        const auto path_key = [](const std::filesystem::path& path) {
            auto key = std::filesystem::absolute(path).lexically_normal().generic_wstring();
            std::transform(key.begin(), key.end(), key.begin(),
                [](wchar_t value) { return static_cast<wchar_t>(std::towlower(value)); });
            return key;
        };
        auto native_mod_root = path_key(options.mod_directory);
        if (!native_mod_root.ends_with(L'/')) native_mod_root += L'/';
        const auto compatibility_base = options.engine_base_directory;
        const auto reload_baseline = [bind, memory_services, native_mod_root,
            compatibility_base, path_key](const std::vector<std::filesystem::path>& candidates,
                const anomaly::PakModInspectionContext& inspection) {
            anomaly::Ue5PakBinding binding{};
            if (!bind(binding)) throw std::runtime_error("pak compatibility binding unavailable");
            const anomaly::LiveSymbolMemory memory(memory_services);
            const auto engine = anomaly::FindUe5PakPlatformFile(binding, memory);
            const auto mounted = anomaly::MountedUe5PakFiles(binding, engine, memory);
            if (!mounted) throw std::runtime_error("mounted game package baseline unavailable");
            std::set<std::wstring> candidate_keys;
            for (const auto& candidate : candidates) candidate_keys.insert(path_key(candidate));
            for (const auto& entry : inspection.outgoing) candidate_keys.insert(path_key(entry.file));
            auto compatibility_mod_root = path_key(inspection.mod_directory);
            if (!compatibility_mod_root.ends_with(L'/')) compatibility_mod_root += L'/';
            std::vector<std::filesystem::path> official;
            for (const auto& item : *mounted) {
                auto path = std::filesystem::path(item.filename);
                if (path.is_relative()) path = compatibility_base / path;
                path = std::filesystem::absolute(path).lexically_normal();
                const auto key = path_key(path);
                if (key.starts_with(compatibility_mod_root) || key.starts_with(native_mod_root) ||
                    candidate_keys.contains(key) || anomaly::FindMemoryFile(path)) continue;
                official.push_back(std::move(path));
            }
            return std::pair{binding, official};
        };
        options.startup_open = [weak_session] {
            const auto session = weak_session.lock();
            return session && session->Dispatchers().BoundThread(anomaly::ExecutionDomain::Game) == std::thread::id{};
        };
        options.inspect_mod = [compatibility, reload_baseline, native_schemas](
            const std::filesystem::path& candidate, const std::vector<std::filesystem::path>& sources,
            const anomaly::PakModInspectionContext& inspection, anomaly::Ue5ModCompatibilityPolicy policy) {
            const auto [binding, official] = reload_baseline(sources, inspection);
            auto codecs = anomaly::Ue5PakContainerCodecs(binding);
            codecs.native_schemas = native_schemas;
            return compatibility->Inspect(candidate, official, codecs, policy, sources);
        };
        options.remember_world_packages = [compatibility, bind](const std::filesystem::path& source) {
            anomaly::Ue5PakBinding binding{};
            if (!bind(binding)) throw std::runtime_error("pak compatibility binding unavailable");
            auto codecs = anomaly::Ue5PakContainerCodecs(binding);
            codecs.legacy_packages = anomaly::ReadModContainerPackages;
            compatibility->RememberForWorldReload(source, codecs);
        };
        options.prepare_world_reload = [compatibility, reload_baseline](
            const std::vector<std::filesystem::path>& candidates, const std::filesystem::path& mod_directory) {
            const auto [binding, official] = reload_baseline(candidates, {mod_directory, {}});
            auto codecs = anomaly::Ue5PakContainerCodecs(binding);
            codecs.legacy_packages = anomaly::ReadModContainerPackages;
            return compatibility->PackagesForWorldReload(candidates, official, codecs);
        };
        options.is_game_thread = [weak_session] {
            const auto owner = weak_session.lock();
            return owner && owner->Dispatchers().BoundThread(anomaly::ExecutionDomain::Game) == std::this_thread::get_id();
        };
        options.mount_pak = [bind](
            std::uintptr_t engine, const anomaly::Ue5PakMountRequest& request) -> anomaly::PakModMountOutcome {
            anomaly::PakModMountOutcome outcome{};
            anomaly::Ue5PakBinding binding{};
            if (!bind(binding)) {
                outcome.detail = "profile symbols are unavailable";
                return outcome;
            }
            auto result = anomaly::MountUe5Pak(binding, engine, request);
            outcome.mounted = result.mounted;
            outcome.native_fault = result.native_fault;
            if (result.mounted) {
                outcome.container = result.container;
                return outcome;
            }
            if (!result.error_message.empty()) {
                outcome.detail = NarrowUtf8(result.error_message);
            } else if (result.error_code >= 0) {
                outcome.detail = "io error " + std::to_string(result.error_code);
            }
            return outcome;
        };
        options.unmount_pak = [bind, weak_session](
            std::uintptr_t engine, const std::wstring& pak_file) {
            anomaly::Ue5PakBinding binding{};
            if (!bind(binding)) return false;
            const auto session = weak_session.lock();
            if (session == nullptr) return false;
            auto& dispatchers = session->Dispatchers();
            if (dispatchers.BoundThread(anomaly::ExecutionDomain::Game) == std::thread::id{})
                return false;
            bool unmounted{};
            const DWORD invoke_result = dispatchers.Invoke(
                anomaly::ExecutionDomain::Game,
                [binding, engine, path = pak_file, &unmounted] {
                    if (!anomaly::FlushUe5AsyncLoading(binding)) return;
                    unmounted = anomaly::UnmountUe5Pak(binding, engine, path);
                },
                std::chrono::milliseconds::max());
            return invoke_result == ERROR_SUCCESS && unmounted;
        };
        options.mounted_files = [bind, memory_services](std::uintptr_t engine)
            -> std::optional<std::vector<anomaly::Ue5MountedPakFile>> {
            anomaly::Ue5PakBinding binding{};
            if (!bind(binding)) return std::nullopt;
            return anomaly::MountedUe5PakFiles(binding, engine, anomaly::LiveSymbolMemory(memory_services));
        };
        options.release_container = [bind](std::uintptr_t container) {
            anomaly::Ue5PakBinding binding{};
            if (bind(binding)) anomaly::ReleaseUe5PakContainer(binding, container);
        };
        options.remove_cache_verify = [] { anomaly::DetachUe5PakBlockCacheVerifySink(); };
        options.prime_pak = [bind](std::uintptr_t engine, std::uintptr_t container) -> anomaly::PakModPrimeOutcome {
            anomaly::PakModPrimeOutcome outcome{};
            anomaly::Ue5PakBinding binding{};
            if (!bind(binding)) {
                outcome.stage = "no-binding";
                outcome.detail = "profile symbols are unavailable";
                return outcome;
            }
            const auto report = anomaly::PrimeUe5PakContainer(binding, engine, container);
            outcome.primed = report.primed;
            outcome.stage = report.stage;
            outcome.detail = report.detail;
            return outcome;
        };
        options.clear_signature_requirement = [bind, memory_services, context](std::uintptr_t engine) {
            anomaly::Ue5PakBinding binding{};
            if (!bind(binding)) return false;
            anomaly::LiveSymbolMemory memory(memory_services);
            const bool flag = anomaly::ClearUe5PakSignatureRequirement(binding, engine, memory);
            std::uint8_t gate_byte{};
            const auto gate = anomaly::DisableUe5PakSignatureGate(binding, &gate_byte);
            const bool gate_ok = gate == anomaly::Ue5PakGateStatus::Patched ||
                gate == anomaly::Ue5PakGateStatus::AlreadyPatched;
            const bool verify = anomaly::InstallUe5PakSignatureVerificationBypass(binding.signature_verify);
            context->Log(flag ? anomaly::LogLevel::Info : anomaly::LogLevel::Warning,
                "pak.mods.signature_flag", flag ? "pak_mods.signature_flag=cleared"
                                                : "pak_mods.signature_flag=unavailable",
                anomaly::LogThreadDomain::Worker);
            context->Log(gate_ok ? anomaly::LogLevel::Info : anomaly::LogLevel::Warning,
                "pak.mods.signature_gate",
                std::string("pak_mods.signature_gate=") + (gate_ok ? "patched" : "unavailable") +
                    " state=" + std::to_string(static_cast<int>(gate)) +
                    " address=0x" + [&binding] {
                        char text[24]{};
                        std::snprintf(text, sizeof(text), "%llX",
                            static_cast<unsigned long long>(binding.signature_gate));
                        return std::string(text);
                    }() +
                    " byte=0x" + [&gate_byte] {
                        char text[8]{};
                        std::snprintf(text, sizeof(text), "%02X", gate_byte);
                        return std::string(text);
                    }(),
                anomaly::LogThreadDomain::Worker);
            context->Log(verify ? anomaly::LogLevel::Info : anomaly::LogLevel::Warning,
                "pak.mods.signature_verify", verify ? "pak_mods.signature_verify=bypassed"
                                                    : "pak_mods.signature_verify=unavailable",
                anomaly::LogThreadDomain::Worker);
            return flag && gate_ok && verify;
        };
        options.apply_cache_verify = [bind](
            anomaly::Ue5PakCacheVerifySink sink, void* ctx, std::uintptr_t& target) {
            anomaly::Ue5PakBinding binding{};
            if (!bind(binding)) return anomaly::Ue5PakCacheVerifyStatus::Unavailable;
            return anomaly::InstallUe5PakBlockCacheVerifyDetour(
                binding.cache_verify_layout, binding.cache_verify, binding.cache_verify_complete,
                sink, ctx, &target);
        };
        auto runtime = std::make_shared<anomaly::PakModRuntime>(std::move(options));
        if (!runtime->Start()) {
            context->Log(anomaly::LogLevel::Warning, "pak.mods.start_failed",
                "pak_mods=watcher_failed", anomaly::LogThreadDomain::Worker);
            return ERROR_SUCCESS;
        }
        if (!anomaly::ProcessAdapterServices().Publish(ANOMALY_MODS_SERVICE_V1_ID, 1,
                runtime->Service(), {}, std::static_pointer_cast<const void>(runtime))) {
            runtime->Stop();
            return ERROR_GEN_FAILURE;
        }
        state->PublishPakMods(std::move(runtime));
        context->Log(anomaly::LogLevel::Info, "pak.mods.ready", "pak_mods=ready",
            anomaly::LogThreadDomain::Worker);
        return ERROR_SUCCESS;
    } catch (...) {
        context->Log(anomaly::LogLevel::Warning, "pak.mods.start_failed",
            "pak_mods=start_failed", anomaly::LogThreadDomain::Worker);
        return ERROR_SUCCESS;
    }
}

void StopPakMods(const std::shared_ptr<AnomalySessionState>& state) noexcept {
    auto runtime = state->TakePakMods();
    if (runtime) {
        static_cast<void>(anomaly::ProcessAdapterServices().Revoke(
            ANOMALY_MODS_SERVICE_V1_ID, runtime->Service()));
    }
    if (runtime == nullptr) return;
    runtime->Stop();
    anomaly::RemoveUe5PakSignatureVerificationBypass();
}

abc::CoreHostSpec BuildAnomalyCoreHostSpec(const std::shared_ptr<AnomalySessionState>& state) {
    abc::CoreHostSpec spec;
    spec.service_names.config = "anomaly.config";
    spec.service_names.websocket = ANOMALY_WEBSOCKET_SERVICE_V1_ID;
    spec.service_names.web = anomaly::kWebServerServiceId;
    spec.service_names.repository = "anomaly.repository.coordinator";
    spec.service_names.plugins = "anomaly.plugin.host";
    spec.service_names.pipe = "anomaly.internal.pipe";

    spec.paths.default_runtime_subdir = L"Anomaly";
    spec.paths.ini_relative_path = L"anomaly.ini";
    spec.paths.crash_dumps_relative_path = L"crashes";
    spec.paths.runtime_log_name = L"anomaly-runtime.log";
    spec.paths.runtime_jsonl_name = L"anomaly-runtime.jsonl";
    spec.paths.platform_log_name = L"anomaly-platform.log";

    spec.separate_logger_service = false;
    spec.prefer_settings_language = false;
    spec.enable_telemetry = true;
    spec.enable_plugin_cache_sweeper = true;
    spec.enable_runtime_health_worker = true;
    spec.web_dependencies = {};
    spec.plugin_dependencies = {
        {"anomaly.config", 1},
        {ANOMALY_WEBSOCKET_SERVICE_V1_ID, 1},
        {"anomaly.internal.nte-profile", 1},
        {std::string(anomaly::kPakModRuntimeServiceId), 1},
        {"anomaly.repository.coordinator", 1},
    };
    spec.pipe_dependencies = {
        {"anomaly.config", 1},
        {"anomaly.internal.module-memory", 1},
        {"anomaly.internal.pattern", 1},
        {"anomaly.internal.nte-profile", 1},
    };

    spec.before_session_start = [state](
        const abc::CoreStartRequest& request,
        const std::filesystem::path& runtime_root,
        const std::shared_ptr<anomaly::HookManager>& hooks) -> DWORD {
        if (!anomaly::ConfigureMemoryFileHooks(hooks) ||
            !anomaly::ConfigureUe5PakHooks(hooks)) {
            return ERROR_INVALID_STATE;
        }
        state->pak_binding = g_process_state.pak_binding;
        state->pak_process_startup =
            request.bootstrap_type == ANOMALY_BOOTSTRAP_TYPE_DWMAPI_PROXY &&
            !g_process_state.pak_compatibility_mode.has_value();
        try {
            std::array<wchar_t, 32768> executable{};
            if (!GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()))) {
                throw std::runtime_error("cannot resolve game settings directory");
            }
            const auto settings = anomaly::ReadGamePakModSettings(
                runtime_root, std::filesystem::path(executable.data()).parent_path());
            state->pak_compatibility_mode = anomaly::PakModCompatibilityMode(settings);
            state->pak_startup_enabled = settings.value("enabled", true);
            if (g_process_state.pak_compatibility_mode &&
                *g_process_state.pak_compatibility_mode != state->pak_compatibility_mode) {
                throw std::runtime_error("pak loading mode requires a new game process");
            }
            g_process_state.pak_compatibility_mode = state->pak_compatibility_mode;
            if (state->pak_compatibility_mode && state->pak_startup_enabled) {
                anomaly::DisableRestrictedPakMods(
                    ResolvePaksDirectory(request.game_module != nullptr
                        ? request.game_module : GetModuleHandleW(nullptr)) / L"~mods");
            }
            state->pak_settings_valid = true;
            if (state->pak_compatibility_mode && state->pak_startup_enabled &&
                !pak_signature_bypass) {
                pak_signature_bypass = std::make_unique<anomaly::NtePakSignatureBypass>(hooks);
                pak_signature_bypass->Start(runtime_root, request.game_module, request.log_directory);
            }
        } catch (...) {
            // Keep diagnostics available while the optional pak service degrades.
        }
        return ERROR_SUCCESS;
    };

    spec.after_directories_ready = [](abc::CoreHostContext& context) {
        LoadHostPayloads(context);
    };

    spec.on_runtime_started = [](abc::CoreHostContext& context) {
        context.Log(anomaly::LogLevel::Info, "runtime.start",
            "runtime=start version=" ANOMALY_SDK_VERSION_STRING +
                std::string(" core_image=") +
                std::to_string(reinterpret_cast<std::uintptr_t>(g_core_module)) +
                " bootstrap_type=" + std::to_string(static_cast<unsigned>(context.bootstrap_type)));
    };

    spec.write_diagnostics_summary = [state](abc::CoreHostContext& context, std::string_view runtime_state) {
        WriteDiagnosticsSummaryOrLog(context, *state, runtime_state);
    };

    spec.build_runtime_status = BuildAnomalyRuntimeStatus;

    spec.register_services = [state](
        abc::ServiceGraph& graph, std::shared_ptr<abc::CoreHostContext> context) {
        RegisterBoundaryNode(graph, "anomaly.runtime.info", abc::ServiceAffinity::Any);
        RegisterBoundaryNode(graph, "anomaly.internal.module-memory", abc::ServiceAffinity::Any);
        RegisterBoundaryNode(graph, "anomaly.internal.pattern", abc::ServiceAffinity::Any,
            {{"anomaly.internal.module-memory", 1}});
        RegisterBoundaryNode(graph, "anomaly.dispatchers.lifecycle", abc::ServiceAffinity::Lifecycle);
        RegisterBoundaryNode(graph, "anomaly.dispatchers.worker", abc::ServiceAffinity::Worker);
        RegisterBoundaryNode(graph, "anomaly.dispatchers.game", abc::ServiceAffinity::Game);
        RegisterBoundaryNode(graph, "anomaly.dispatchers.render", abc::ServiceAffinity::Render);
        RegisterBoundaryNode(graph, "anomaly.platform.host", abc::ServiceAffinity::Render,
            {{"anomaly.plugin.host", 1}});
        RegisterBoundaryNode(graph, "anomaly.platform.input", abc::ServiceAffinity::Render,
            {{"anomaly.platform.host", 1}});
        RegisterBoundaryNode(graph, "anomaly.platform.ui", abc::ServiceAffinity::Render,
            {{"anomaly.platform.host", 1}});

        DWORD result = graph.Register({
            .id = "anomaly.internal.nte-profile",
            .version = 1,
            .startup = anomaly::ServiceStartup::Blocking,
            .affinity = anomaly::ServiceAffinity::Worker,
            .required_dependencies = {
                {"anomaly.config", 1},
                {"anomaly.internal.module-memory", 1},
                {"anomaly.internal.pattern", 1},
                {"anomaly.repository.coordinator", 1},
            },
            .start = [context, state](std::stop_token stop_token) -> DWORD {
                if (stop_token.stop_requested()) return ERROR_CANCELLED;
                anomaly::NteProfileRuntimeOptions options;
                options.runtime_root = context->runtime_root;
                options.profile_directory = context->config.profile_directory;
                options.local_profile_directory = context->config.local_profile_directory;
                options.managed_profile_directory = context->config.managed_profile_directory;
                options.game_id = context->config.game_id;
                options.game_module = context->game_module;
                options.memory_services = context->memory_services;
                options.hooks = context->hooks;
                options.section_readiness_timeout = std::chrono::seconds(20);
                options.snapshot_sampling.player_tick_interval = static_cast<std::uint32_t>((std::min)(
                    context->config.player_snapshot_tick_interval,
                    static_cast<std::size_t>((std::numeric_limits<std::uint32_t>::max)())));
                options.snapshot_sampling.entity_tick_interval = static_cast<std::uint32_t>((std::min)(
                    context->config.entity_snapshot_tick_interval,
                    static_cast<std::size_t>((std::numeric_limits<std::uint32_t>::max)())));
                options.snapshot_sampling.actor_tick_interval = static_cast<std::uint32_t>((std::min)(
                    context->config.actor_snapshot_tick_interval,
                    static_cast<std::size_t>((std::numeric_limits<std::uint32_t>::max)())));
                auto runtime = std::make_shared<anomaly::NteProfileRuntime>(std::move(options));
                if (!runtime->Start(stop_token)) {
                    return stop_token.stop_requested() ? ERROR_CANCELLED : ERROR_GEN_FAILURE;
                }
                if (stop_token.stop_requested()) {
                    runtime->Stop();
                    return ERROR_CANCELLED;
                }
                context->profile_diagnostics = runtime->DiagnosticsJson();
                WriteDiagnosticsSummaryOrLog(*context, *state, "running", anomaly::LogThreadDomain::Worker);
                context->Log(anomaly::LogLevel::Info, "profile.ready",
                    "profile=" + context->profile_diagnostics, anomaly::LogThreadDomain::Worker);
                state->profile_runtime = std::move(runtime);
                return ERROR_SUCCESS;
            },
            .stop = [context, state]() {
                if (state->profile_runtime != nullptr) {
                    const auto runtime = state->profile_runtime;
                    const bool stopped = runtime->Stop(std::chrono::seconds(5));
                    context->profile_diagnostics = runtime->DiagnosticsJson();
                    if (!stopped) {
                        context->Log(anomaly::LogLevel::Warning, "profile.stop_deferred",
                            "profile=game_tick_generation_quarantined");
                    }
                }
                state->profile_runtime.reset();
            },
        });
        if (result != ERROR_SUCCESS) {
            throw std::system_error(static_cast<int>(result), std::system_category(),
                "register NTE profile service");
        }

        result = graph.Register({
            .id = std::string(anomaly::kPakModRuntimeServiceId),
            .version = 1,
            .startup = anomaly::ServiceStartup::Blocking,
            .affinity = anomaly::ServiceAffinity::Worker,
            .required_dependencies = {
                {"anomaly.config", 1},
                {"anomaly.internal.nte-profile", 1},
            },
            .start = [context, state](std::stop_token stop_token) -> DWORD {
                return PreparePakMods(context, state, stop_token);
            },
            .stop = [state]() {
                StopPakMods(state);
            },
        });
        if (result != ERROR_SUCCESS) {
            throw std::system_error(static_cast<int>(result), std::system_category(),
                "register pak mod service");
        }
    };

    spec.create_plugin_manager = [](
        abc::CoreHostContext& context,
        const std::filesystem::path& plugin_directory,
        abc::PluginCallbackBudgets budgets,
        abc::HotkeyDispatcher lifecycle_dispatcher,
        abc::UiResourceWorkerDispatcher worker_dispatcher,
        abc::IpcPost ipc_post,
        abc::PluginHostOptions) -> std::shared_ptr<abc::PluginManager> {
        return std::make_shared<ue5mem::PluginManager>(
            context.runtime_root, plugin_directory, context.memory_services, budgets,
            context.logger, std::move(lifecycle_dispatcher), std::move(worker_dispatcher),
            std::move(ipc_post), std::unique_ptr<anomaly::HookBackend>{}, context.hooks);
    };

    spec.on_plugins_loaded = [](abc::PluginManager& plugins, abc::CoreHostContext& context) {
        auto& product = static_cast<ue5mem::PluginManager&>(plugins);
        context.Log(anomaly::LogLevel::Info, "plugin.game-cleanup.ready",
            "Game cleanup dispatcher configured with yielding maintenance gate");
        const auto esc_menu_logo = LoadNteEscMenuLogoBytes();
        if (!product.InstallDefaultNteEscMenuButton(esc_menu_logo)) {
            context.Log(anomaly::LogLevel::Warning, "plugin.host.esc_menu_button_skipped",
                "plugin_host=esc_menu_button_skipped reason=logo-unavailable");
        }
    };

    spec.is_platform_quarantined = [](const abc::PluginManager* owner) {
        return ue5mem::PlatformHostQuarantined(
            static_cast<const ue5mem::PluginManager*>(owner));
    };

    spec.configure_analyzer = [state](abc::AnalyzerOptions& options, abc::CoreHostContext&) {
        options.profile_status = [state] {
            return state->profile_runtime == nullptr
                ? std::string("{\"ok\":true,\"state\":\"no-profile\",\"symbols\":[],\"features\":[]}")
                : state->profile_runtime->DiagnosticsJson();
        };
        options.snapshot_key = "unreal";
        options.help_commands = {
            "ping", "status", "modules", "sections <module|.>", "regions <module|.>",
            "scan <module|.> <section> <pattern>", "xrefs <module|.> <target>", "ue",
            "ue actors <filter|*> [limit] [cursor]", "ue objects <filter|*> [limit] [cursor]",
            "ue functions <filter|*> [limit] [cursor]", "ue fname <id>", "ue ftext <address>",
            "ue combat", "ue buffs",
            "pak [status|reload|mount <path> [order]|release <id>|unmountall]",
            "read <address> <size<=1048576>", "write <address> <hex bytes>",
            "patch <address> <hex bytes>", "protect <address> <size> <r|rw|x|rx|rwx>",
            "alloc <size> [protection]", "free <address>", "chain <base> [offset ...]",
            "rip <instruction> <disp_offset> <instruction_size>",
            "ptr <address>", "f32 <address> [count]", "f64 <address> [count]", "snapshot [filename]"
        };
        options.commands.push_back({"ue",
            [weak = std::weak_ptr<anomaly::NteProfileRuntime>(state->profile_runtime)](
                const abc::Analyzer& analyzer, std::string_view arguments) {
                if (arguments.empty()) return analyzer.ProfileSnapshot();
                const auto runtime = weak.lock();
                if (runtime == nullptr) {
                    return std::string{"{\"ok\":false,\"error\":\"UE reflection queries are unavailable\"}"};
                }
                try { return runtime->ExecuteReflectionQuery(arguments); }
                catch (...) { return std::string{"{\"ok\":false,\"error\":\"UE reflection query failed\"}"}; }
            }});
        options.commands.push_back({"pak",
            [state](const abc::Analyzer&, std::string_view arguments) {
                const auto runtime = state->PakMods();
                if (runtime == nullptr) {
                    return std::string{"{\"ok\":false,\"error\":\"pak mod runtime is unavailable\"}"};
                }
                try { return runtime->Execute(arguments); }
                catch (...) { return std::string{"{\"ok\":false,\"error\":\"pak mod command failed\"}"}; }
            }});
    };

    spec.run_platform = [state](
        abc::CoreHostContext& context,
        abc::PlatformDiagnostics base_diagnostics,
        std::shared_ptr<abc::PluginManager> base_plugins,
        std::stop_token stop_token) -> DWORD {
        auto plugins = std::static_pointer_cast<ue5mem::PluginManager>(std::move(base_plugins));
        ue5mem::PlatformDiagnostics diagnostics;
        static_cast<abc::PlatformDiagnostics&>(diagnostics) = std::move(base_diagnostics);
        diagnostics.profile_json = [weak = std::weak_ptr<anomaly::NteProfileRuntime>(state->profile_runtime)] {
            const auto runtime = weak.lock();
            return runtime ? runtime->DiagnosticsJson() : std::string{"{\"state\":\"unavailable\"}"};
        };
        struct CachedNteCompatibility {
            std::mutex mutex;
            bool valid{};
            std::uint64_t revision{};
            anomaly::NteCompatibilitySnapshot snapshot;
        };
        auto compat_cache = std::make_shared<CachedNteCompatibility>();
        diagnostics.nte_compatibility =
            [profile = std::weak_ptr<anomaly::NteProfileRuntime>(state->profile_runtime),
             cache = std::move(compat_cache)] {
                const auto runtime = profile.lock();
                if (runtime == nullptr) return anomaly::BuildNteCompatibilitySnapshot({}, {}, {});
                const std::uint64_t revision = runtime->CompatibilityRevision();
                {
                    std::scoped_lock lock(cache->mutex);
                    if (cache->valid && cache->revision == revision) return cache->snapshot;
                }
                const auto current = runtime->Evidence();
                auto built = anomaly::BuildNteCompatibilitySnapshot(
                    current.fingerprint, current.profile, current.resolution);
                {
                    std::scoped_lock lock(cache->mutex);
                    cache->revision = revision;
                    cache->snapshot = built;
                    cache->valid = true;
                }
                return built;
            };
        diagnostics.retry_profile_hooks =
            [weak = std::weak_ptr<anomaly::NteProfileRuntime>(state->profile_runtime)] {
                const auto runtime = weak.lock();
                return runtime == nullptr || runtime->RetryPendingHooks();
            };
        const auto adapter = state->profile_runtime == nullptr
            ? nullptr : state->profile_runtime->Adapter();
        if (context.config.platform_embedded) {
            ue5mem::RunEmbeddedPlatform(
                context.runtime_root, context.config, stop_token, context.memory_services,
                adapter, std::move(diagnostics), plugins, context.hooks);
        } else {
            ue5mem::RunPlatform(
                context.runtime_root, context.config, stop_token, context.memory_services,
                adapter, std::move(diagnostics), plugins);
        }
        return ue5mem::PlatformHostQuarantined(plugins.get()) ? ERROR_TIMEOUT : ERROR_SUCCESS;
    };

    return spec;
}

}  // namespace

extern "C" __declspec(dllexport) DWORD WINAPI AnomalyStart(
    const AnomalyStartInfo* start_info) {
    if (start_info == nullptr) return ERROR_INVALID_PARAMETER;
    if (g_core_host == nullptr) return ERROR_INVALID_STATE;

    abc::CoreStartRequest request;
    request.bootstrap_abi_version = start_info->bootstrap_abi_version;
    request.bootstrap_type = start_info->bootstrap_type;
    request.flags = start_info->flags;
    request.core_module = g_core_module;
    request.bootstrap_module = start_info->bootstrap_module;
    request.game_module = start_info->game_module;
    request.runtime_root = start_info->runtime_root;
    request.log_directory = start_info->log_directory;
    request.external_stop_event = start_info->external_stop_event;

    const DWORD validation = abc::ValidateCoreStartRequest(
        request, ANOMALY_START_INFO_V1_SIZE, start_info->struct_size,
        ANOMALY_BOOTSTRAP_ABI_VERSION, ANOMALY_BOOTSTRAP_TYPE_EXTERNAL, 0);
    if (validation != ERROR_SUCCESS) return validation;

    auto state = std::make_shared<AnomalySessionState>();
    return g_core_host->Start(request, BuildAnomalyCoreHostSpec(std::move(state)));
}

extern "C" __declspec(dllexport) DWORD WINAPI AnomalyRequestStop() {
    if (g_core_host == nullptr) return ERROR_INVALID_STATE;
    return g_core_host->RequestStop();
}

extern "C" __declspec(dllexport) DWORD WINAPI AnomalyGetState(
    AnomalyRuntimeStateInfo* state_info) {
    if (state_info == nullptr) return ERROR_INVALID_PARAMETER;
    if (state_info->struct_size < ANOMALY_RUNTIME_STATE_INFO_V1_SIZE) {
        return ERROR_INSUFFICIENT_BUFFER;
    }
    if (state_info->state_info_version != ANOMALY_RUNTIME_STATE_INFO_VERSION) {
        return ERROR_REVISION_MISMATCH;
    }
    if (g_core_host == nullptr) return ERROR_INVALID_STATE;
    const auto snapshot = g_core_host->Snapshot();
    state_info->state = snapshot.state;
    state_info->last_error = snapshot.last_error;
    state_info->session_generation = snapshot.generation;
    return ERROR_SUCCESS;
}

extern "C" __declspec(dllexport) DWORD WINAPI AnomalyWaitForStop(DWORD timeout_ms) {
    if (g_core_host == nullptr) return ERROR_INVALID_STATE;
    return g_core_host->WaitForStop(timeout_ms);
}

BOOL WINAPI DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_core_module = module;
        DisableThreadLibraryCalls(module);
    } else if (reason == DLL_PROCESS_DETACH) {
        g_core_module = nullptr;
        static_cast<void>(g_core_host.release());
    }
    return TRUE;
}
