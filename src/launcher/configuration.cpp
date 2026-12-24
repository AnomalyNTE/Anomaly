#include "anomaly/launcher/configuration.hpp"

#include <nlohmann/json.hpp>
#include <TlHelp32.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cwctype>
#include <fstream>
#include <memory>
#include <optional>
#include <string_view>
#include <system_error>
#include <utility>

namespace anomaly::launcher {

bool IsCustomLauncherBackground(PlatformUiPalette palette,
    std::string_view background_path, bool enabled) {
    if (!enabled || background_path.empty()) return false;
    auto normalized = std::filesystem::path(std::u8string(background_path.begin(), background_path.end()))
        .lexically_normal().generic_u8string();
    for (auto& c : normalized) if (c >= u8'A' && c <= u8'Z') c = static_cast<char8_t>(c - u8'A' + u8'a');
    return palette != PlatformUiPalette::Naiwa || normalized != u8"assets/images/naiwa-background.png";
}
namespace {

constexpr std::uint64_t kMaximumConfigurationBytes = 64U * 1024U;
constexpr std::wstring_view kGameExecutableName = L"HTGame.exe";
constexpr std::wstring_view kMainlandLauncherExecutableName = L"NTELauncher.exe";
constexpr std::wstring_view kGlobalLauncherExecutableName = L"NTEGlobalLauncher.exe";
constexpr std::wstring_view kLauncherUpdateConfigFile = L"Config\\Config.ini";
constexpr std::wstring_view kLauncherUpdateSection = L"UPDATE_CONFIG";

// "#rrggbb" is how the theme files spell a colour, so the launcher stores its own colours the same
// way: a value copied from the settings file drops straight into a theme layout.
std::string HexColorText(const anomaly::PlatformUiColor color) {
    const auto channel = [](const float value) {
        return static_cast<unsigned>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
    };
    char text[8]{};
    std::snprintf(text, sizeof(text), "#%02x%02x%02x",
        channel(color.red), channel(color.green), channel(color.blue));
    return text;
}

anomaly::PlatformUiColor ReadHexColor(const nlohmann::json& object, const char* key,
    const anomaly::PlatformUiColor fallback) {
    if (!object.contains(key) || !object.at(key).is_string()) return fallback;
    std::string value = object.at(key).get<std::string>();
    if (value.size() == 7 && value.front() == '#') value.erase(value.begin());
    if (value.size() != 6) return fallback;
    unsigned red{}, green{}, blue{};
    if (std::sscanf(value.c_str(), "%2x%2x%2x", &red, &green, &blue) != 3) return fallback;
    return {red / 255.0f, green / 255.0f, blue / 255.0f, 1.0f};
}

std::wstring_view LauncherExecutableName(const NteClient client) noexcept {
    return client == NteClient::Global
        ? kGlobalLauncherExecutableName : kMainlandLauncherExecutableName;
}

class RegistryKey final {
public:
    RegistryKey() = default;
    ~RegistryKey() {
        if (value_ != nullptr) RegCloseKey(value_);
    }

    RegistryKey(const RegistryKey&) = delete;
    RegistryKey& operator=(const RegistryKey&) = delete;

    [[nodiscard]] HKEY* Put() noexcept { return &value_; }
    [[nodiscard]] HKEY Get() const noexcept { return value_; }
    [[nodiscard]] explicit operator bool() const noexcept { return value_ != nullptr; }

private:
    HKEY value_{};
};

struct SystemLocations final {
    std::vector<std::filesystem::path> roots;
    std::vector<std::filesystem::path> launcher_executables;
};

std::wstring Fold(std::wstring value) {
    std::ranges::transform(value, value.begin(), [](const wchar_t character) {
        return static_cast<wchar_t>(std::towlower(character));
    });
    return value;
}

bool NameEquals(const std::filesystem::path& path, const std::wstring_view expected) {
    return Fold(path.filename().wstring()) == Fold(std::wstring(expected));
}

bool MatchesLauncherName(const std::filesystem::path& path, const NteClient client) {
    const auto name = Fold(path.filename().wstring());
    const bool mainland = name == L"ntelauncher.exe";
    return client == NteClient::MainlandChina ? mainland :
        !mainland && name.starts_with(L"nte") && name.ends_with(L"launcher.exe");
}

bool IsRegularFile(const std::filesystem::path& path) noexcept {
    if (path.empty()) return false;
    std::error_code error;
    const bool regular = std::filesystem::is_regular_file(path, error);
    return regular && !error;
}

std::string WideUtf8(const std::wstring_view value) {
    if (value.empty()) return {};
    const int size = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
        nullptr, 0, nullptr, nullptr);
    if (size <= 0) throw std::system_error(GetLastError(), std::system_category());
    std::string result(static_cast<std::size_t>(size), '\0');
    if (WideCharToMultiByte(
            CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
            result.data(), size, nullptr, nullptr) != size) {
        throw std::system_error(GetLastError(), std::system_category());
    }
    return result;
}

std::wstring Utf8Wide(const std::string_view value) {
    if (value.empty()) return {};
    const int size = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
        nullptr, 0);
    if (size <= 0) throw std::system_error(GetLastError(), std::system_category());
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    if (MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
            result.data(), size) != size) {
        throw std::system_error(GetLastError(), std::system_category());
    }
    return result;
}

std::string ReadText(const std::filesystem::path& path, DWORD& win32_error) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) {
        win32_error = GetLastError();
        if (win32_error == ERROR_SUCCESS) win32_error = ERROR_OPEN_FAILED;
        return {};
    }
    const auto end = input.tellg();
    if (end < 0 || static_cast<std::uint64_t>(end) > kMaximumConfigurationBytes) {
        win32_error = ERROR_FILE_TOO_LARGE;
        return {};
    }
    std::string result(static_cast<std::size_t>(end), '\0');
    input.seekg(0, std::ios::beg);
    input.read(result.data(), static_cast<std::streamsize>(result.size()));
    if (!input && !input.eof()) {
        win32_error = ERROR_READ_FAULT;
        return {};
    }
    win32_error = ERROR_SUCCESS;
    return result;
}

std::optional<std::wstring> ReadRegistryString(
    const HKEY key, const wchar_t* value_name) {
    DWORD size{};
    if (RegGetValueW(
            key, nullptr, value_name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ,
            nullptr, nullptr, &size) != ERROR_SUCCESS || size < sizeof(wchar_t)) {
        return std::nullopt;
    }
    std::wstring value(size / sizeof(wchar_t), L'\0');
    DWORD type{};
    if (RegGetValueW(
            key, nullptr, value_name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ,
            &type, value.data(), &size) != ERROR_SUCCESS) {
        return std::nullopt;
    }
    value.resize(size / sizeof(wchar_t));
    while (!value.empty() && value.back() == L'\0') value.pop_back();
    if (type == REG_EXPAND_SZ && !value.empty()) {
        const DWORD expanded_size = ExpandEnvironmentStringsW(value.c_str(), nullptr, 0);
        if (expanded_size != 0) {
            std::wstring expanded(expanded_size, L'\0');
            if (ExpandEnvironmentStringsW(
                    value.c_str(), expanded.data(), expanded_size) == expanded_size) {
                while (!expanded.empty() && expanded.back() == L'\0') expanded.pop_back();
                value = std::move(expanded);
            }
        }
    }
    return value.empty() ? std::nullopt : std::optional<std::wstring>(std::move(value));
}

std::filesystem::path ExecutableFromCommand(std::wstring value) {
    if (value.empty()) return {};
    if (value.front() == L'"') {
        const std::size_t closing = value.find(L'"', 1);
        return closing == std::wstring::npos
            ? std::filesystem::path{} : std::filesystem::path(value.substr(1, closing - 1));
    }
    const std::size_t comma = value.find(L',');
    if (comma != std::wstring::npos) value.resize(comma);
    const std::size_t executable = Fold(value).find(L".exe");
    if (executable != std::wstring::npos) value.resize(executable + 4);
    return std::filesystem::path(value);
}

bool LooksLikeNte(const std::wstring_view value) {
    const std::wstring folded = Fold(std::wstring(value));
    if (folded.find(L"neverness") != std::wstring::npos ||
        folded == L"\u7570\u74b0" || folded == L"\u5f02\u73af") {
        return true;
    }
    const auto ascii_alnum = [](const wchar_t c) noexcept {
        return (c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9');
    };
    for (std::size_t pos = folded.find(L"nte"); pos != std::wstring::npos;
         pos = folded.find(L"nte", pos + 3)) {
        if (pos > 0 && ascii_alnum(folded[pos - 1])) continue;
        if (folded.find(L"launcher", pos + 3) != std::wstring::npos) return true;
    }
    return false;
}

void CollectAppPath(
    SystemLocations& result, const HKEY hive, const REGSAM registry_view,
    const NteClient client) {
    RegistryKey paths;
    if (RegOpenKeyExW(
            hive, L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths", 0,
            KEY_READ | registry_view, paths.Put()) != ERROR_SUCCESS) {
        return;
    }
    std::array<wchar_t, 512> name{};
    for (DWORD index = 0;; ++index) {
        DWORD length = static_cast<DWORD>(name.size());
        const LSTATUS enumerated = RegEnumKeyExW(
            paths.Get(), index, name.data(), &length, nullptr, nullptr, nullptr, nullptr);
        if (enumerated == ERROR_NO_MORE_ITEMS) break;
        if (enumerated != ERROR_SUCCESS) continue;
        const std::wstring subkey(name.data(), length);
        if (!MatchesLauncherName(subkey, client)) continue;
        RegistryKey key;
        if (RegOpenKeyExW(paths.Get(), subkey.c_str(), 0,
                KEY_READ | registry_view, key.Put()) != ERROR_SUCCESS) continue;
        if (const auto executable = ReadRegistryString(key.Get(), nullptr)) {
            result.launcher_executables.emplace_back(*executable);
        }
        if (const auto path = ReadRegistryString(key.Get(), L"Path")) {
            result.roots.emplace_back(*path);
        }
    }
}

void CollectUninstallLocations(
    SystemLocations& result, const HKEY hive, const REGSAM registry_view,
    const NteClient client) {
    RegistryKey uninstall;
    if (RegOpenKeyExW(
            hive, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0,
            KEY_READ | registry_view, uninstall.Put()) != ERROR_SUCCESS) {
        return;
    }
    std::array<wchar_t, 512> name{};
    for (DWORD index = 0;; ++index) {
        DWORD length = static_cast<DWORD>(name.size());
        const LSTATUS enumerated = RegEnumKeyExW(
            uninstall.Get(), index, name.data(), &length, nullptr, nullptr, nullptr, nullptr);
        if (enumerated == ERROR_NO_MORE_ITEMS) break;
        if (enumerated != ERROR_SUCCESS) continue;
        RegistryKey entry;
        if (RegOpenKeyExW(
                uninstall.Get(), std::wstring(name.data(), length).c_str(), 0,
                KEY_READ | registry_view, entry.Put()) != ERROR_SUCCESS) {
            continue;
        }
        const auto display_name = ReadRegistryString(entry.Get(), L"DisplayName");
        const auto display_icon = ReadRegistryString(entry.Get(), L"DisplayIcon");
        if ((!display_name || !LooksLikeNte(*display_name)) &&
            (!display_icon || !LooksLikeNte(*display_icon))) {
            continue;
        }
        const bool steam_install = std::wstring_view(name.data(), length).starts_with(L"Steam App ");
        if (steam_install && client != NteClient::Global) continue;
        if (display_icon && MatchesLauncherName(ExecutableFromCommand(*display_icon),
                client == NteClient::Global ? NteClient::MainlandChina : NteClient::Global)) continue;
        if (const auto location = ReadRegistryString(entry.Get(), L"InstallLocation")) {
            result.roots.emplace_back(*location);
            // Some Steam uninstall entries have a garbled installation basename.
            // The registered title is another candidate, validated by HTGame.exe below.
            if (steam_install && display_name &&
                std::filesystem::path(*display_name).filename() == std::filesystem::path(*display_name)) {
                result.roots.push_back(std::filesystem::path(*location).parent_path() / *display_name);
            }
        }
        if (display_icon) {
            const auto executable = ExecutableFromCommand(*display_icon);
            if (MatchesLauncherName(executable, client)) {
                result.launcher_executables.push_back(executable);
            } else if (!executable.empty()) {
                result.roots.push_back(executable.parent_path());
            }
        }
        if (const auto uninstall_command = ReadRegistryString(entry.Get(), L"UninstallString")) {
            const auto executable = ExecutableFromCommand(*uninstall_command);
            if (!executable.empty()) result.roots.push_back(executable.parent_path());
        }
    }
}

std::optional<std::filesystem::path> EnvironmentPath(const wchar_t* name) {
    const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
    if (size == 0) return std::nullopt;
    std::wstring value(size, L'\0');
    if (GetEnvironmentVariableW(name, value.data(), size) != size - 1) {
        return std::nullopt;
    }
    value.resize(size - 1);
    return std::filesystem::path(std::move(value));
}

void AddNamedRoots(
    std::vector<std::filesystem::path>& roots, const std::filesystem::path& parent) {
    if (parent.empty()) return;
    constexpr std::array<std::wstring_view, 6> names{
        L"NevernessToEverness", L"Neverness to Everness", L"NTE",
        L"Games\\NevernessToEverness", L"Games\\Neverness to Everness",
        L"Hotta\\NevernessToEverness",
    };
    for (const auto name : names) roots.push_back(parent / name);
}

void CollectRunningLaunchers(SystemLocations& result, const NteClient client) {
    const HANDLE raw_snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (raw_snapshot == INVALID_HANDLE_VALUE) return;
    const std::unique_ptr<void, decltype(&CloseHandle)> snapshot(raw_snapshot, &CloseHandle);
    PROCESSENTRY32W entry{.dwSize = sizeof(entry)};
    if (!Process32FirstW(snapshot.get(), &entry)) return;
    do {
        if (!MatchesLauncherName(entry.szExeFile, client)) continue;
        const std::unique_ptr<void, decltype(&CloseHandle)> process(
            OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID), &CloseHandle);
        if (!process) continue;
        std::array<wchar_t, 32768> path{};
        DWORD length = static_cast<DWORD>(path.size());
        if (QueryFullProcessImageNameW(process.get(), 0, path.data(), &length)) {
            result.launcher_executables.emplace_back(std::wstring(path.data(), length));
        }
    } while (Process32NextW(snapshot.get(), &entry));
}

SystemLocations CollectSystemLocations(const NteClient client) {
    SystemLocations result;
    CollectRunningLaunchers(result, client);
    for (const HKEY hive : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        CollectAppPath(result, hive, KEY_WOW64_64KEY, client);
        CollectAppPath(result, hive, KEY_WOW64_32KEY, client);
        CollectUninstallLocations(result, hive, KEY_WOW64_64KEY, client);
        CollectUninstallLocations(result, hive, KEY_WOW64_32KEY, client);
    }
    for (const wchar_t* variable : {L"ProgramFiles", L"ProgramFiles(x86)", L"LOCALAPPDATA"}) {
        if (const auto parent = EnvironmentPath(variable)) AddNamedRoots(result.roots, *parent);
    }
    const DWORD drives = GetLogicalDrives();
    for (unsigned index = 0; index < 26; ++index) {
        if ((drives & (1UL << index)) == 0) continue;
        const std::filesystem::path root(
            std::wstring{static_cast<wchar_t>(L'A' + index), L':', L'\\'});
        if (GetDriveTypeW(root.c_str()) == DRIVE_FIXED) AddNamedRoots(result.roots, root);
    }
    return result;
}

std::wstring PathKey(const std::filesystem::path& path) {
    return Fold(path.lexically_normal().wstring());
}

void AddUnique(
    std::vector<std::filesystem::path>& paths, std::filesystem::path path) {
    if (path.empty()) return;
    path = path.lexically_normal();
    const std::wstring key = PathKey(path);
    if (std::ranges::none_of(paths, [&](const auto& existing) {
            return PathKey(existing) == key;
        })) {
        paths.push_back(std::move(path));
    }
}

void AddAncestors(
    std::vector<std::filesystem::path>& roots, std::filesystem::path path) {
    if (path.has_filename() && IsRegularFile(path)) path = path.parent_path();
    for (unsigned depth = 0; depth < 8 && !path.empty(); ++depth) {
        AddUnique(roots, path);
        const auto parent = path.parent_path();
        if (parent == path) break;
        path = parent;
    }
}

std::optional<std::filesystem::path> FindGameDirectory(
    const std::vector<std::filesystem::path>& roots,
    const std::filesystem::path& excluded_directory) {
    constexpr std::array<std::wstring_view, 9> candidates{
        L"", L"HTGame\\Binaries\\Win64", L"Game\\HTGame\\Binaries\\Win64",
        L"Games\\HTGame\\Binaries\\Win64", L"HT\\Binaries\\Win64",
        L"Client\\WindowsNoEditor\\HT\\Binaries\\Win64",
        L"NevernessToEverness\\HTGame\\Binaries\\Win64",
        L"Neverness to Everness\\HTGame\\Binaries\\Win64",
        L"NTE\\HTGame\\Binaries\\Win64",
    };
    for (const auto& root : roots) {
        for (const auto relative : candidates) {
            const auto directory = relative.empty() ? root : root / relative;
            if (PathKey(directory) != PathKey(excluded_directory) && IsNteGameDirectory(directory))
                return directory.lexically_normal();
        }
    }
    return std::nullopt;
}

std::optional<std::filesystem::path> FindLauncherExecutable(
    const std::vector<std::filesystem::path>& roots, const NteClient client) {
    constexpr std::array<std::wstring_view, 7> parents{
        L"", L"Launcher", L"NevernessToEverness", L"Neverness to Everness",
        L"NTE", L"Games\\NevernessToEverness", L"Games\\Neverness to Everness",
    };
    for (const auto& root : roots) {
        for (const auto parent : parents) {
            const auto executable = parent.empty()
                ? root / LauncherExecutableName(client)
                : root / parent / LauncherExecutableName(client);
            if (IsNteLauncherExecutable(executable, client)) {
                return executable.lexically_normal();
            }
            const auto directory = executable.parent_path();
            std::error_code error;
            for (std::filesystem::directory_iterator entries(directory, error), end;
                 !error && entries != end; entries.increment(error)) {
                const auto& path = entries->path();
                if (IsNteLauncherExecutable(path, client)) return path.lexically_normal();
                // Regional bootstraps can also live in a same-named subdirectory.
                const auto name = path.filename().wstring() + L".exe";
                if (MatchesLauncherName(name, client)) {
                    const auto nested = path / name;
                    if (IsNteLauncherExecutable(nested, client)) return nested.lexically_normal();
                }
            }
        }
    }
    return std::nullopt;
}

}  // namespace

std::filesystem::path LauncherConfigurationPath(
    const std::filesystem::path& payload_root) noexcept {
    try {
        return payload_root.empty()
            ? std::filesystem::path{}
            : payload_root.lexically_normal() / L"AnomalyLauncher.json";
    } catch (...) {
        return {};
    }
}

LauncherConfigurationLoadResult LoadLauncherConfiguration(
    const std::filesystem::path& path) noexcept {
    LauncherConfigurationLoadResult result;
    try {
        if (path.empty()) {
            result.win32_error = ERROR_PATH_NOT_FOUND;
            result.message = "launcher configuration path is unavailable";
            return result;
        }
        DWORD read_error{};
        const std::string text = ReadText(path, read_error);
        if (read_error != ERROR_SUCCESS) {
            result.win32_error = read_error;
            result.message = read_error == ERROR_FILE_NOT_FOUND || read_error == ERROR_PATH_NOT_FOUND
                ? "launcher configuration does not exist" : "launcher configuration could not be read";
            return result;
        }
        const auto document = nlohmann::json::parse(text);
        if (!document.is_object()) {
            throw std::invalid_argument("unsupported launcher configuration shape");
        }
        const int schema_version = document.value("schemaVersion", 0);
        if (schema_version == 1 && document.contains("proxy") &&
            document.at("proxy").is_object() && document.contains("attach") &&
            document.at("attach").is_object()) {
            result.configuration.mainland_china.game_directory = Utf8Wide(
                document.at("proxy").value("gameDirectory", std::string{}));
            result.configuration.mainland_china.launcher_executable = Utf8Wide(
                document.at("attach").value("launcherExecutable", std::string{}));
        } else if (schema_version == 2 && document.contains("clients") &&
                   document.at("clients").is_object()) {
            const auto& clients = document.at("clients");
            const auto read_client = [&](const char* key, LauncherClientConfiguration& client) {
                if (!clients.contains(key) || !clients.at(key).is_object()) return;
                const auto& value = clients.at(key);
                client.game_directory = Utf8Wide(
                    value.value("gameDirectory", std::string{}));
                client.launcher_executable = Utf8Wide(
                    value.value("launcherExecutable", std::string{}));
            };
            read_client("mainlandChina", result.configuration.mainland_china);
            read_client("global", result.configuration.global);
            result.configuration.selected_client =
                document.value("selectedClient", std::string{}) == "global"
                    ? NteClient::Global : NteClient::MainlandChina;
            // A configuration written before the launcher had a theme carries no name
            // and keeps the default the struct declares.
            if (document.contains("theme") && document.at("theme").is_string()) {
                const std::string theme = document.at("theme").get<std::string>();
                if (!theme.empty()) result.configuration.theme = theme;
            }
            if (document.contains("language") && document.at("language").is_string()) {
                const std::string language = document.at("language").get<std::string>();
                if (!language.empty()) result.configuration.language = language;
            }
            if (document.contains("view") && document.at("view").is_object()) {
                const auto& view = document.at("view");
                LauncherViewSettings& settings = result.configuration.view;
                if (const auto limit = view.find("frameRateLimit");
                    limit != view.end() && limit->is_number_integer()) {
                    settings.frame_rate_limit = LauncherFrameRatePreset(limit->get<double>());
                }
                settings.mods_grid = view.value("modsGrid", settings.mods_grid);
                settings.mods_by_folder = view.value("modsByFolder", settings.mods_by_folder);
                settings.mods_pagination =
                    view.value("modsPagination", settings.mods_pagination);
                settings.mods_page_size = LauncherNearestPageSize(
                    view.value("modsPageSize", settings.mods_page_size));
                settings.browse_sort = view.value("browseSort", settings.browse_sort);
                settings.browse_category =
                    view.value("browseCategory", settings.browse_category);
                settings.browse_hide_mature =
                    view.value("browseHideMature", settings.browse_hide_mature);
            }
            if (document.contains("artwork") && document.at("artwork").is_object()) {
                const auto& artwork = document.at("artwork");
                LauncherThemeArtwork& target = result.configuration.artwork;
                target.background = artwork.value("background", std::string{});
                target.background_mode = std::clamp(
                    artwork.value("backgroundMode", target.background_mode), -1, 3);
                target.surface_opacity = std::clamp(
                    artwork.value("surfaceOpacity", target.surface_opacity), -1.0f, 1.0f);
            }
            if (document.contains("update") && document.at("update").is_object()) {
                const auto& update = document.at("update");
                result.configuration.update.auto_check =
                    update.value("autoCheck", result.configuration.update.auto_check);
                result.configuration.update.endpoint =
                    update.value("endpoint", std::string{});
                result.configuration.update.skipped_version =
                    update.value("skippedVersion", std::string{});
            }
            if (document.contains("customColors") && document.at("customColors").is_object()) {
                const auto& colors = document.at("customColors");
                anomaly::PlatformUiCustomColors& target = result.configuration.custom_colors;
                target.accent = ReadHexColor(colors, "accent", target.accent);
                target.text = ReadHexColor(colors, "text", target.text);
                target.window_background =
                    ReadHexColor(colors, "windowBackground", target.window_background);
                target.child_background =
                    ReadHexColor(colors, "childBackground", target.child_background);
                target.border = ReadHexColor(colors, "border", target.border);
            }
        } else {
            throw std::invalid_argument("unsupported launcher configuration shape");
        }
        result.loaded = true;
        result.message = "launcher configuration loaded";
    } catch (const std::exception& error) {
        result.configuration = {};
        result.win32_error = ERROR_INVALID_DATA;
        result.message = error.what();
    } catch (...) {
        result.configuration = {};
        result.win32_error = ERROR_INVALID_DATA;
        result.message = "launcher configuration is invalid";
    }
    return result;
}

LauncherConfigurationSaveResult SaveLauncherConfiguration(
    const std::filesystem::path& path,
    const LauncherConfiguration& configuration) noexcept {
    LauncherConfigurationSaveResult result;
    std::filesystem::path temporary;
    try {
        if (path.empty()) {
            result.win32_error = ERROR_PATH_NOT_FOUND;
            result.message = "launcher configuration path is unavailable";
            return result;
        }
        std::error_code error;
        std::filesystem::create_directories(path.parent_path(), error);
        if (error) {
            result.win32_error = static_cast<DWORD>(error.value());
            result.message = "launcher configuration directory could not be created";
            return result;
        }
        const auto client_document = [](const LauncherClientConfiguration& client) {
            return nlohmann::json{
                {"gameDirectory", WideUtf8(client.game_directory.wstring())},
                {"launcherExecutable", WideUtf8(client.launcher_executable.wstring())},
            };
        };
        const nlohmann::json document{
            {"schemaVersion", 2},
            {"selectedClient", configuration.selected_client == NteClient::Global
                ? "global" : "mainlandChina"},
            {"theme", configuration.theme},
            {"language", configuration.language},
            {"artwork", {
                {"background", configuration.artwork.background},
                {"backgroundMode", configuration.artwork.background_mode},
                {"surfaceOpacity", configuration.artwork.surface_opacity},
            }},
            {"customColors", {
                {"accent", HexColorText(configuration.custom_colors.accent)},
                {"text", HexColorText(configuration.custom_colors.text)},
                {"windowBackground", HexColorText(configuration.custom_colors.window_background)},
                {"childBackground", HexColorText(configuration.custom_colors.child_background)},
                {"border", HexColorText(configuration.custom_colors.border)},
            }},
            {"view", {
                {"frameRateLimit", LauncherFrameRatePreset(configuration.view.frame_rate_limit)},
                {"modsGrid", configuration.view.mods_grid},
                {"modsByFolder", configuration.view.mods_by_folder},
                {"modsPagination", configuration.view.mods_pagination},
                {"modsPageSize", configuration.view.mods_page_size},
                {"browseSort", configuration.view.browse_sort},
                {"browseCategory", configuration.view.browse_category},
                {"browseHideMature", configuration.view.browse_hide_mature},
            }},
            {"clients", {
                {"mainlandChina", client_document(configuration.mainland_china)},
                {"global", client_document(configuration.global)},
            }},
            {"update", {
                {"autoCheck", configuration.update.auto_check},
                {"endpoint", configuration.update.endpoint},
                {"skippedVersion", configuration.update.skipped_version},
            }},
        };
        const std::string text = document.dump(2) + '\n';
        temporary = path.wstring() + L".tmp-" + std::to_wstring(GetCurrentProcessId()) +
            L"-" + std::to_wstring(GetCurrentThreadId());
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output) {
            result.win32_error = GetLastError();
            if (result.win32_error == ERROR_SUCCESS) result.win32_error = ERROR_OPEN_FAILED;
            result.message = "launcher configuration temporary file could not be opened";
            return result;
        }
        output.write(text.data(), static_cast<std::streamsize>(text.size()));
        output.flush();
        output.close();
        if (!output) {
            result.win32_error = ERROR_WRITE_FAULT;
            result.message = "launcher configuration could not be written";
            std::filesystem::remove(temporary, error);
            return result;
        }
        if (MoveFileExW(
                temporary.c_str(), path.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == FALSE) {
            result.win32_error = GetLastError();
            result.message = "launcher configuration could not be replaced atomically";
            std::filesystem::remove(temporary, error);
            return result;
        }
        result.message = "launcher configuration saved";
    } catch (const std::exception& error) {
        result.win32_error = ERROR_WRITE_FAULT;
        result.message = error.what();
        std::error_code ignored;
        if (!temporary.empty()) std::filesystem::remove(temporary, ignored);
    } catch (...) {
        result.win32_error = ERROR_WRITE_FAULT;
        result.message = "launcher configuration could not be saved";
        std::error_code ignored;
        if (!temporary.empty()) std::filesystem::remove(temporary, ignored);
    }
    return result;
}

bool IsNteGameDirectory(const std::filesystem::path& directory) noexcept {
    try {
        return !directory.empty() && IsRegularFile(directory / kGameExecutableName);
    } catch (...) {
        return false;
    }
}

bool IsNteLauncherExecutable(
    const std::filesystem::path& executable, const NteClient client) noexcept {
    try {
        return MatchesLauncherName(executable, client) &&
            IsRegularFile(executable);
    } catch (...) {
        return false;
    }
}

LauncherClientConfiguration DiscoverLauncherConfiguration(
    const LauncherClientConfiguration& preferred,
    const LauncherDiscoveryOptions& options) {
    LauncherClientConfiguration result;
    if (PathKey(preferred.game_directory) != PathKey(options.other_game_directory) &&
        IsNteGameDirectory(preferred.game_directory)) {
        result.game_directory = preferred.game_directory.lexically_normal();
    }
    if (IsNteLauncherExecutable(preferred.launcher_executable, options.client)) {
        result.launcher_executable = preferred.launcher_executable.lexically_normal();
    }

    std::vector<std::filesystem::path> roots;
    std::vector<std::filesystem::path> game_executables = options.running_game_executables;
    std::vector<std::filesystem::path> launcher_executables =
        options.running_launcher_executables;
    for (const auto& root : options.search_roots) AddUnique(roots, root);
    AddAncestors(roots, options.payload_root);

    if (options.include_system_locations) {
        SystemLocations system = CollectSystemLocations(options.client);
        for (auto& root : system.roots) AddUnique(roots, std::move(root));
        for (auto& executable : system.launcher_executables) {
            launcher_executables.push_back(std::move(executable));
        }
    }

    for (const auto& executable : game_executables) {
        if (PathKey(executable.parent_path()) == PathKey(options.other_game_directory)) continue;
        if (NameEquals(executable, kGameExecutableName) && IsRegularFile(executable)) {
            if (result.game_directory.empty()) {
                result.game_directory = executable.parent_path().lexically_normal();
            }
            AddAncestors(roots, executable.parent_path());
        }
    }
    for (const auto& executable : launcher_executables) {
        if (IsNteLauncherExecutable(executable, options.client)) {
            if (result.launcher_executable.empty()) {
                result.launcher_executable = executable.lexically_normal();
            }
            AddAncestors(roots, executable.parent_path());
        }
    }
    AddAncestors(roots, result.game_directory);
    AddAncestors(roots, result.launcher_executable.parent_path());

    if (result.launcher_executable.empty()) {
        if (const auto discovered = FindLauncherExecutable(roots, options.client)) {
            result.launcher_executable = *discovered;
            AddAncestors(roots, result.launcher_executable.parent_path());
        }
    }
    if (result.game_directory.empty()) {
        std::vector<std::filesystem::path> launcher_roots;
        AddAncestors(launcher_roots, result.launcher_executable.parent_path());
        if (const auto discovered = FindGameDirectory(launcher_roots, options.other_game_directory)) {
            result.game_directory = *discovered;
            AddAncestors(roots, result.game_directory);
        } else if (options.allow_unpaired_game_discovery) {
            if (const auto searched = FindGameDirectory(roots, options.other_game_directory)) {
                result.game_directory = *searched;
                AddAncestors(roots, result.game_directory);
            }
        }
    }
    return result;
}

NteClientLaunchCommand ResolveClientLaunchCommand(
    const std::filesystem::path& launcher_executable) {
    // The bootstrap reads its successor out of an update section instead of a compiled-in name, which
    // is what lets the launcher replace itself. Reading the same section keeps Anomaly's launch
    // identical to the shortcut the player uses.
    NteClientLaunchCommand command;
    if (launcher_executable.empty()) {
        command.failure = "no launcher executable was selected";
        return command;
    }

    // The profile API resolves a relative file name against the Windows directory rather than the
    // working directory, so the launcher path is made absolute before it is handed over.
    const auto launcher = std::filesystem::absolute(launcher_executable);
    const auto read_value = [](const std::filesystem::path& config_ini, const wchar_t* key) {
        std::array<wchar_t, MAX_PATH> buffer{};
        const DWORD length = GetPrivateProfileStringW(
            kLauncherUpdateSection.data(), key, L"", buffer.data(),
            static_cast<DWORD>(buffer.size()), config_ini.c_str());
        return std::wstring(buffer.data(), length);
    };

    // An install can keep a root bootstrap and another copy in a same-named subdirectory. Look for
    // the update section in both locations and in the legacy NTELauncher subdirectory. Resolve the
    // client against whichever directory owns that Config, because LaunchFilePath is relative to it.
    std::vector<std::filesystem::path> config_candidates;
    AddUnique(config_candidates, launcher.parent_path() / kLauncherUpdateConfigFile);
    AddUnique(config_candidates, launcher.parent_path() / launcher.stem() / kLauncherUpdateConfigFile);
    AddUnique(config_candidates, launcher.parent_path() / L"NTELauncher" / kLauncherUpdateConfigFile);
    for (const auto& config_ini : config_candidates) {
        const std::wstring name = read_value(config_ini, L"LaunchFilePath");
        if (name.empty()) continue;
        const auto client = config_ini.parent_path().parent_path() / name;
        if (!IsRegularFile(client)) continue;
        command.executable = client;
        command.arguments = read_value(config_ini, L"LaunchCmdLine");
        return command;
    }

    // Nothing named a client. The bootstrap is the one executable that must never be substituted:
    // it starts its client and then exits, so anything injected into it -- the hook that hides the
    // window and asks for the game to start -- dies with it, leaving the client running unmanaged and
    // the failure silent. A launcher selected directly, which is how a custom install is pointed at,
    // is still returned as asked.
    if (MatchesLauncherName(launcher, NteClient::MainlandChina) ||
        MatchesLauncherName(launcher, NteClient::Global)) {
        command.failure = "the launcher bootstrap at " + WideUtf8(launcher.wstring()) +
            " names no valid client in [UPDATE_CONFIG] LaunchFilePath; checked";
        for (const auto& config_ini : config_candidates) {
            command.failure += " " + WideUtf8(config_ini.wstring());
        }
        return command;
    }
    command.executable = launcher;
    return command;
}

}  // namespace anomaly::launcher
