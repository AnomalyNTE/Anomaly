#include "anomaly/plugin_manifest.hpp"
#include "anomaly/plugin_package.hpp"
#include "anomaly/artifact_bundle.hpp"
#include "anomaly/artifact_crypto.hpp"
#include <abc/path_utf8.hpp>

#include <Windows.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace {

std::optional<std::string> ReadText(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return std::nullopt;
    std::string value((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    if (value.size() > anomaly::kMaximumPluginManifestBytes) return std::nullopt;
    return value;
}

bool SameName(const std::filesystem::path& path, const wchar_t* expected) {
    return CompareStringOrdinal(path.c_str(), -1, expected, -1, TRUE) == CSTR_EQUAL;
}

bool Within(const std::filesystem::path& root, const std::filesystem::path& child) {
    auto part = child.begin();
    for (const auto& component : root) {
        if (component.empty()) continue;
        if (part == child.end() || !SameName(*part, component.c_str())) return false;
        ++part;
    }
    return true;
}

struct ValidatedPackage {
    anomaly::PluginManifest manifest;
    std::filesystem::path root;
};

std::optional<ValidatedPackage> Validate(const std::filesystem::path& input, bool print_success) {
    std::error_code error;
    const auto root = std::filesystem::weakly_canonical(input, error);
    if (error || !std::filesystem::is_directory(root, error)) {
        std::cerr << "package directory is unavailable: " << abc::PathToUtf8(input) << '\n';
        return std::nullopt;
    }
    const auto json = ReadText(root / L"manifest.json");
    if (!json) {
        std::cerr << "manifest.json is missing, unreadable, or too large\n";
        return std::nullopt;
    }
    auto parsed = anomaly::ParsePluginManifest(*json);
    for (const auto& diagnostic : parsed.diagnostics) {
        std::cerr << "manifest[" << static_cast<unsigned>(diagnostic.code) << "] "
                  << diagnostic.path << ": " << diagnostic.message << '\n';
    }
    if (!parsed.Ok()) return std::nullopt;
    const auto entry = anomaly::OpenConfinedPluginPackageFile(root, parsed.manifest->entry, true);
    if (!entry.Ok()) {
        std::cerr << "entry: " << entry.message << '\n';
        return std::nullopt;
    }
    if (print_success) {
        std::cout << "valid id=" << parsed.manifest->id << " version="
                  << parsed.manifest->version.ToString() << " entry="
                  << abc::PathToUtf8(entry.path.filename()) << '\n';
    }
    return ValidatedPackage{std::move(*parsed.manifest), root};
}

struct StagingDirectory {
    std::filesystem::path root;
    ~StagingDirectory() {
        if (root.empty()) return;
        std::error_code ignored;
        std::filesystem::remove_all(root, ignored);
    }
};

int Pack(const std::filesystem::path& input, const std::filesystem::path& output_root) {
    const auto package = Validate(input, false);
    if (!package) return 2;
    std::error_code error;
    const auto output = std::filesystem::weakly_canonical(output_root, error);
    const auto destination = output / package->manifest.id;
    if (error || Within(package->root, destination) || Within(destination, package->root)) {
        std::cerr << "input and output packages must not overlap\n";
        return 3;
    }
    const auto scratch = output /
        (destination.filename().wstring() + L".staging-" + std::to_wstring(GetCurrentProcessId()));
    std::filesystem::create_directories(output, error);
    if (error || !std::filesystem::create_directory(scratch, error)) {
        std::cerr << "create staging failed: " << error.message() << '\n';
        return 3;
    }
    StagingDirectory cleanup{scratch};
    const auto staging = scratch / L"next";
    std::filesystem::create_directory(staging, error);
    if (error) { std::cerr << "create staging failed: " << error.message() << '\n'; return 3; }
    std::vector<std::filesystem::path> files;
    for (std::filesystem::recursive_directory_iterator it(package->root, error), end;
         !error && it != end; it.increment(error)) {
        const auto attributes = GetFileAttributesW(it->path().c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            std::cerr << "copy failed: unavailable entry or reparse point\n";
            return 4;
        }
        const auto relative = it->path().lexically_relative(package->root);
        if (!relative.empty() && SameName(*relative.begin(), L".cache")) {
            if (it->is_directory()) it.disable_recursion_pending();
            continue;
        }
        if (SameName(relative, L"package.sha256") && it->is_regular_file()) continue;
        const auto target = staging / relative;
        if (it->is_directory()) std::filesystem::create_directories(target, error);
        else if (it->is_regular_file()) {
            std::filesystem::create_directories(target.parent_path(), error);
            if (!error) std::filesystem::copy_file(it->path(), target,
                std::filesystem::copy_options::overwrite_existing, error);
            if (!error) files.push_back(relative);
        }
        if (error) break;
    }
    if (error) { std::cerr << "copy failed: " << error.message() << '\n'; return 4; }
    std::sort(files.begin(), files.end());
    std::ofstream hashes(staging / L"package.sha256", std::ios::binary | std::ios::trunc);
    for (const auto& relative : files) {
        const auto digest = anomaly::Sha256FileHex(staging / relative);
        if (digest.empty()) { std::cerr << "hash failed: " << abc::PathToUtf8(relative) << '\n'; return 5; }
        hashes << digest << "  " << abc::GenericPathToUtf8(relative) << '\n';
    }
    hashes.close();
    if (!hashes) { std::cerr << "hash manifest write failed\n"; return 5; }
    // Move the entire old package first. Deleting its files one at a time
    // loses the manifest and assets when a consumer still holds the DLL.
    const auto previous = scratch / L"previous";
    for (int attempt = 0; attempt < 20; ++attempt) {
        const bool replace = std::filesystem::exists(destination, error);
        if (replace) {
            if (!std::filesystem::is_directory(destination, error)) {
                std::cerr << "commit failed: destination is not a package directory\n";
                return 6;
            }
            std::filesystem::rename(destination, previous, error);
        }
        if (!error) {
            std::filesystem::rename(staging, destination, error);
            if (!error) break;
            if (replace) {
                std::error_code restore;
                std::filesystem::rename(previous, destination, restore);
                if (restore) {
                    cleanup.root.clear();
                    std::cerr << "commit failed: previous package retained at "
                              << abc::PathToUtf8(previous) << '\n';
                    return 6;
                }
            }
        }
        if (error.value() != ERROR_ACCESS_DENIED && error.value() != ERROR_SHARING_VIOLATION &&
            error.value() != ERROR_LOCK_VIOLATION) break;
        Sleep(25);
    }
    if (error) { std::cerr << "commit failed: " << error.message() << '\n'; return 6; }
    std::cout << "packed id=" << package->manifest.id << " output=" << abc::PathToUtf8(destination)
              << " files=" << files.size() + 1 << '\n';
    return 0;
}

void Usage() {
    std::cerr << "usage:\n  anomaly-plugin validate <package-dir>\n"
                 "  anomaly-plugin pack <package-dir> --output <directory>\n"
                 "  anomaly-plugin bundle <packed-package-dir> --output <file.anomaly-package>\n";
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) { Usage(); return 1; }
    const std::wstring command = argv[1];
    if (command == L"validate") return Validate(argv[2], true) ? 0 : 2;
    if (command == L"pack") {
        std::filesystem::path output;
        for (int index = 3; index + 1 < argc; ++index) {
            if (std::wstring_view(argv[index]) == L"--output") output = argv[++index];
        }
        if (output.empty()) { Usage(); return 1; }
        return Pack(argv[2], output);
    }
    if (command == L"bundle") {
        std::filesystem::path output;
        for (int index = 3; index + 1 < argc; ++index) {
            if (std::wstring_view(argv[index]) == L"--output") output = argv[++index];
        }
        if (output.empty()) { Usage(); return 1; }
        const auto package = Validate(argv[2], false);
        if (!package) return 2;
        std::error_code error;
        const auto target = std::filesystem::weakly_canonical(output, error);
        if (error || Within(package->root, target)) {
            std::cerr << "bundle output must be outside the input package\n";
            return 7;
        }
        const auto result = anomaly::CreateArtifactBundle(package->root, output);
        if (!result.Ok()) {
            std::cerr << "bundle failed: " << result.message << '\n';
            return 7;
        }
        std::cout << "bundled output=" << abc::PathToUtf8(output) << " files=" << result.entries
                  << " bytes=" << result.bytes << '\n';
        return 0;
    }
    Usage();
    return 1;
}
