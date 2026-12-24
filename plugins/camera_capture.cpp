#include <Windows.h>
#include <d3d12.h>
#include <anomaly/plugin_camera_capture.hpp>
namespace camera_capture {
bool InvokeNative(Address entry, Address receiver, Address function, void* parameters,std::uint32_t* fault_code) noexcept {
    __try {
        reinterpret_cast<void(__fastcall*)(void*, void*, void*)>(entry)(
            reinterpret_cast<void*>(receiver), reinterpret_cast<void*>(function), parameters);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { if (fault_code) *fault_code = GetExceptionCode(); return false; }
}
bool InvokeAccessor(Address entry,Address receiver,Address* result) noexcept {
    __try { *result = reinterpret_cast<Address(__fastcall*)(Address)>(entry)(receiver); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool ExportSharedNative(Address resource,Address* shared_handle) noexcept {
    __try {
        ID3D12Device* device{};
        auto* texture = reinterpret_cast<ID3D12Resource*>(resource);
        if (FAILED(texture->GetDevice(__uuidof(ID3D12Device),reinterpret_cast<void**>(&device))) || !device) return false;
        HANDLE shared{};
        const auto result = device->CreateSharedHandle(texture,nullptr,GENERIC_ALL,nullptr,&shared);
        device->Release();
        if (FAILED(result)) return false;
        *shared_handle = reinterpret_cast<Address>(shared); return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void CloseSharedNative(Address shared_handle) noexcept {
    if (shared_handle) CloseHandle(reinterpret_cast<HANDLE>(shared_handle));
}

}
