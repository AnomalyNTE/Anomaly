#pragma once
#include "route_document.hpp"
#include <anomaly/sdk/cpp.hpp>
#include <anomaly/sdk/localization.hpp>
#include <Windows.h>
#include <objbase.h>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>

namespace camera_director {
class RouteFiles {
public:
    struct Result {
        std::uint64_t id{};
        bool importing{},ok{};
        std::string path,error;
        std::optional<RouteDocument> route;
    };
    void Initialize(const AnomalyHostApiV1* host,const anomaly::sdk::Localizer& localizer) {
        scheduler_=anomaly::sdk::Host(host).QuerySized<AnomalySchedulerServiceV1>(ANOMALY_SCHEDULER_SERVICE_V1_ID);localizer_=&localizer;
    }
    bool Busy() const { std::scoped_lock lock(mutex_); return busy_ || result_.has_value(); }
    void Begin(std::uint64_t id,bool importing,std::string path,RouteDocument document,bool overwrite=false) {
        const auto resolved=LocalJsonPath(path);
        std::scoped_lock lock(mutex_);
        if(busy_ || result_) throw std::runtime_error(Text("file.busy","A route file operation is already running"));
        pending_={id,importing,false,std::move(path)};document_=std::move(document);path_=resolved;overwrite_=overwrite;busy_=true;
        AnomalyGenerationHandleV1 task{};
        if(!scheduler_ || scheduler_->schedule(scheduler_->user,0,Work,this,&task).code) {busy_=false;throw std::runtime_error(Text("file.worker","Route file worker unavailable"));}
    }
    std::optional<Result> Take() { std::scoped_lock lock(mutex_); auto result=std::move(result_); result_.reset(); return result; }
private:
    std::string Text(const char* key,const char* fallback) const {return localizer_->Text(key,fallback);}
    std::filesystem::path LocalJsonPath(std::string_view path) const {
        const auto invalid=[&]()->std::filesystem::path {throw std::runtime_error(Text("file.invalid_path","Choose a local .json route file; network, device and alternate-stream paths are not supported"));};
        if(path.empty() || path.size()>4096 || std::any_of(path.begin(),path.end(),[](unsigned char c){return c<32;})) return invalid();
        const auto count=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,path.data(),static_cast<int>(path.size()),nullptr,0);
        if(!count) return invalid();
        std::wstring wide(count,L'\0');MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,path.data(),static_cast<int>(path.size()),wide.data(),count);
        std::replace(wide.begin(),wide.end(),L'/',L'\\');
        if(wide.starts_with(L"\\\\")) return invalid();
        const auto size=GetFullPathNameW(wide.c_str(),0,nullptr,nullptr);if(!size) return invalid();
        std::wstring full(size,L'\0');const auto written=GetFullPathNameW(wide.c_str(),size,full.data(),nullptr);
        if(!written || written>=size) return invalid();full.resize(written);
        if(full.size()<8 || full[1]!=L':' || full[2]!=L'\\' || full.find(L':',2)!=std::wstring::npos) return invalid();
        auto extension=std::filesystem::path(full).extension().wstring();
        for(auto& c:extension) if(c>=L'A' && c<=L'Z') c+=L'a'-L'A';
        if(extension!=L".json") return invalid();
        return std::filesystem::path(L"\\\\?\\"+full);
    }
    RouteDocument Read(const std::filesystem::path& path) const {
        std::ifstream file(path,std::ios::binary|std::ios::ate);const auto size=file.tellg();
        if(!file || size<=0 || size>1024*1024) throw std::runtime_error(Text("file.size","Route file must contain at most 1 MiB of JSON"));
        std::string bytes(static_cast<std::size_t>(size),'\0');file.seekg(0);
        if(!file.read(bytes.data(),size)) throw std::runtime_error(Text("file.read","Could not read route file"));
        return DecodeRouteDocument(nlohmann::json::parse(bytes));
    }
    void Write(const std::filesystem::path& path,const RouteDocument& document,bool overwrite) const {
        if(std::filesystem::exists(path)) {
            if(!overwrite) throw std::runtime_error(Text("file.exists","Route file already exists; explicitly allow overwrite to replace it"));
            // Explicit overwrite applies to camera routes, never unrelated JSON.
            try {Read(path);}catch(...) {throw std::runtime_error(Text("file.not_route","The existing file is not a valid camera route and will not be replaced"));}
        }
        const auto bytes=EncodeRouteDocument(document).dump(2)+"\n";
        GUID guid{};wchar_t name[40]{};
        if(FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid,name,40)) throw std::runtime_error(Text("file.write","Could not write route file"));
        const auto temporary=path.parent_path()/(std::wstring(L".camera-route-")+name+L".tmp");
        HANDLE file=CreateFileW(temporary.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(file==INVALID_HANDLE_VALUE) throw std::runtime_error(Text("file.write","Could not write route file"));
        try {
            DWORD written{};
            if(!WriteFile(file,bytes.data(),static_cast<DWORD>(bytes.size()),&written,nullptr) || written!=bytes.size() || !FlushFileBuffers(file))
                throw std::runtime_error(Text("file.write","Could not write route file"));
            CloseHandle(file);file=INVALID_HANDLE_VALUE;
            const DWORD flags=MOVEFILE_WRITE_THROUGH|(overwrite?MOVEFILE_REPLACE_EXISTING:0);
            if(!MoveFileExW(temporary.c_str(),path.c_str(),flags)) throw std::runtime_error(Text("file.replace","Could not publish route file; the target may already exist"));
        } catch(...) {if(file!=INVALID_HANDLE_VALUE) CloseHandle(file);DeleteFileW(temporary.c_str());throw;}
    }
    static void ANOMALY_CALL Work(void* raw,AnomalyGenerationHandleV1) noexcept {
        auto& self=*static_cast<RouteFiles*>(raw);
        Result result;RouteDocument document;std::filesystem::path path;bool overwrite{};
        {std::scoped_lock lock(self.mutex_);result=self.pending_;document=self.document_;path=self.path_;overwrite=self.overwrite_;}
        try {
            const auto drive=path.native().substr(4,3);
            if(GetDriveTypeW(drive.c_str())==DRIVE_REMOTE) throw std::runtime_error(self.Text("file.invalid_path","Choose a local .json route file; network, device and alternate-stream paths are not supported"));
            if(result.importing) result.route=self.Read(path);else self.Write(path,document,overwrite);
            result.ok=true;
        } catch(const std::exception& error) { result.error=error.what(); }
          catch(...) {result.error=self.Text("file.failed","Route file operation failed");}
        { std::scoped_lock lock(self.mutex_); self.result_=std::move(result); self.busy_=false; }
    }
    const AnomalySchedulerServiceV1* scheduler_{};
    const anomaly::sdk::Localizer* localizer_{};
    mutable std::mutex mutex_;
    bool busy_{},overwrite_{};
    Result pending_;
    RouteDocument document_;
    std::filesystem::path path_;
    std::optional<Result> result_;
};
}
