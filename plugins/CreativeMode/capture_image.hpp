#pragma once
#include <Windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <span>
#include <cstdint>
#include <string>
#include <vector>

namespace creative_mode::capture_image {
// Worker only. The stream is memory-backed; screenshots never touch disk.
inline std::vector<std::uint8_t> Png(std::span<std::uint8_t> rgba,std::uint32_t width,std::uint32_t height) {
    const auto initialized = CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    struct Apartment { bool owned; ~Apartment() { if (owned) CoUninitialize(); } } apartment{SUCCEEDED(initialized)};
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE) return {};
    using Microsoft::WRL::ComPtr;
    ComPtr<IWICImagingFactory> factory; ComPtr<IStream> stream;
    ComPtr<IWICBitmapEncoder> encoder; ComPtr<IWICBitmapFrameEncode> frame;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory))) ||
        FAILED(CreateStreamOnHGlobal(nullptr,TRUE,&stream)) ||
        FAILED(factory->CreateEncoder(GUID_ContainerFormatPng,nullptr,&encoder)) ||
        FAILED(encoder->Initialize(stream.Get(),WICBitmapEncoderNoCache)) ||
        FAILED(encoder->CreateNewFrame(&frame,nullptr)) || FAILED(frame->Initialize(nullptr)) ||
        FAILED(frame->SetSize(width,height))) return {};
    GUID format = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetPixelFormat(&format)) || format != GUID_WICPixelFormat32bppBGRA) return {};
    for (std::size_t i = 0; i < rgba.size(); i += 4) std::swap(rgba[i],rgba[i+2]);
    if (
        FAILED(frame->WritePixels(height,width*4,static_cast<UINT>(rgba.size()),rgba.data())) ||
        FAILED(frame->Commit()) || FAILED(encoder->Commit())) return {};
    STATSTG stat{};
    if (FAILED(stream->Stat(&stat,STATFLAG_NONAME)) || stat.cbSize.QuadPart <= 0 || stat.cbSize.QuadPart > 12*1024*1024) return {};
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(stat.cbSize.QuadPart));
    LARGE_INTEGER start{}; ULONG count{};
    if (FAILED(stream->Seek(start,STREAM_SEEK_SET,nullptr)) || FAILED(stream->Read(bytes.data(),static_cast<ULONG>(bytes.size()),&count)) || count != bytes.size()) return {};
    return bytes;
}
inline std::string Base64(std::span<const std::uint8_t> bytes) {
    constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string result; result.reserve((bytes.size()+2)/3*4);
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const unsigned a = bytes[i],b = i+1 < bytes.size() ? bytes[i+1] : 0,c = i+2 < bytes.size() ? bytes[i+2] : 0;
        result.push_back(alphabet[a>>2]); result.push_back(alphabet[((a&3)<<4)|(b>>4)]);
        result.push_back(i+1 < bytes.size() ? alphabet[((b&15)<<2)|(c>>6)] : '=');
        result.push_back(i+2 < bytes.size() ? alphabet[c&63] : '=');
    }
    return result;
}
}
