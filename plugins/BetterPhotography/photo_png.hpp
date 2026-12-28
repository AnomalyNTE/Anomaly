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
        Check(mz_deflateInit(&stream_,MZ_BEST_SPEED)==MZ_OK);
        compressed_.resize(256*1024);
        if(p_.settings.save_tiles) {
            Check(!HasExistingTile());
            const auto probe=MakeTempPath();
            const HANDLE handle=CreateFileW(probe.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
            Check(handle!=INVALID_HANDLE_VALUE);
            CloseHandle(handle);
            DeleteFileW(probe.c_str());
            line_.resize(3*p_.Width()+1);
            return;
        }
        Check(GetFileAttributesW(final_.c_str())==INVALID_FILE_ATTRIBUTES);
        temp_=MakeTempPath();
        file_=CreateFileW(temp_.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
        Check(file_!=INVALID_HANDLE_VALUE); owned_=true;
        rgb_.resize(Stride()*(p_.step_y+2*p_.blend));
        carry_.resize(Stride()*2*p_.blend);
        line_.resize(Stride()+1);
        Header(p_.settings.width,p_.settings.height);
    }
    const std::string& OutputPath() const {return output_;}
    std::uint32_t Count() const {return count_;}
private:
    void Header(std::uint32_t width,std::uint32_t height) {
        const std::uint8_t signature[]={137,80,78,71,13,10,26,10};
        Write(signature,sizeof(signature));
        std::uint8_t ihdr[13]={};
        Big(ihdr,width); Big(ihdr+4,height);
        ihdr[8]=8;ihdr[9]=2;
        Chunk("IHDR",ihdr,sizeof(ihdr));
        const std::uint8_t perceptual=0;
        Chunk("sRGB",&perceptual,1);
    }
    std::filesystem::path MakeTempPath() const {
        GUID guid{}; wchar_t id[40]{};
        Check(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(guid,id,40));
        return final_.parent_path()/(std::wstring(L".camera-photo-")+id+L".tmp");
    }
    bool HasExistingTile() const {
        const auto prefix=final_.stem().wstring()+L"_";
        const auto pattern=final_.parent_path()/(prefix+L"*_*.png");
        WIN32_FIND_DATAW data{};
        const HANDLE find=FindFirstFileW(pattern.c_str(),&data);
        if(find==INVALID_HANDLE_VALUE) {
            const DWORD error=GetLastError();
            return error!=ERROR_FILE_NOT_FOUND && error!=ERROR_NO_MORE_FILES;
        }
        struct CloseFind { HANDLE h; ~CloseFind(){FindClose(h);} } guard{find};
        auto in_range=[](std::wstring_view text,std::uint32_t limit) {
            if(text.empty() || (text.size()>1 && text[0]==L'0')) return false;
            std::uint64_t value{};
            for(const wchar_t ch:text) {
                if(ch<L'0' || ch>L'9') return false;
                value=value*10+static_cast<std::uint64_t>(ch-L'0');
                if(value>=limit) return false;
            }
            return true;
        };
        do {
            const std::wstring_view name(data.cFileName);
            if(name.size()<=prefix.size()+4) continue;
            if(_wcsnicmp(name.data(),prefix.data(),prefix.size())!=0 ||
               _wcsicmp(name.data()+name.size()-4,L".png")!=0) continue;
            const auto mid=name.substr(prefix.size(),name.size()-prefix.size()-4);
            const auto sep=mid.find(L'_');
            if(sep==std::wstring_view::npos) continue;
            if(in_range(mid.substr(0,sep),p_.columns) && in_range(mid.substr(sep+1),p_.rows)) return true;
        } while(FindNextFileW(find,&data));
        return false;
    }
    // Encode one complete, guarded tile before opening its destination. Each
    // successful write stands alone even if the next area fails to load.
    void SaveTile(std::span<const std::uint8_t> rgba) {
        if(count_) Check(mz_deflateReset(&stream_)==MZ_OK);
        tile_.clear();
        Header(p_.Width(),p_.Height());
        for(std::uint32_t y=0;y<p_.Height();++y) {
            const auto* px=rgba.data()+4*p_.Width()*y;
            line_[0]=1;
            std::copy_n(px,3,line_.data()+1);
            for(std::uint32_t x=1;x<p_.Width();++x)
                for(unsigned c=0;c<3;++c)
                    line_[1+3*x+c]=static_cast<std::uint8_t>(px[4*x+c]-px[4*(x-1)+c]);
            Compress(false);
        }
        Compress(true);Chunk("IEND",nullptr,0);
        const auto name=final_.stem().wstring()+L"_"+std::to_wstring(count_%p_.columns)+L"_"+std::to_wstring(count_/p_.columns)+L".png";
        const auto path=final_.parent_path()/name;
        temp_=MakeTempPath();
        file_=CreateFileW(temp_.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
        Check(file_!=INVALID_HANDLE_VALUE); owned_=true;
        DWORD written{};
        const bool flushed=WriteFile(file_,tile_.data(),static_cast<DWORD>(tile_.size()),&written,nullptr) &&
            written==tile_.size() && FlushFileBuffers(file_);
        CloseHandle(file_);file_=INVALID_HANDLE_VALUE;
        const bool published=flushed && MoveFileExW(temp_.c_str(),path.c_str(),MOVEFILE_WRITE_THROUGH)!=0;
        if(published) owned_=false;
        else { DeleteFileW(temp_.c_str()); owned_=false; }
        Check(published);
        ++count_;
    }
public:
    void Add(std::span<const std::uint8_t> rgba,const std::atomic_bool& cancel) {
        Check(count_<p_.Count() && rgba.size()==std::size_t(p_.Width())*p_.Height()*4);
        if(p_.settings.save_tiles) {
            if(!cancel) SaveTile(rgba);
            return;
        }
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
        Check(count_==p_.Count());
        if(p_.settings.save_tiles) return;
        Check(lines_==p_.settings.height);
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
        if(p_.settings.save_tiles) {
            const auto bytes=static_cast<const std::uint8_t*>(data);
            tile_.insert(tile_.end(),bytes,bytes+count);
            return;
        }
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
    std::vector<std::uint8_t> compressed_,rgb_,carry_,line_,tile_;
};
}
