#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <shobjidl.h>
#include <wrl/client.h>
#include <atomic>
#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

namespace camera_capture {
// The native dialog has its own STA and message loop. It never blocks Game,
// Render or the host Worker, and Stop closes and joins it before DLL unload.
class FilePicker {
public:
    enum class Kind { import_route,export_route,video,photo };
    struct Result { Kind kind; std::string path; bool failed{}; };
    ~FilePicker() { Stop(); }
    bool Busy() const { return busy_.load(); }
    void Open(Kind kind,std::string current,std::string title,std::string file_type) {
        {
            std::scoped_lock lock(mutex_);
            if (Busy()) return;
            if (!thread_.joinable()) thread_ = std::jthread([this](std::stop_token stop) { Run(stop); });
            result_.reset();
            request_ = Request{kind,std::move(current),std::move(title),std::move(file_type)};
            busy_ = true;
        }
        ready_.notify_one();
    }
    std::optional<Result> Take() { std::scoped_lock lock(mutex_); auto result = std::move(result_); result_.reset(); return result; }
    bool Stop(std::uint32_t timeout_ms=1000) noexcept {
        if(!thread_.joinable()) return true;
        thread_.request_stop();
        const auto deadline=GetTickCount64()+timeout_ms;
        // Shell dialogs filter their modal message loop. A timer belonging to
        // a separate message-only window may never run there. Send cancellation
        // to the dialog on our own STA, and cover creation racing with Stop.
        while(WaitForSingleObject(thread_.native_handle(),0)!=WAIT_OBJECT_0) {
            if(const auto thread=thread_id_.load()) EnumThreadWindows(thread,[](HWND window,LPARAM)->BOOL {
                if(IsWindowVisible(window)) PostMessageW(window,WM_CLOSE,0,0);
                return TRUE;
            },0);
            const auto now=GetTickCount64();if(now>=deadline) return false;
            if(WaitForSingleObject(thread_.native_handle(),static_cast<DWORD>((std::min)(20ULL,deadline-now)))==WAIT_OBJECT_0) break;
        }
        thread_.join();
        request_.reset();
        busy_=false;
        return true;
    }
private:
    struct Request { Kind kind; std::string current,title,file_type; };
    void Run(std::stop_token stop) {
        thread_id_=GetCurrentThreadId();
        std::unique_lock lock(mutex_);
        while (ready_.wait(lock,stop,[this] { return request_.has_value(); })) {
            auto request=std::move(*request_);
            request_.reset();
            lock.unlock();
            Result result{request.kind};
            try { result.path=Choose(request.kind,request.current,request.title,request.file_type,stop); }
            catch (...) { result.failed=true; }
            lock.lock();
            result_=std::move(result);
            busy_=false;
        }
        thread_id_=0;
    }
    static std::wstring Wide(std::string_view value) {
        const auto count = MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,value.data(),static_cast<int>(value.size()),nullptr,0);
        std::wstring result(count,L'\0'); if (count) MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,value.data(),static_cast<int>(value.size()),result.data(),count); return result;
    }
    struct Apartment {
        HRESULT result = CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED|COINIT_DISABLE_OLE1DDE);
        ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
    };
    static std::string Choose(Kind kind,std::string_view current,std::string_view title,std::string_view file_type,std::stop_token stop) {
        Apartment apartment; if (FAILED(apartment.result)) throw std::runtime_error("Dialog COM apartment unavailable");
        Microsoft::WRL::ComPtr<IFileDialog> dialog;
        if (FAILED(CoCreateInstance(kind==Kind::import_route?CLSID_FileOpenDialog:CLSID_FileSaveDialog,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&dialog)))) throw std::runtime_error("File dialog unavailable");
        DWORD options{}; if (FAILED(dialog->GetOptions(&options))) throw std::runtime_error("File dialog options unavailable");
        options |= FOS_FORCEFILESYSTEM|FOS_PATHMUSTEXIST|FOS_NOCHANGEDIR;
        options |= kind == Kind::import_route ? FOS_FILEMUSTEXIST : FOS_OVERWRITEPROMPT;
        if (FAILED(dialog->SetOptions(options))) throw std::runtime_error("File dialog options rejected");
        const auto caption = Wide(title),type = Wide(file_type);
        dialog->SetTitle(caption.c_str());
        {
            const auto pattern=kind==Kind::video?L"*.mp4":kind==Kind::photo?L"*.png":L"*.json";
            const COMDLG_FILTERSPEC filters[]{{type.c_str(),pattern}};
            dialog->SetFileTypes(1,filters); dialog->SetDefaultExtension(pattern+2);
        }
        const std::filesystem::path path(Wide(current));
        if (path.has_parent_path()) {
            Microsoft::WRL::ComPtr<IShellItem> folder;
            if (SUCCEEDED(SHCreateItemFromParsingName(path.parent_path().c_str(),nullptr,IID_PPV_ARGS(&folder)))) dialog->SetFolder(folder.Get());
        }
        dialog->SetFileName(path.filename().c_str());
        if (stop.stop_requested()) return {};
        const auto shown = dialog->Show(nullptr);
        if (shown == HRESULT_FROM_WIN32(ERROR_CANCELLED) || stop.stop_requested()) return {};
        if (FAILED(shown)) throw std::runtime_error("File dialog failed");
        Microsoft::WRL::ComPtr<IShellItem> selected;
        if (FAILED(dialog->GetResult(&selected))) throw std::runtime_error("File dialog selection unavailable");
        PWSTR raw{};
        if (FAILED(selected->GetDisplayName(SIGDN_FILESYSPATH,&raw))) throw std::runtime_error("File dialog path unavailable");
        const std::filesystem::path chosen(raw); CoTaskMemFree(raw);
        const auto utf8 = chosen.u8string(); return {reinterpret_cast<const char*>(utf8.data()),utf8.size()};
    }
    std::mutex mutex_;
    std::condition_variable_any ready_;
    std::optional<Request> request_;
    std::optional<Result> result_;
    std::atomic<bool> busy_{};
    std::atomic<DWORD> thread_id_{};
    std::jthread thread_;
};
}
