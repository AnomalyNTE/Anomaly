#pragma once
#include <Windows.h>
#include <shobjidl.h>
#include <wrl/client.h>
#include <atomic>
#include <filesystem>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

namespace creative_mode {
// The native dialog has its own STA and message loop. It never blocks Game,
// Render or the host Worker, and Stop closes and joins it before DLL unload.
class BlueprintPicker {
public:
    enum class Kind { file,folder };
    struct Result { Kind kind; std::string path; bool failed{}; };
    ~BlueprintPicker() { Stop(); }
    bool Busy() const { return busy_.load(); }
    void Open(Kind kind,std::string current,std::string title,std::string file_type) {
        if (Busy()) return;
        if (thread_.joinable()) thread_.join();
        { std::scoped_lock lock(mutex_); result_.reset(); }
        busy_ = true;
        try {
            thread_ = std::jthread([this,kind,current=std::move(current),title=std::move(title),file_type=std::move(file_type)](std::stop_token stop) {
                Result result{kind};
                try { result.path = Choose(kind,current,title,file_type,stop); }
                catch (...) { result.failed = true; }
                { std::scoped_lock lock(mutex_); result_ = std::move(result); }
                busy_ = false;
            });
        } catch (...) { busy_ = false; throw; }
    }
    std::optional<Result> Take() { std::scoped_lock lock(mutex_); auto result = std::move(result_); result_.reset(); return result; }
    void Stop() noexcept { if (thread_.joinable()) { thread_.request_stop(); thread_.join(); } }
private:
    static std::wstring Wide(std::string_view value) {
        const auto count = MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,value.data(),static_cast<int>(value.size()),nullptr,0);
        std::wstring result(count,L'\0'); if (count) MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,value.data(),static_cast<int>(value.size()),result.data(),count); return result;
    }
    struct Apartment {
        HRESULT result = CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED|COINIT_DISABLE_OLE1DDE);
        ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
    };
    struct CancelTimer {
        IFileDialog* dialog;
        std::stop_token stop;
        HWND window{};
        CancelTimer(IFileDialog* dialog,std::stop_token stop) : dialog(dialog),stop(stop) {
            window = CreateWindowExW(0,L"STATIC",L"",0,0,0,0,0,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),nullptr);
            if (!window) throw std::runtime_error("Dialog cancellation window unavailable");
            SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(this));
            if (!SetTimer(window,1,50,[](HWND window,UINT,UINT_PTR,DWORD) {
                auto* self = reinterpret_cast<CancelTimer*>(GetWindowLongPtrW(window,GWLP_USERDATA));
                if (self && self->stop.stop_requested()) static_cast<void>(self->dialog->Close(HRESULT_FROM_WIN32(ERROR_CANCELLED)));
            })) { DestroyWindow(window); window = nullptr; throw std::runtime_error("Dialog cancellation timer unavailable"); }
        }
        ~CancelTimer() { if (window) { SetWindowLongPtrW(window,GWLP_USERDATA,0); KillTimer(window,1); DestroyWindow(window); } }
    };
    static std::string Choose(Kind kind,std::string_view current,std::string_view title,std::string_view file_type,std::stop_token stop) {
        Apartment apartment; if (FAILED(apartment.result)) throw std::runtime_error("Dialog COM apartment unavailable");
        Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&dialog)))) throw std::runtime_error("File dialog unavailable");
        DWORD options{}; if (FAILED(dialog->GetOptions(&options))) throw std::runtime_error("File dialog options unavailable");
        options |= FOS_FORCEFILESYSTEM|FOS_PATHMUSTEXIST|FOS_NOCHANGEDIR;
        options |= kind == Kind::folder ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST;
        if (FAILED(dialog->SetOptions(options))) throw std::runtime_error("File dialog options rejected");
        const auto caption = Wide(title),type = Wide(file_type);
        dialog->SetTitle(caption.c_str());
        if (kind == Kind::file) {
            const COMDLG_FILTERSPEC filters[]{{type.c_str(),L"*.anobp"}};
            dialog->SetFileTypes(1,filters); dialog->SetDefaultExtension(L"anobp");
        }
        const std::filesystem::path path(Wide(current));
        if (path.has_parent_path()) {
            Microsoft::WRL::ComPtr<IShellItem> folder;
            if (SUCCEEDED(SHCreateItemFromParsingName(path.parent_path().c_str(),nullptr,IID_PPV_ARGS(&folder)))) dialog->SetFolder(folder.Get());
        }
        if (kind == Kind::file) dialog->SetFileName(path.filename().c_str());
        if (stop.stop_requested()) return {};
        CancelTimer timer(dialog.Get(),stop);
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
    std::optional<Result> result_;
    std::atomic<bool> busy_{};
    std::jthread thread_;
};
}
