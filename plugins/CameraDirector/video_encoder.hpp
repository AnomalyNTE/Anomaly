#pragma once
#include <Windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

namespace camera_director {
// A session belongs to one Worker thread, including destruction. Game and
// Render pass owned RGBA frames to that worker; they never call this writer.
class VideoEncoder final {
public:
    VideoEncoder() = default;
    VideoEncoder(const VideoEncoder&) = delete;
    VideoEncoder& operator=(const VideoEncoder&) = delete;
    ~VideoEncoder() { Cancel(); }

    void Begin(std::string_view path,std::uint32_t width,std::uint32_t height,
               std::uint32_t fps,std::uint32_t bitrate) {
        if (writer_) throw std::runtime_error("A camera video is already being encoded");
        if (width < 64 || width > 3840 || height < 64 || height > 2160 ||
            width%2 || height%2 || !fps || fps > 60 || bitrate < 100000 || bitrate > 100000000)
            throw std::runtime_error("Invalid camera video dimensions, frame rate or bitrate");
        path_ = AbsolutePath(path);
        output_path_ = Utf8(path_);
        frames_ = 0;
        width_ = width; height_ = height; fps_ = fps;
        try {
            const auto apartment = CoInitializeEx(nullptr,COINIT_MULTITHREADED);
            if (FAILED(apartment) && apartment != RPC_E_CHANGED_MODE) Check(apartment,"Initialize video COM");
            apartment_owned_ = SUCCEEDED(apartment);
            Check(MFStartup(MF_VERSION),"Initialize video encoding");
            foundation_owned_ = true;
            // Atomic create-new preserves existing user files, including when
            // another process creates the destination at the same time.
            Check(MFCreateFile(MF_ACCESSMODE_WRITE,MF_OPENMODE_FAIL_IF_EXIST,MF_FILEFLAGS_NONE,
                              path_.c_str(),&stream_),"Create camera video file");
            partial_owned_ = true;
            Microsoft::WRL::ComPtr<IMFAttributes> attributes;
            Check(MFCreateAttributes(&attributes,2),"Create video encoder attributes");
            Check(attributes->SetGUID(MF_TRANSCODE_CONTAINERTYPE,MFTranscodeContainerType_MPEG4),"Set MP4 container");
            Check(attributes->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS,TRUE),"Enable video encoder transforms");
            Check(MFCreateSinkWriterFromURL(nullptr,stream_.Get(),attributes.Get(),&writer_),"Create MP4 encoder");

            Microsoft::WRL::ComPtr<IMFMediaType> output;
            Check(MFCreateMediaType(&output),"Create encoded video type");
            Check(output->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video),"Set encoded video type");
            Check(output->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_H264),"Set H.264 codec");
            Check(output->SetUINT32(MF_MT_AVG_BITRATE,bitrate),"Set video bitrate");
            SetFormat(*output.Get());
            Check(writer_->AddStream(output.Get(),&stream_index_),"Add video stream");

            Microsoft::WRL::ComPtr<IMFMediaType> input;
            Check(MFCreateMediaType(&input),"Create raw video type");
            Check(input->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video),"Set raw video type");
            Check(input->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_RGB32),"Set raw video pixel format");
            SetFormat(*input.Get());
            // MF RGB32 is BGRX in memory. Positive stride explicitly describes
            // the top-down packed pixels supplied by texture readback.
            Check(input->SetUINT32(MF_MT_DEFAULT_STRIDE,width_*4),"Set raw video stride");
            Check(input->SetUINT32(MF_MT_SAMPLE_SIZE,width_*height_*4),"Set raw video frame size");
            Check(input->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES,TRUE),"Set raw video frame layout");
            Check(input->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT,TRUE),"Set raw video sample independence");
            Check(writer_->SetInputMediaType(stream_index_,input.Get(),nullptr),"Configure video pixel conversion");
            Check(writer_->BeginWriting(),"Start camera video encoding");
        } catch (...) { Cancel(); throw; }
    }

    // Input is tightly packed, top-down RGBA8 from anomaly.texture readback.
    // Convert channels directly into the sample buffer, retaining no frame queue.
    void WriteFrame(std::span<const std::uint8_t> rgba) {
        const auto bytes = static_cast<std::size_t>(width_)*height_*4;
        if (!writer_ || rgba.size() != bytes)
            throw std::runtime_error("Invalid camera video frame");
        Microsoft::WRL::ComPtr<IMFMediaBuffer> buffer;
        Microsoft::WRL::ComPtr<IMFSample> sample;
        Check(MFCreateMemoryBuffer(static_cast<DWORD>(bytes),&buffer),"Allocate camera video frame");
        BYTE* pixels{};
        Check(buffer->Lock(&pixels,nullptr,nullptr),"Map camera video frame");
        for (std::size_t i = 0; i < bytes; i += 4) {
            pixels[i] = rgba[i+2]; pixels[i+1] = rgba[i+1]; pixels[i+2] = rgba[i]; pixels[i+3] = 255;
        }
        Check(buffer->Unlock(),"Unmap camera video frame");
        Check(buffer->SetCurrentLength(static_cast<DWORD>(bytes)),"Set camera video frame bytes");
        Check(MFCreateSample(&sample),"Create camera video sample");
        Check(sample->AddBuffer(buffer.Get()),"Attach camera video frame");
        // Adjacent rational timestamps avoid cumulative rounding drift at rates
        // such as 29 fps; the MP4 sink rounds them to its container timescale.
        const auto start = Timestamp(frames_),end = Timestamp(frames_+1);
        Check(sample->SetSampleTime(start),"Set camera video timestamp");
        Check(sample->SetSampleDuration(end-start),"Set camera video frame duration");
        Check(writer_->WriteSample(stream_index_,sample.Get()),"Encode camera video frame");
        ++frames_;
    }

    void Finish() {
        if (!writer_ || !frames_) {
            Cancel();
            throw std::runtime_error("A camera video requires at least one frame");
        }
        const auto result = writer_->Finalize();
        if (FAILED(result)) { Cancel(); Check(result,"Finalize camera video"); }
        // The MPEG4 sink finalizes and closes its byte stream. A second Flush
        // or Close after Finalize can return E_INVALIDARG on that closed stream.
        writer_.Reset();
        stream_.Reset();
        partial_owned_ = false;
        Shutdown();
    }

    void Cancel() noexcept {
        writer_.Reset();
        if (stream_) { static_cast<void>(stream_->Close()); stream_.Reset(); }
        if (partial_owned_) { static_cast<void>(DeleteFileW(path_.c_str())); partial_owned_ = false; }
        Shutdown();
    }
    std::uint64_t Frames() const noexcept { return frames_; }
    const std::string& OutputPath() const noexcept { return output_path_; }

private:
    static void Check(HRESULT result,const char* operation) {
        if (SUCCEEDED(result)) return;
        constexpr char digits[] = "0123456789ABCDEF";
        std::string detail = std::string(operation)+" failed (HRESULT 0x";
        for (int shift = 28; shift >= 0; shift -= 4) detail += digits[(static_cast<std::uint32_t>(result)>>shift)&15];
        throw std::runtime_error(detail+")");
    }
    static std::wstring AbsolutePath(std::string_view path) {
        if (path.empty() || path.size() > 4096 || path.find('\0') != std::string_view::npos)
            throw std::runtime_error("Invalid camera video path");
        const auto size = MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,path.data(),static_cast<int>(path.size()),nullptr,0);
        if (!size) throw std::runtime_error("Invalid UTF-8 camera video path");
        std::wstring wide(size,L'\0');
        MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,path.data(),static_cast<int>(path.size()),wide.data(),size);
        if (wide.size() < 5 || _wcsicmp(wide.c_str()+wide.size()-4,L".mp4") != 0)
            throw std::runtime_error("Camera video output must use the .mp4 extension");
        const auto required = GetFullPathNameW(wide.c_str(),0,nullptr,nullptr);
        if (!required) throw std::runtime_error("Could not resolve camera video output path");
        std::wstring full(required,L'\0');
        const auto written = GetFullPathNameW(wide.c_str(),required,full.data(),nullptr);
        if (!written || written >= required) throw std::runtime_error("Could not resolve camera video output path");
        full.resize(written);
        // Destinations are local files; URL schemes, network shares and device
        // paths are not accepted by this file-writing boundary.
        if (full.size() < 3 || full[1] != L':' || full[2] != L'\\' ||
            full.find(L':',2) != std::wstring::npos)
            throw std::runtime_error("Camera video output must be a local file");
        return full;
    }
    static std::string Utf8(std::wstring_view path) {
        const auto size = WideCharToMultiByte(CP_UTF8,0,path.data(),static_cast<int>(path.size()),nullptr,0,nullptr,nullptr);
        std::string result(size,'\0');
        WideCharToMultiByte(CP_UTF8,0,path.data(),static_cast<int>(path.size()),result.data(),size,nullptr,nullptr);
        return result;
    }
    void SetFormat(IMFMediaType& type) {
        Check(type.SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive),"Set progressive video");
        Check(MFSetAttributeSize(&type,MF_MT_FRAME_SIZE,width_,height_),"Set video dimensions");
        Check(MFSetAttributeRatio(&type,MF_MT_FRAME_RATE,fps_,1),"Set video frame rate");
        Check(MFSetAttributeRatio(&type,MF_MT_PIXEL_ASPECT_RATIO,1,1),"Set video pixel aspect");
    }
    LONGLONG Timestamp(std::uint64_t frame) const {
        if (frame > static_cast<std::uint64_t>(std::numeric_limits<LONGLONG>::max())/10000000)
            throw std::runtime_error("Camera video duration is too long");
        return static_cast<LONGLONG>(frame*10000000/fps_);
    }
    void Shutdown() noexcept {
        if (foundation_owned_) { MFShutdown(); foundation_owned_ = false; }
        if (apartment_owned_) { CoUninitialize(); apartment_owned_ = false; }
    }
    Microsoft::WRL::ComPtr<IMFSinkWriter> writer_;
    Microsoft::WRL::ComPtr<IMFByteStream> stream_;
    std::wstring path_;
    std::string output_path_;
    DWORD stream_index_{};
    std::uint32_t width_{},height_{},fps_{};
    std::uint64_t frames_{};
    bool apartment_owned_{},foundation_owned_{},partial_owned_{};
};
}
