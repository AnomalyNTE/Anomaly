#pragma once
#include "photo_plan.hpp"
#include <Windows.h>
#include <objbase.h>
#include <atomic>
#include <filesystem>
#include <span>
#include <memory>
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include <miniz.h>

namespace better_photography {
// Encoder thread only. IDAT chunks form a single streaming zlib sequence.
// No WIC bitmap or 32-bit buffer ever holds the full image.
class PhotoPng {
public:
    explicit PhotoPng(const PhotoPlan& plan):p_(plan) {}
    PhotoPng(const PhotoPng&)=delete;
    ~PhotoPng() {
        if(stream_.state) mz_deflateEnd(&stream_);
        if(file_!=INVALID_HANDLE_VALUE) CloseHandle(file_);
        if(owned_) DeleteFileW(temp_.c_str());
    }
    void Begin() {
        const auto& path_text=p_.settings.path;
        const std::u8string_view utf8_path(reinterpret_cast<const char8_t*>(path_text.data()),path_text.size());
        const auto path=std::filesystem::absolute(std::filesystem::path(utf8_path)).lexically_normal();
        const auto& name=path.native();
        Check(name.size()>7 && name[1]==L':' && name[2]==L'\\' && name.find(L':',2)==std::wstring::npos &&
            GetDriveTypeW(path.root_path().c_str())!=DRIVE_REMOTE && _wcsicmp(path.extension().c_str(),L".png")==0);
        const auto utf8=path.u8string();
        output_.assign(reinterpret_cast<const char*>(utf8.data()),utf8.size());
        final_=L"\\\\?\\"+name;
        Check(GetFileAttributesW(final_.c_str())==INVALID_FILE_ATTRIBUTES);
        GUID guid{}; wchar_t id[40]{};
        Check(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(guid,id,40));
        temp_=final_.parent_path()/(std::wstring(L".camera-photo-")+id+L".tmp");
        file_=CreateFileW(temp_.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
        Check(file_!=INVALID_HANDLE_VALUE); owned_=true;
        Check(mz_deflateInit(&stream_,MZ_BEST_SPEED)==MZ_OK);
        compressed_.resize(256*1024);
        rgb_.resize(Stride()*(p_.step_y+2*p_.blend));
        carry_.resize(Stride()*2*p_.blend);
        line_.resize(Stride()+1);
        const std::uint8_t signature[]={137,80,78,71,13,10,26,10};
        Write(signature,sizeof(signature));
        std::uint8_t ihdr[13]={};
        Big(ihdr,p_.settings.width); Big(ihdr+4,p_.settings.height);
        ihdr[8]=8;ihdr[9]=2;
        Chunk("IHDR",ihdr,sizeof(ihdr));
        const std::uint8_t perceptual=0;
        Chunk("sRGB",&perceptual,1);
    }
    const std::string& OutputPath() const {return output_;}
    void Add(std::span<const std::uint8_t> rgba,const std::atomic_bool& cancel) {
        Check(count_<p_.Count() && rgba.size()==std::size_t(p_.Width())*p_.Height()*4);
        // Retain only an inner band of each guard. Smoothstep along X then Y
        // at the same world sample, including the four-tile intersection.
        const auto col=count_%p_.columns,row=count_/p_.columns;
        const auto left=col?p_.blend:0,top=row?p_.blend:0;
        const auto x0=col*p_.step_x-left,y0=row*p_.step_y-top;
        const auto h=std::min(p_.step_y+top+p_.blend,p_.settings.height-y0);
        const auto w=std::min(p_.step_x+left+p_.blend,p_.settings.width-x0);
        for(std::uint32_t y=0;y<h;++y) {
            if(cancel) return;
            const auto* src=rgba.data()+4*((p_.guard-top+y)*p_.Width()+p_.guard-left);
            auto* dst=rgb_.data()+Stride()*y+3*x0;
            for(std::uint32_t x=0;x<w;++x,src+=4,dst+=3) {
                if(x<2*left) Mix(dst,dst,src,Weight(x));
                else {dst[0]=src[0];dst[1]=src[1];dst[2]=src[2];}
            }
        }
        if(col+1==p_.columns) {
            const auto emit=row+1==p_.rows?h:h-2*p_.blend;
            for(std::uint32_t y=0;y<emit;++y) {
                if(cancel) return;
                auto* px=rgb_.data()+Stride()*y;
                if(y<2*top) {
                    const auto weight=Weight(y);
                    for(std::size_t x=0;x<Stride();x+=3) Mix(px+x,carry_.data()+Stride()*y+x,px+x,weight);
                }
                // PNG Sub, preserving all original RGB bits.
                line_[0]=1;
                std::copy_n(px,3,line_.data()+1);
                for(std::size_t x=3;x<Stride();++x) line_[1+x]=static_cast<std::uint8_t>(px[x]-px[x-3]);
                Compress(false);++lines_;
            }
            if(row+1<p_.rows) std::copy_n(rgb_.data()+Stride()*emit,carry_.size(),carry_.data());
        }
        ++count_;
    }
    void Finish() {
        Check(count_==p_.Count() && lines_==p_.settings.height);
        Compress(true);Chunk("IEND",nullptr,0);
        Check(FlushFileBuffers(file_)!=0);
        CloseHandle(file_);file_=INVALID_HANDLE_VALUE;
        Check(MoveFileExW(temp_.c_str(),final_.c_str(),MOVEFILE_WRITE_THROUGH)!=0);
        owned_=false;
    }
private:
    static void Check(bool ok) {if(!ok) throw std::runtime_error("PNG export failed");}
    static unsigned Weight(unsigned i) {
        const double t=(i+.5)/(2*PhotoPlan::blend);
        return static_cast<unsigned>(256*t*t*(3-2*t)+.5);
    }
    static void Mix(std::uint8_t* dst,const std::uint8_t* a,const std::uint8_t* b,unsigned weight) {
        for(unsigned k=0;k<3;++k) dst[k]=static_cast<std::uint8_t>(((256-weight)*a[k]+weight*b[k]+128)>>8);
    }
    std::size_t Stride() const {return std::size_t(p_.settings.width)*3;}
    static void Big(std::uint8_t* out,std::uint32_t v) {
        for(unsigned i=0;i<4;++i) out[i]=static_cast<std::uint8_t>(v>>(24-i*8));
    }
    void Write(const void* data,std::uint32_t count) {
        DWORD written{};
        Check(WriteFile(file_,data,count,&written,nullptr) && written==count);
    }
    void Chunk(const char* name,const std::uint8_t* data,std::uint32_t size) {
        std::uint8_t bytes[4];Big(bytes,size);Write(bytes,4);Write(name,4);
        auto crc=mz_crc32(0,reinterpret_cast<const unsigned char*>(name),4);
        if(size){Write(data,size);crc=mz_crc32(crc,data,size);}
        Big(bytes,static_cast<std::uint32_t>(crc));Write(bytes,4);
    }
    void Compress(bool last) {
        stream_.next_in=last?nullptr:line_.data();stream_.avail_in=last?0:static_cast<unsigned>(line_.size());
        do {
            stream_.next_out=compressed_.data(); stream_.avail_out=static_cast<unsigned>(compressed_.size());
            const auto status=mz_deflate(&stream_,last?MZ_FINISH:MZ_NO_FLUSH);
            Check(status==MZ_OK || status==MZ_STREAM_END);
            const auto produced=static_cast<unsigned>(compressed_.size())-stream_.avail_out;
            if(produced) Chunk("IDAT",compressed_.data(),produced);
            if(status==MZ_STREAM_END) break;
        } while(last || stream_.avail_in);
    }
    const PhotoPlan& p_;
    mz_stream stream_{};
    std::string output_;
    std::filesystem::path final_,temp_;
    HANDLE file_{INVALID_HANDLE_VALUE};
    bool owned_{};
    std::uint32_t count_{},lines_{};
    std::vector<std::uint8_t> compressed_,rgb_,carry_,line_;
};
}
