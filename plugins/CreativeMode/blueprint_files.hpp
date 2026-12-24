#pragma once
#include "blueprint_preview.hpp"
#include "services.hpp"
#include <Windows.h>
#include <anomaly/sdk/localization.hpp>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <mutex>

namespace creative_mode {
class BlueprintFiles {
public:
    struct Snapshot {
        bool busy{};
        std::string message,path;
        std::shared_ptr<const Blueprint> blueprint;
        std::size_t file_size{};
        std::uint64_t revision{};
    };
    struct LibraryEntry {
        std::string name;
        std::string path;
        std::size_t bytes{};
        bool summary_valid{};
        std::size_t item_count{};
        std::size_t group_count{};
        std::size_t locked_count{};
        std::size_t hidden_count{};
        std::string world;
    };
    struct LibrarySnapshot {
        bool busy{};
        std::string directory;
        std::vector<LibraryEntry> entries;
        std::unordered_map<std::string, LibraryEntry> extra_summaries;
    };
    static bool LibraryEntryLess(const LibraryEntry& a,const LibraryEntry& b) {
        const auto compare = [](std::string_view left,std::string_view right) {
            for (std::size_t i = 0; i < std::min(left.size(),right.size()); ++i) {
                auto l = static_cast<unsigned char>(left[i]),r = static_cast<unsigned char>(right[i]);
                if (l >= 'A' && l <= 'Z') l += 'a'-'A';
                if (r >= 'A' && r <= 'Z') r += 'a'-'A';
                if (l != r) return l < r ? -1 : 1;
            }
            return left.size() == right.size() ? 0 : left.size() < right.size() ? -1 : 1;
        };
        if (const auto name = compare(a.name,b.name)) return name < 0;
        if (const auto path = compare(a.path,b.path)) return path < 0;
        return a.path < b.path;
    }
    static std::string_view WorldShortName(std::string_view world) {
        if (world.empty()) return {};
        const auto dot = world.rfind('.');
        if (dot != std::string_view::npos && dot + 1 < world.size()) return world.substr(dot + 1);
        const auto slash = world.find_last_of("/\\");
        return (slash != std::string_view::npos && slash + 1 < world.size()) ? world.substr(slash + 1) : world;
    }
    static void SummarizeBlueprint(const Blueprint& bp, LibraryEntry& out) {
        out.summary_valid = true;
        out.item_count = bp.items.size();
        out.world = bp.world;
        std::unordered_set<std::uint32_t> groups;
        out.locked_count = 0;
        out.hidden_count = 0;
        for (const auto& item : bp.items) {
            if (item.group) groups.insert(item.group);
            if (item.locked) ++out.locked_count;
            if (item.hidden) ++out.hidden_count;
        }
        out.group_count = groups.size();
    }
    void Initialize(const AnomalyHostApiV1* host,const anomaly::sdk::Localizer& localizer) {
        localizer_ = &localizer;
        scheduler_ = anomaly::sdk::Host(host).QuerySized<AnomalySchedulerServiceV1>(ANOMALY_SCHEDULER_SERVICE_V1_ID,
            offsetof(AnomalySchedulerServiceV1, schedule) + sizeof(AnomalySchedulerServiceV1::schedule));
        storage_ = QueryStorage(host);
    }
    std::shared_ptr<const Snapshot> State() const { return state_.load(); }
    std::shared_ptr<const LibrarySnapshot> Library() const { return library_.load(); }
    void Import(std::string path) { Submit(std::move(path),{},{},{}); }
    void Export(std::string path,std::vector<LiveItem> items,std::string world,GroupNames names = {}) { Submit(std::move(path),std::move(items),std::move(world),std::move(names)); }
    void ScanDirectory(std::string file_or_dir, std::vector<std::string> extra_paths = {}) {
        std::scoped_lock lock(scan_mutex_);
        std::string dir;
        try {
            const auto p = std::filesystem::path(std::u8string_view(reinterpret_cast<const char8_t*>(file_or_dir.data()), file_or_dir.size()));
            if (p.is_absolute()) {
                const auto parent = p.has_extension() ? p.parent_path() : p;
                const auto u8 = parent.u8string();
                dir.assign(reinterpret_cast<const char*>(u8.data()), u8.size());
            }
        } catch (...) { dir.clear(); }
        scan_dir_ = std::move(dir);
        scan_extra_ = std::move(extra_paths);
        if (library_.load()->busy) { scan_pending_ = true; return; }
        StartScanLocked();
    }
private:
    void StartScanLocked() {
        if (scan_dir_.empty() && scan_extra_.empty()) {
            library_.store(std::make_shared<const LibrarySnapshot>());
            return;
        }
        auto next = std::make_shared<LibrarySnapshot>(*library_.load());
        next->busy = true;
        next->directory = scan_dir_;
        library_.store(next);
        AnomalyGenerationHandleV1 task{};
        if (!scheduler_ || !scheduler_->schedule || scheduler_->schedule(scheduler_->user, 0, RunScan, this, &task).code != 0) {
            auto failed = std::make_shared<LibrarySnapshot>(*next);
            failed->busy = false;
            library_.store(failed);
        }
    }
    struct Job { std::string path; std::vector<LiveItem> items; std::string world; GroupNames names; } job_;
    void Submit(std::string path,std::vector<LiveItem> items,std::string world,GroupNames names) {
        std::scoped_lock lock(mutex_);
        if (State()->busy) return;
        auto next = std::make_shared<Snapshot>(*State()); next->busy = true; next->message.clear(); state_.store(next);
        job_ = {std::move(path),std::move(items),std::move(world),std::move(names)};
        AnomalyGenerationHandleV1 task{};
        if (!scheduler_ || !scheduler_->schedule || scheduler_->schedule(scheduler_->user,0,Run,this,&task).code != 0) {
            auto failed = std::make_shared<Snapshot>(*next); failed->busy = false;
            failed->message = localizer_->Text("blueprint.error_worker","The blueprint background task could not start"); state_.store(failed);
        }
    }
    static void ANOMALY_CALL Run(void* raw,AnomalyGenerationHandleV1) noexcept {
        auto& self = *static_cast<BlueprintFiles*>(raw);
        try {
            try { self.Work(); }
            catch (const blueprint_file::Error& error) {
                self.Fail(error.reason == blueprint_file::Failure::version ? self.localizer_->Text("blueprint.error_version","Unsupported blueprint version") :
                    error.reason == blueprint_file::Failure::compression ? self.localizer_->Text("blueprint.error_compression","Blueprint compression is unavailable") :
                    self.localizer_->Text("blueprint.error_format","Invalid or damaged blueprint file"));
            } catch (...) { self.Fail(self.localizer_->Text("blueprint.error_file","Could not read or write the blueprint file")); }
        } catch (...) {}
    }
    void Fail(std::string message) {
        auto next = std::make_shared<Snapshot>(*State()); next->busy = false; next->message = std::move(message); next->blueprint.reset(); next->path.clear(); next->revision = State()->revision + 1; state_.store(next);
    }
    void Work() {
        Job job; { std::scoped_lock lock(mutex_); job = std::move(job_); }
        const bool exporting = !job.items.empty();
        const auto path = std::filesystem::path(std::u8string_view(reinterpret_cast<const char8_t*>(job.path.data()),job.path.size()));
        auto extension = path.extension().wstring();
        for (auto& c : extension) if (c >= L'A' && c <= L'Z') c += L'a'-L'A';
        if (extension != L".anobp") { Fail(localizer_->Text("blueprint.error_extension","Use the .anobp file extension")); return; }
        // Bare filenames use scope-owned storage. A full path explicitly entered
        // by the player permits exchanging files outside the plugin state folder.
        const bool local = !path.has_parent_path();
        if (!local && !path.is_absolute()) { Fail(localizer_->Text("blueprint.error_path","Enter a filename or an absolute file path")); return; }
        const auto& relative = job.path;
        std::vector<std::uint8_t> bytes;
        std::shared_ptr<const Blueprint> blueprint;
        if (exporting) {
            blueprint = std::make_shared<const Blueprint>(CaptureBlueprint(job.items,std::move(job.world),job.names)); bytes = blueprint_file::Encode(*blueprint);
            if (local && bytes.size() > Limits::StorageEntryBytes) { Fail(localizer_->Text("blueprint.export_folder","Choose a folder to export this blueprint")); return; }
            if (local) {
                if (!storage_ || !storage_->write_atomic || storage_->write_atomic(storage_->user,anomaly::sdk::StringView(relative),{bytes.data(),bytes.size()}).code != 0)
                    throw std::runtime_error("Blueprint storage write failed");
            } else Write(path,bytes);
        } else {
            if (local) {
                if (!storage_ || !storage_->read) throw std::runtime_error("Blueprint storage read is unavailable");
                std::size_t size{}; const auto status = storage_->read(storage_->user,anomaly::sdk::StringView(relative),{},&size);
                if (status.code != 0 && status.code != ANOMALY_STATUS_V1_BUFFER_TOO_SMALL) throw std::runtime_error("Blueprint storage read failed");
                blueprint_file::Require(size >= blueprint_file::HeaderSize && size <= blueprint_file::MaximumBytes+blueprint_file::HeaderSize);
                bytes.resize(size);
                if (storage_->read(storage_->user,anomaly::sdk::StringView(relative),{bytes.data(),bytes.size()},&size).code != 0 || size != bytes.size())
                    throw std::runtime_error("Blueprint storage read failed");
            } else {
                std::ifstream file(path,std::ios::binary|std::ios::ate);
                if (!file) throw std::runtime_error("Blueprint file open failed");
                const auto size = file.tellg();
                blueprint_file::Require(size >= static_cast<std::streamoff>(blueprint_file::HeaderSize) && size <= static_cast<std::streamoff>(blueprint_file::MaximumBytes+blueprint_file::HeaderSize));
                bytes.resize(static_cast<std::size_t>(size)); file.seekg(0);
                if (!file.read(reinterpret_cast<char*>(bytes.data()),size)) throw std::runtime_error("Blueprint file read failed");
            }
            blueprint = std::make_shared<const Blueprint>(blueprint_file::Decode(bytes));
        }
        auto next = std::make_shared<Snapshot>(); next->blueprint = std::move(blueprint); next->file_size = bytes.size();
        next->path = std::move(job.path);
        next->message = exporting ? localizer_->Text("blueprint.exported","Blueprint exported") : localizer_->Text("blueprint.imported","Blueprint imported");
        next->revision = State()->revision + 1;
        const auto completed_path = next->path;
        state_.store(std::move(next));
        if (exporting) {
            std::string dir;
            std::vector<std::string> extra;
            { std::scoped_lock lock(scan_mutex_); dir = scan_dir_; extra = scan_extra_; }
            if (std::find(extra.begin(), extra.end(), completed_path) == extra.end()) extra.push_back(completed_path);
            ScanDirectory(local ? dir : completed_path, std::move(extra));
        }
    }
    static void PopulateFileSummary(const std::filesystem::path& path, LibraryEntry& out) noexcept {
        constexpr std::size_t kMaxSummaryBytes = 2u * 1024u * 1024u;
        try {
            std::ifstream file(path, std::ios::binary | std::ios::ate);
            if (!file) return;
            const auto size = file.tellg();
            if (size < 0) return;
            out.bytes = static_cast<std::size_t>(size);
            if (size < static_cast<std::streamoff>(blueprint_file::HeaderSize) ||
                size > static_cast<std::streamoff>(std::min<std::size_t>(kMaxSummaryBytes, blueprint_file::MaximumBytes + blueprint_file::HeaderSize))) return;
            std::vector<std::uint8_t> bytes(out.bytes);
            file.seekg(0);
            if (!file.read(reinterpret_cast<char*>(bytes.data()), size)) return;
            SummarizeBlueprint(blueprint_file::Decode(bytes, blueprint_file::SummaryMemoryLimit), out);
        } catch (...) {}
    }
    void PopulateStorageSummary(const std::string& relative, LibraryEntry& out) const noexcept {
        constexpr std::size_t kMaxSummaryBytes = 2u * 1024u * 1024u;
        if (!storage_ || !storage_->read) return;
        try {
            std::size_t size{};
            const auto status = storage_->read(storage_->user, anomaly::sdk::StringView(relative), {}, &size);
            if (status.code != 0 && status.code != ANOMALY_STATUS_V1_BUFFER_TOO_SMALL) return;
            out.bytes = size;
            if (size < blueprint_file::HeaderSize ||
                size > std::min<std::size_t>(kMaxSummaryBytes, blueprint_file::MaximumBytes + blueprint_file::HeaderSize)) return;
            std::vector<std::uint8_t> bytes(size);
            if (storage_->read(storage_->user, anomaly::sdk::StringView(relative), {bytes.data(), bytes.size()}, &size).code != 0 || size != bytes.size()) return;
            SummarizeBlueprint(blueprint_file::Decode(bytes, blueprint_file::SummaryMemoryLimit), out);
        } catch (...) {}
    }
    static void ANOMALY_CALL RunScan(void* raw, AnomalyGenerationHandleV1) noexcept {
        auto& self = *static_cast<BlueprintFiles*>(raw);
        try { self.Scan(); } catch (...) {}
    }
    void Scan() {
        std::shared_ptr<LibrarySnapshot> result;
        try {
            std::string dir;
            std::vector<std::string> extra;
            { std::scoped_lock lock(scan_mutex_); dir = scan_dir_; extra = scan_extra_; scan_pending_ = false; }
            result = std::make_shared<LibrarySnapshot>();
            result->directory = dir;
            std::unordered_set<std::string> scanned_paths;
            if (!dir.empty()) {
                const auto root = std::filesystem::path(std::u8string_view(reinterpret_cast<const char8_t*>(dir.data()), dir.size()));
                std::error_code ec;
                if (std::filesystem::is_directory(root, ec) && !ec) {
                    for (const auto& entry : std::filesystem::directory_iterator(root, std::filesystem::directory_options::skip_permission_denied, ec)) {
                        if (ec) break;
                        if (!entry.is_regular_file(ec) || ec) { ec.clear(); continue; }
                        auto ext = entry.path().extension().wstring();
                        for (auto& ch : ext) if (ch >= L'A' && ch <= L'Z') ch += L'a' - L'A';
                        if (ext != L".anobp") continue;
                        const auto u8name = entry.path().filename().u8string();
                        const auto u8full = entry.path().u8string();
                        if (u8full.size() > 4096) continue;
                        const auto fsize = entry.file_size(ec);
                        if (ec) { ec.clear(); continue; }
                        LibraryEntry item;
                        item.name.assign(reinterpret_cast<const char*>(u8name.data()), u8name.size());
                        item.path.assign(reinterpret_cast<const char*>(u8full.data()), u8full.size());
                        item.bytes = static_cast<std::size_t>(fsize);
                        PopulateFileSummary(entry.path(), item);
                        scanned_paths.insert(item.path);
                        result->entries.push_back(std::move(item));
                        if (result->entries.size() >= 256) break;
                    }
                }
            }
            for (const auto& extra_path : extra) {
                if (!BlueprintFilePath(extra_path) || scanned_paths.contains(extra_path) || result->extra_summaries.contains(extra_path)) continue;
                try {
                    const auto p = std::filesystem::path(std::u8string_view(reinterpret_cast<const char8_t*>(extra_path.data()), extra_path.size()));
                    LibraryEntry item;
                    const auto u8name = p.filename().u8string();
                    item.name.assign(reinterpret_cast<const char*>(u8name.data()), u8name.size());
                    item.path = extra_path;
                    if (!p.has_parent_path()) PopulateStorageSummary(extra_path, item);
                    else if (p.is_absolute()) PopulateFileSummary(p, item);
                    if (item.summary_valid || item.bytes > 0) result->extra_summaries.emplace(extra_path, std::move(item));
                } catch (...) {}
            }
            std::sort(result->entries.begin(), result->entries.end(), LibraryEntryLess);
        } catch (...) {
            result = std::make_shared<LibrarySnapshot>(*library_.load());
        }
        std::scoped_lock lock(scan_mutex_);
        result->busy = false;
        library_.store(std::move(result));
        if (std::exchange(scan_pending_, false)) StartScanLocked();
    }
    static void Write(const std::filesystem::path& path,std::span<const std::uint8_t> bytes) {
        const auto staging = path.wstring()+L".part-"+std::to_wstring(GetCurrentProcessId());
        const auto file = CreateFileW(staging.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
        if (file == INVALID_HANDLE_VALUE) throw std::runtime_error("Blueprint staging failed");
        DWORD written{};
        const bool saved = WriteFile(file,bytes.data(),static_cast<DWORD>(bytes.size()),&written,nullptr) && written == bytes.size() && FlushFileBuffers(file);
        CloseHandle(file);
        const bool committed = saved && MoveFileExW(staging.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH);
        if (!committed) { DeleteFileW(staging.c_str()); throw std::runtime_error("Blueprint file write failed"); }
    }
    const AnomalySchedulerServiceV1* scheduler_{};
    const AnomalyStorageServiceV1* storage_{};
    const anomaly::sdk::Localizer* localizer_{};
    std::mutex mutex_;
    std::atomic<std::shared_ptr<const Snapshot>> state_{std::make_shared<const Snapshot>()};
    std::mutex scan_mutex_;
    std::string scan_dir_;
    std::vector<std::string> scan_extra_;
    bool scan_pending_{};
    std::atomic<std::shared_ptr<const LibrarySnapshot>> library_{std::make_shared<const LibrarySnapshot>()};
};
}
