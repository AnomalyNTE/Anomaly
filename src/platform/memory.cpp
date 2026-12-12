#include "memory.hpp"

#include "anomaly/thread_local_value.hpp"

#include <Psapi.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <vector>

namespace ue5mem {
namespace {

// HasRange 的 VirtualQuery 是每次读取一次内核调用。全量实体/actor 扫描每帧要做上万次
// 读取，光这一项就吃掉几百毫秒帧时间。这里把"已验证可读（可写）"的区域按线程缓存：
// 命中即放行，未命中仍走原来的 VirtualQuery 校验并记录结果。条目带 TTL，过期后重建，
// 因此最坏情况只是某次读取越过校验、由 ReadProcessMemory 自己失败返回，
// 与该地址校验失败的结果一致，安全性不变。
struct CachedRange {
    std::uintptr_t base{};
    std::uintptr_t end{};
    bool writable{};
};

constexpr ULONGLONG kRangeCacheTtlMs = 1000;

struct RangeCacheState {
    std::vector<CachedRange> ranges;
    CachedRange last{};
    ULONGLONG stamp_ms{};
};

// The core is manually mapped and cannot carry loader-managed static TLS.
anomaly::ThreadLocalObject<RangeCacheState> g_range_cache;

void RangeCacheRemember(
    std::vector<CachedRange>& cache, std::uintptr_t base, std::uintptr_t end,
    bool writable) {
    const auto position = std::lower_bound(
        cache.begin(), cache.end(), base,
        [](const CachedRange& range, std::uintptr_t value) { return range.base < value; });
    if (position != cache.end() && position->base == base) {
        position->writable = position->writable || writable;
        position->end = (std::max)(position->end, end);
        return;
    }
    cache.insert(position, CachedRange{base, end, writable});
}

bool HasRange(std::uintptr_t address, std::size_t size, bool write) {
    if (address == 0 || size == 0 || address > std::numeric_limits<std::uintptr_t>::max() - size) {
        return false;
    }
    const auto end = address + size;
    auto& state = g_range_cache.Get();
    auto& cache = state.ranges;
    const ULONGLONG now_ms = GetTickCount64();
    if (state.stamp_ms == 0 || now_ms - state.stamp_ms > kRangeCacheTtlMs) {
        cache.clear();
        state.last = {};
        state.stamp_ms = now_ms;
    } else if (address >= state.last.base && end <= state.last.end &&
               (!write || state.last.writable)) {
        return true;
    }
    const auto covering = std::upper_bound(
        cache.begin(), cache.end(), address,
        [](std::uintptr_t value, const CachedRange& range) { return value < range.base; });
    if (covering != cache.begin()) {
        const auto& range = *(covering - 1);
        if (address >= range.base && end <= range.end && (!write || range.writable)) {
            state.last = range;
            return true;
        }
    }
    auto cursor = address;
    while (cursor < end) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<const void*>(cursor), &info, sizeof(info)) == 0 ||
            info.State != MEM_COMMIT || (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) {
            return false;
        }
        const DWORD base = info.Protect & 0xff;
        const bool readable = base == PAGE_READONLY || base == PAGE_READWRITE ||
                              base == PAGE_WRITECOPY || base == PAGE_EXECUTE_READ ||
                              base == PAGE_EXECUTE_READWRITE || base == PAGE_EXECUTE_WRITECOPY;
        const bool writable = base == PAGE_READWRITE || base == PAGE_WRITECOPY ||
                              base == PAGE_EXECUTE_READWRITE || base == PAGE_EXECUTE_WRITECOPY;
        if (!readable || (write && !writable)) return false;
        const auto region_base = reinterpret_cast<std::uintptr_t>(info.BaseAddress);
        const auto region_end = region_base + info.RegionSize;
        if (region_end <= cursor) return false;
        if (readable) {
            RangeCacheRemember(cache, region_base, region_end, writable);
            state.last = CachedRange{region_base, region_end, writable};
        }
        cursor = std::min(region_end, end);
    }
    return true;
}

template <typename T>
bool ReadLocal(std::uintptr_t address, T& output) {
    if (address == 0) return false;
    __try {
        std::memcpy(&output, reinterpret_cast<const void*>(address), sizeof(output));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::wstring BaseName(const std::wstring& path) {
    const auto slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

bool EqualInsensitive(std::wstring_view left, std::wstring_view right) {
    return left.size() == right.size() &&
           _wcsnicmp(left.data(), right.data(), left.size()) == 0;
}

struct ImageLayout final {
    std::size_t image_size{};
    std::vector<IMAGE_SECTION_HEADER> sections;
};

std::optional<ImageLayout> ReadMemoryImageLayout(const ModuleInfo& module) {
    IMAGE_DOS_HEADER dos{};
    if (!ReadLocal(module.base, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew <= 0 ||
        module.base > std::numeric_limits<std::uintptr_t>::max() -
            static_cast<std::uintptr_t>(dos.e_lfanew)) {
        return std::nullopt;
    }
    const auto nt_address = module.base + static_cast<std::uintptr_t>(dos.e_lfanew);
    IMAGE_NT_HEADERS64 nt{};
    if (!ReadLocal(nt_address, nt) || nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt.FileHeader.NumberOfSections > 96) {
        return std::nullopt;
    }

    const auto section_address = nt_address + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER) +
        nt.FileHeader.SizeOfOptionalHeader;
    ImageLayout layout;
    layout.image_size = nt.OptionalHeader.SizeOfImage;
    layout.sections.reserve(nt.FileHeader.NumberOfSections);
    for (unsigned index = 0; index < nt.FileHeader.NumberOfSections; ++index) {
        IMAGE_SECTION_HEADER header{};
        if (!ReadLocal(section_address + index * sizeof(header), header)) {
            return std::nullopt;
        }
        layout.sections.push_back(header);
    }
    return layout;
}

std::optional<ImageLayout> ReadFileImageLayout(const std::wstring& path) {
    if (path.empty()) return std::nullopt;
    std::ifstream stream(std::filesystem::path(path), std::ios::binary);
    if (!stream) return std::nullopt;

    IMAGE_DOS_HEADER dos{};
    stream.read(reinterpret_cast<char*>(&dos), sizeof(dos));
    if (!stream || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0) {
        return std::nullopt;
    }
    stream.seekg(dos.e_lfanew, std::ios::beg);
    IMAGE_NT_HEADERS64 nt{};
    stream.read(reinterpret_cast<char*>(&nt), sizeof(nt));
    if (!stream || nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt.FileHeader.NumberOfSections > 96) {
        return std::nullopt;
    }

    const std::streamoff section_offset = static_cast<std::streamoff>(dos.e_lfanew) +
        sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER) + nt.FileHeader.SizeOfOptionalHeader;
    stream.seekg(section_offset, std::ios::beg);
    if (!stream) return std::nullopt;
    ImageLayout layout;
    layout.image_size = nt.OptionalHeader.SizeOfImage;
    layout.sections.resize(nt.FileHeader.NumberOfSections);
    stream.read(
        reinterpret_cast<char*>(layout.sections.data()),
        static_cast<std::streamsize>(layout.sections.size() * sizeof(IMAGE_SECTION_HEADER)));
    return stream ? std::optional<ImageLayout>(std::move(layout)) : std::nullopt;
}

}  // namespace

std::vector<ModuleInfo> EnumerateModules() {
    std::vector<HMODULE> handles(256);
    DWORD needed{};
    while (true) {
        if (!K32EnumProcessModules(
                GetCurrentProcess(), handles.data(),
                static_cast<DWORD>(handles.size() * sizeof(HMODULE)), &needed)) {
            return {};
        }
        if (needed <= handles.size() * sizeof(HMODULE)) {
            handles.resize(needed / sizeof(HMODULE));
            break;
        }
        handles.resize(needed / sizeof(HMODULE) + 16);
    }

    std::vector<ModuleInfo> modules;
    modules.reserve(handles.size());
    for (const auto handle : handles) {
        MODULEINFO native{};
        std::array<wchar_t, 32768> path{};
        if (!K32GetModuleInformation(GetCurrentProcess(), handle, &native, sizeof(native))) {
            continue;
        }
        const DWORD length = K32GetModuleFileNameExW(
            GetCurrentProcess(), handle, path.data(), static_cast<DWORD>(path.size()));
        ModuleInfo module;
        module.path.assign(path.data(), length);
        module.name = BaseName(module.path);
        module.base = reinterpret_cast<std::uintptr_t>(native.lpBaseOfDll);
        module.size = native.SizeOfImage;
        modules.push_back(std::move(module));
    }
    std::sort(modules.begin(), modules.end(), [](const auto& left, const auto& right) {
        return left.base < right.base;
    });
    return modules;
}

std::optional<ModuleInfo> DescribeModuleHandle(HMODULE handle) {
    if (handle == nullptr) return std::nullopt;
    MODULEINFO native{};
    if (!K32GetModuleInformation(GetCurrentProcess(), handle, &native, sizeof(native))) {
        return std::nullopt;
    }
    std::wstring path(512, L'\0');
    while (true) {
        const DWORD length = K32GetModuleFileNameExW(
            GetCurrentProcess(), handle, path.data(), static_cast<DWORD>(path.size()));
        if (length == 0) {
            path.clear();
            break;
        }
        if (length < path.size() - 1) {
            path.resize(length);
            break;
        }
        if (path.size() >= 32768) {
            path.resize(length);
            break;
        }
        path.resize((std::min)(path.size() * 2, std::size_t{32768}));
    }
    ModuleInfo module;
    module.path = std::move(path);
    module.name = BaseName(module.path);
    module.base = reinterpret_cast<std::uintptr_t>(native.lpBaseOfDll);
    module.size = native.SizeOfImage;
    return module;
}

std::optional<ModuleInfo> FindModule(std::wstring_view name) {
    if (name.empty()) {
        if (auto direct = DescribeModuleHandle(GetModuleHandleW(nullptr))) {
            return direct;
        }
        const auto modules = EnumerateModules();
        const auto main_base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
        const auto main_module = std::find_if(modules.begin(), modules.end(), [&](const auto& module) {
            return module.base == main_base;
        });
        return main_module == modules.end() ? std::nullopt : std::optional<ModuleInfo>(*main_module);
    }
    if (name.find_first_of(L"\\/") == std::wstring_view::npos) {
        std::wstring owned(name);
        if (auto direct = DescribeModuleHandle(GetModuleHandleW(owned.c_str()))) {
            if (EqualInsensitive(direct->name, name)) {
                return direct;
            }
        }
    }
    const auto modules = EnumerateModules();
    for (const auto& module : modules) {
        if (EqualInsensitive(module.name, name) || EqualInsensitive(module.path, name)) {
            return module;
        }
    }
    return std::nullopt;
}

std::vector<SectionInfo> EnumerateSections(const ModuleInfo& module) {
    auto layout = ReadMemoryImageLayout(module);
    if (!layout) layout = ReadFileImageLayout(module.path);
    if (!layout) return {};
    const std::size_t image_size = module.size != 0 ? module.size : layout->image_size;
    std::vector<SectionInfo> sections;
    sections.reserve(layout->sections.size());
    for (const IMAGE_SECTION_HEADER& header : layout->sections) {
        std::array<char, IMAGE_SIZEOF_SHORT_NAME + 1> name{};
        std::memcpy(name.data(), header.Name, IMAGE_SIZEOF_SHORT_NAME);
        const auto offset = static_cast<std::size_t>(header.VirtualAddress);
        const auto size = static_cast<std::size_t>(header.Misc.VirtualSize);
        if (offset >= image_size) continue;
        sections.push_back({
            name.data(), module.base + offset, std::min(size, image_size - offset),
            header.Characteristics});
    }
    return sections;
}

std::vector<RegionInfo> EnumerateRegions(const ModuleInfo& module) {
    std::vector<RegionInfo> regions;
    const auto end = module.base + module.size;
    auto cursor = module.base;
    while (cursor < end) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<const void*>(cursor), &info, sizeof(info)) == 0 ||
            info.RegionSize == 0) {
            break;
        }
        const auto base = reinterpret_cast<std::uintptr_t>(info.BaseAddress);
        const auto region_end = base + info.RegionSize;
        const auto clipped_end = std::min(region_end, end);
        regions.push_back({base, clipped_end - base, info.State, info.Protect, info.Type});
        if (region_end <= cursor) {
            break;
        }
        cursor = region_end;
    }
    return regions;
}

std::vector<std::uintptr_t> ScanSection(
    const ModuleInfo& module,
    std::string_view section_name,
    const Pattern& pattern,
    std::size_t limit) {
    const auto sections = EnumerateSections(module);
    const auto found = std::find_if(sections.begin(), sections.end(), [&](const auto& section) {
        return section.name == section_name;
    });
    if (found == sections.end() || found->virtual_size == 0) {
        return {};
    }
    return ScanSection(*found, pattern, limit);
}

std::vector<std::uintptr_t> ScanSection(
    const SectionInfo& section,
    const Pattern& pattern,
    std::size_t limit) {
    if (section.virtual_size == 0 || !HasRange(section.base, section.virtual_size, false)) return {};
    const auto* const mapped = reinterpret_cast<const std::uint8_t*>(section.base);
    const auto offsets = pattern.FindAll(
        std::span<const std::uint8_t>(mapped, section.virtual_size), limit);
    std::vector<std::uintptr_t> addresses;
    addresses.reserve(offsets.size());
    for (const auto offset : offsets) {
        addresses.push_back(section.base + offset);
    }
    return addresses;
}

std::vector<std::vector<std::uintptr_t>> ScanSectionBatch(
    const SectionInfo& section,
    std::span<const Pattern> patterns,
    std::size_t limit) {
    std::vector<std::vector<std::uintptr_t>> addresses(patterns.size());
    if (section.virtual_size == 0 || !HasRange(section.base, section.virtual_size, false)) return addresses;
    const auto* const mapped = reinterpret_cast<const std::uint8_t*>(section.base);
    const auto offsets = Pattern::FindAllBatch(
        std::span<const std::uint8_t>(mapped, section.virtual_size), patterns, limit);
    for (std::size_t index = 0; index < offsets.size(); ++index) {
        addresses[index].reserve(offsets[index].size());
        for (const auto offset : offsets[index]) addresses[index].push_back(section.base + offset);
    }
    return addresses;
}

std::optional<std::uintptr_t> ResolveRipRelative(
    std::uintptr_t instruction,
    std::size_t displacement_offset,
    std::size_t instruction_size,
    std::ptrdiff_t addend) {
    std::int32_t displacement{};
    if (!ReadLocal(instruction + displacement_offset, displacement)) {
        return std::nullopt;
    }
    return instruction + instruction_size + displacement + addend;
}

std::optional<std::vector<std::uint8_t>> ReadMemory(std::uintptr_t address, std::size_t size) {
    if (size == 0 || size > 4096) return std::nullopt;
    std::vector<std::uint8_t> bytes(size);
    if (!ReadMemoryInto(address, bytes.data(), size)) return std::nullopt;
    return bytes;
}

bool ReadMemoryInto(std::uintptr_t address, void* destination, std::size_t size) {
    if (destination == nullptr || !HasRange(address, size, false)) return false;
    __try {
        std::memcpy(destination, reinterpret_cast<const void*>(address), size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool WriteMemory(std::uintptr_t address, const void* source, std::size_t size) {
    if (source == nullptr || !HasRange(address, size, true)) return false;
    SIZE_T written{};
    const bool result = WriteProcessMemory(
                            GetCurrentProcess(), reinterpret_cast<void*>(address), source, size,
                            &written) != FALSE &&
                        written == size;
    if (result) FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(address), size);
    return result;
}

bool PatchMemory(std::uintptr_t address, const void* source, std::size_t size) {
    if (source == nullptr || !HasRange(address, size, false)) return false;
    struct ProtectedSpan {
        void* address{};
        std::size_t size{};
        DWORD previous{};
    };
    std::vector<ProtectedSpan> spans;
    const auto end = address + size;
    auto cursor = address;
    while (cursor < end) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<const void*>(cursor), &info, sizeof(info)) == 0) break;
        const auto region_end = reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize;
        ProtectedSpan span{
            reinterpret_cast<void*>(cursor), std::min(region_end, end) - cursor, 0};
        if (!VirtualProtect(span.address, span.size, PAGE_EXECUTE_READWRITE, &span.previous)) break;
        spans.push_back(span);
        cursor += span.size;
    }
    if (cursor != end) {
        for (auto iterator = spans.rbegin(); iterator != spans.rend(); ++iterator) {
            DWORD ignored{};
            VirtualProtect(iterator->address, iterator->size, iterator->previous, &ignored);
        }
        return false;
    }
    SIZE_T written{};
    const bool wrote = WriteProcessMemory(
                           GetCurrentProcess(), reinterpret_cast<void*>(address), source, size,
                           &written) != FALSE &&
                       written == size;
    if (wrote) FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(address), size);
    bool restored = true;
    for (auto iterator = spans.rbegin(); iterator != spans.rend(); ++iterator) {
        DWORD ignored{};
        restored = VirtualProtect(iterator->address, iterator->size, iterator->previous, &ignored) != FALSE && restored;
    }
    return wrote && restored;
}

bool ProtectMemory(std::uintptr_t address, std::size_t size, DWORD protection, DWORD& previous) {
    if (address == 0 || size == 0) return false;
    return VirtualProtect(reinterpret_cast<void*>(address), size, protection, &previous) != FALSE;
}

void* AllocateMemory(std::size_t size, DWORD protection) {
    if (size == 0) return nullptr;
    return VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, protection);
}

bool FreeMemory(void* address) {
    return address != nullptr && VirtualFree(address, 0, MEM_RELEASE) != FALSE;
}

std::optional<std::uintptr_t> ResolvePointerChain(
    std::uintptr_t base,
    const std::ptrdiff_t* offsets,
    std::size_t count) {
    if (base == 0 || (count != 0 && offsets == nullptr) || count > 64) return std::nullopt;
    auto current = base;
    for (std::size_t index = 0; index < count; ++index) {
        std::uintptr_t next{};
        if (!ReadMemoryInto(current, &next, sizeof(next)) || next == 0) return std::nullopt;
        const auto offset = offsets[index];
        if (offset >= 0) {
            const auto magnitude = static_cast<std::uintptr_t>(offset);
            if (next > std::numeric_limits<std::uintptr_t>::max() - magnitude) return std::nullopt;
            current = next + magnitude;
        } else {
            const auto magnitude = std::uintptr_t{0} - static_cast<std::uintptr_t>(offset);
            if (next < magnitude) return std::nullopt;
            current = next - magnitude;
        }
    }
    return current;
}

std::string ProtectionName(DWORD protection) {
    if (protection == 0) return "none";
    const DWORD base = protection & 0xff;
    std::string result;
    switch (base) {
    case PAGE_NOACCESS: result = "noaccess"; break;
    case PAGE_READONLY: result = "r"; break;
    case PAGE_READWRITE: result = "rw"; break;
    case PAGE_WRITECOPY: result = "wc"; break;
    case PAGE_EXECUTE: result = "x"; break;
    case PAGE_EXECUTE_READ: result = "rx"; break;
    case PAGE_EXECUTE_READWRITE: result = "rwx"; break;
    case PAGE_EXECUTE_WRITECOPY: result = "xwc"; break;
    default: result = "unknown"; break;
    }
    if ((protection & PAGE_GUARD) != 0) result += "|guard";
    if ((protection & PAGE_NOCACHE) != 0) result += "|nocache";
    if ((protection & PAGE_WRITECOMBINE) != 0) result += "|writecombine";
    return result;
}

std::string StateName(DWORD state) {
    switch (state) {
    case MEM_COMMIT: return "commit";
    case MEM_RESERVE: return "reserve";
    case MEM_FREE: return "free";
    default: return "unknown";
    }
}

std::string TypeName(DWORD type) {
    switch (type) {
    case MEM_IMAGE: return "image";
    case MEM_MAPPED: return "mapped";
    case MEM_PRIVATE: return "private";
    default: return "unknown";
    }
}

}  // namespace ue5mem
