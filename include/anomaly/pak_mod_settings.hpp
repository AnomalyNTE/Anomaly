#pragma once

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace anomaly {

// Chosen before engine startup and fixed for the session: switching signature strategies after
// containers have started asynchronous reads cannot undo the old strategy's process-owned hooks.
inline bool PakModCompatibilityMode(const nlohmann::json& document) {
    const auto mode = document.value("mode", std::string{"hot"});
    if (mode != "hot" && mode != "compatibility")
        throw std::runtime_error("unknown pak loading mode");
    return mode == "compatibility";
}

inline std::filesystem::path PakModNormalizedPath(const std::filesystem::path& path) {
    auto normalized = std::filesystem::absolute(path).lexically_normal().make_preferred();
    if (normalized.has_relative_path() && !normalized.has_filename()) normalized = normalized.parent_path();
    return normalized;
}

// Resolve existing path components before comparing, including junctions and short names.
// The only part of the engine's Paks tree reserved for user content is ~mods.
inline void ValidatePakModLocation(const std::filesystem::path& candidate,
    const std::filesystem::path& default_directory) {
    const auto paks = default_directory.parent_path();
    if (_wcsicmp(paks.filename().c_str(), L"Paks") != 0) return;
    const auto base = std::filesystem::weakly_canonical(paks);
    const auto path = std::filesystem::weakly_canonical(candidate);
    const auto within = [](const auto& child, const auto& root) {
        auto part = child.begin();
        for (const auto& parent : root) {
            if (part == child.end() || _wcsicmp(part->c_str(), parent.c_str()) != 0) return false;
            ++part;
        }
        return true;
    };
    if (within(base, path) || (within(path, base) && !within(path, base / L"~mods")))
        throw std::runtime_error("mod location overlaps the game's Paks directory");
}

// Hot loading owns its directory; compatibility mode always leaves discovery to the engine.
// Absolute UTF-8 paths keep Launcher, proxy and attached runtimes independent of their working dir.
inline std::filesystem::path ResolvePakModDirectory(const nlohmann::json& document,
    const std::filesystem::path& default_directory) {
    if (default_directory.empty()) throw std::runtime_error("game mod directory unavailable");
    const auto defaults = PakModNormalizedPath(default_directory);
    auto directory = defaults;
    if (!PakModCompatibilityMode(document)) {
        const auto configured = document.value("modsDirectory", std::string{});
        if (!configured.empty()) {
            const std::filesystem::path path(std::u8string(configured.begin(), configured.end()));
            if (configured.find('\0') != std::string::npos || !path.is_absolute())
                throw std::runtime_error("modsDirectory must be an absolute path");
            directory = PakModNormalizedPath(path);
        }
    }
    ValidatePakModLocation(defaults, defaults);
    if (directory != defaults) ValidatePakModLocation(directory, defaults);
    return directory;
}

inline nlohmann::json ReadPakModSettings(const std::filesystem::path& runtime_root) {
    const auto path = runtime_root / L"config" / L"pak-mods.json";
    std::ifstream stream(path);
    if (!stream) {
        if (std::filesystem::exists(path)) throw std::runtime_error("cannot read pak-mods.json");
        return nlohmann::json::object();
    }
    auto document = nlohmann::json::parse(stream);
    if (!document.is_object() || document.value("schemaVersion", 1) != 1)
        throw std::runtime_error("invalid pak-mods configuration");
    return document;
}

// One game installation owns one selection across proxy, launch and attach runtimes.
// Existing runtime-local configuration is a read-only migration fallback until first save.
inline nlohmann::json ReadGamePakModSettings(const std::filesystem::path& runtime_root,
    const std::filesystem::path& game_directory) {
    const auto root = game_directory / L"Anomaly";
    return ReadPakModSettings(std::filesystem::exists(root / L"config" / L"pak-mods.json") ? root : runtime_root);
}

// Keys are paths relative to ~mods. A trailing slash denotes a complete mod directory; a loose
// container uses its .pak filename. These choices also apply to an explicit manifest.
inline std::string NormalizePakModKey(std::string path) {
    for (auto& c : path) {
        if (c == '\\') c = '/';
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    }
    return path;
}

// Legacy modStates belongs to the default folder. Moving a mod within a root can
// inherit a choice by name, but switching to a new library must never do so.
inline std::string PakModLibraryKey(const nlohmann::json& settings) {
    if (PakModCompatibilityMode(settings)) return {};
    const auto raw = settings.value("modsDirectory", std::string{});
    if (raw.empty()) return {};
    const std::filesystem::path path(std::u8string(raw.begin(), raw.end()));
    if (!path.is_absolute()) throw std::runtime_error("modsDirectory must be an absolute path");
    const auto key = PakModNormalizedPath(path).generic_u8string();
    return NormalizePakModKey(std::string(key.begin(), key.end()));
}

inline nlohmann::json ReadPakModStates(const nlohmann::json& settings) {
    const auto key = PakModLibraryKey(settings);
    if (key.empty()) return settings.value("modStates", nlohmann::json::object());
    const auto libraries = settings.find("modStatesByDirectory");
    return libraries == settings.end() ? nlohmann::json::object() : libraries->value(key, nlohmann::json::object());
}

inline nlohmann::json& EditPakModStates(nlohmann::json& settings) {
    const auto key = PakModLibraryKey(settings);
    auto& states = key.empty() ? settings["modStates"] : settings["modStatesByDirectory"][key];
    if (states.is_null()) states = nlohmann::json::object();
    return states;
}

inline void ValidatePakModStates(const nlohmann::json& states) {
    if (!states.is_object()) throw std::runtime_error("modStates must be an object");
    for (const auto& [key, value] : states.items()) {
        if (!value.is_boolean() || key.empty()) throw std::runtime_error("invalid modStates entry");
    }
}

// Explicit opt-in to overlapping mods. The engine's effective read priority selects each shared
// resource; enabling this option does not change that priority or merge the conflicting contents.
inline bool PakModForceLoad(const nlohmann::json& document) {
    return document.value("forceLoad", false);
}

// The name a mod keeps when its folder moves: the folder a directory mod lives in, or the file
// name of a loose container. A key is a path, so everything above the mod is what a move rewrites.
inline std::string PakModSelectionName(std::string_view key) {
    auto text = NormalizePakModKey(std::string(key));
    if (text.ends_with('/')) text.pop_back();
    const auto slash = text.rfind('/');
    return slash == std::string::npos ? text : text.substr(slash + 1);
}

// Whether a saved selection reaches this path at all. A mod whose folder moved has no entry of its
// own, which is what tells the caller to look the mod up by name instead of reading "enabled".
inline bool PakModSelectionApplied(const nlohmann::json& states, const std::string& relative_path) {
    const auto path = NormalizePakModKey(relative_path);
    for (const auto& item : states.items()) {
        const auto key = NormalizePakModKey(item.key());
        if (key.empty()) continue;
        if (key == path || (key.back() == '/' && path.starts_with(key))) return true;
    }
    return false;
}

// The choice a previous layout saved for this mod name. A folder move rewrites the path a selection
// is stored under, and reading "no entry" as enabled would switch the mod back on behind the
// player's back -- including the variants they switched off to break a resource conflict. A name two
// mods share is not resolved: then the entry names neither of them.
inline std::optional<bool> PakModInheritedSelection(const nlohmann::json& states,
    const std::string_view name, const bool unique) {
    if (!unique || name.empty()) return std::nullopt;
    std::optional<bool> result;
    for (const auto& item : states.items()) {
        if (!item.value().is_boolean() || PakModSelectionName(item.key()) != name) continue;
        // JSON key order is not edit history. Preserve an explicit OFF when stale locations
        // disagree; a new explicit selection replaces these stale keys at the write boundary.
        result = result.value_or(true) && item.value().get<bool>();
    }
    return result;
}

// The configuration boundary validates once before matching any discovered files.
inline bool PakModEnabled(const nlohmann::json& states, const std::string& relative_path) {
    const auto path = NormalizePakModKey(relative_path);
    bool enabled = true;
    std::size_t specificity{};
    for (const auto& [raw_key, value] : states.items()) {
        const auto key = NormalizePakModKey(raw_key);
        if ((key == path || (key.back() == '/' && path.starts_with(key))) &&
            key.size() >= specificity) {
            enabled = value.get<bool>();
            specificity = key.size();
        }
    }
    return enabled;
}

// Build once per catalog or desired set. Matching all containers against all
// overrides becomes expensive when a library has many disabled variants.
class PakModSelections final {
public:
    explicit PakModSelections(const nlohmann::json& states) {
        for (const auto& [key, value] : states.items()) {
            paths_[NormalizePakModKey(key)] = value.get<bool>();
            auto& enabled = names_.try_emplace(PakModSelectionName(key), true).first->second;
            enabled &= value.get<bool>();
        }
    }

    bool Enabled(std::string_view normalized_path, std::string_view name, bool unique) const {
        while (!normalized_path.empty()) {
            if (const auto match = paths_.find(normalized_path); match != paths_.end()) return match->second;
            if (normalized_path.back() == '/') normalized_path.remove_suffix(1);
            const auto parent = normalized_path.rfind('/');
            if (parent == std::string_view::npos) break;
            normalized_path = normalized_path.substr(0, parent + 1);
        }
        if (!unique || name.empty()) return true;
        const auto inherited = names_.find(name);
        return inherited == names_.end() || inherited->second;
    }

private:
    std::map<std::string, bool, std::less<>> paths_, names_;
};

inline void SetPakModEnabled(nlohmann::json& states, const std::string& raw_key, const bool enabled) {
    if (states.is_null()) states = nlohmann::json::object();
    if (!states.is_object()) throw std::runtime_error("modStates must be an object");
    const auto key = NormalizePakModKey(raw_key);
    if (key.empty()) throw std::runtime_error("empty mod selection key");
    // A whole-mod toggle replaces previous per-file overrides for that mod. Otherwise a nested
    // true override could keep a container mounted after its folder's toggle says OFF.
    for (auto it = states.begin(); it != states.end();) {
        const auto existing = NormalizePakModKey(it.key());
        if (existing == key || (key.back() == '/' && existing.starts_with(key))) it = states.erase(it);
        else ++it;
    }
    states[raw_key] = enabled;
}

}  // namespace anomaly
