#pragma once
#include "blueprint_preview.hpp"
#include <anomaly/sdk/cpp.hpp>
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
    };
    void Initialize(const AnomalyHostApiV1* host,const anomaly::sdk::Localizer& localizer) {
        const anomaly::sdk::Host api(host); localizer_ = &localizer;
        scheduler_ = api.Query<AnomalySchedulerServiceV1>(ANOMALY_SCHEDULER_SERVICE_V1_ID).get();
        storage_ = api.Query<AnomalyStorageServiceV1>(ANOMALY_STORAGE_SERVICE_V1_ID).get();
    }
    std::shared_ptr<const Snapshot> State() const { return state_.load(); }
    void Import(std::string path) { Submit(std::move(path),{},{},{}); }
    void Export(std::string path,std::vector<LiveItem> items,std::string world,GroupNames names = {}) { Submit(std::move(path),std::move(items),std::move(world),std::move(names)); }
private:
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
        auto next = std::make_shared<Snapshot>(*State()); next->busy = false; next->message = std::move(message); state_.store(next);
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
        state_.store(std::move(next));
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
};
}
