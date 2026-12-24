#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <string>

namespace camera_capture {
// Each plugin lives in its own DLL. Keep a single writer for world time
// across both DLLs from the first saved value through the final restore.
class ClockLease {
public:
    ClockLease()=default;
    ClockLease(const ClockLease&)=delete;
    ~ClockLease(){Release();}
    bool Acquire() {
        const auto name=L"Local\\Anomaly.CaptureClock."+std::to_wstring(GetCurrentProcessId());
        SetLastError(ERROR_SUCCESS);
        const auto event=CreateEventW(nullptr,TRUE,FALSE,name.c_str());
        if(!event) return false;
        if(GetLastError()==ERROR_ALREADY_EXISTS) {CloseHandle(event);return false;}
        handle_=event;
        return true;
    }
    void Release() {if(handle_) {CloseHandle(handle_);handle_=nullptr;}}
private:
    HANDLE handle_{};
};
}
