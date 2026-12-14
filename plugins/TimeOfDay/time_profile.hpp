#pragma once
// 本地天气对象的兼容配置。所有描述游戏内存布局或对象注册表的数字都放在
// profile/compatibility.profile.json；本头文件只负责校验并缓存快照。

#include "anomaly/sdk/profile.hpp"

#include <cstdint>
#include <string_view>

namespace time_of_day_profile {

struct Layout final {
    std::uint32_t kUeObjectClassOffset{};
    std::uint32_t kUeObjectNameOffset{};
    std::uint32_t kUeObjectOuterOffset{};
    std::uint32_t kUeStructSuperOffset{};
    std::uint32_t kUeStructPropertyLinkOffset{};
    std::uint32_t kUeFieldNextOffset{};
    std::uint32_t kUeFieldNameOffset{};
    std::uint32_t kUeFieldOffsetOffset{};
    std::uint32_t kUeFieldClassOffset{};
    std::uint32_t kUeFieldClassNameOffset{};
    std::uint32_t kFPropertyElementSizeOffset{};
    std::uint32_t kUeFunctionParmsSizeOffset{};
    std::uint32_t RegistryCount{};
    std::uint32_t RegistryChunks{};
    std::uint32_t RegistrySerial{};
    std::uint32_t ObjectIndex{};
    std::uint32_t ObjectsPerChunk{};
    std::uint32_t ObjectStride{};
    std::uint32_t RipDisplacement{};
    std::uint32_t RipSize{};
};

inline Layout native_layout;
inline anomaly::sdk::ProfileSnapshot compatibility;

// 仅表示语义合同：本插件理解的接口约定，不包含构建身份。
inline constexpr anomaly::sdk::ProfileContract kContract{"nte", "HTGame.exe", ".text",
                                                         "time-of-day-v1"};

inline bool LoadCompatibility(const AnomalyHostApiV1* host) noexcept {
    try {
        // `known_entries` 表示「只按入口字节校验、不解析地址」，所以需要地址的符号
        // （`Objects`）必须留在它外面，按正常流程扫描。
        if (!compatibility.Load(host, "compatibility.profile.json", kContract)) return false;
        Layout parsed;
        parsed.kUeObjectClassOffset = compatibility.Value("kUeObjectClassOffset", 4096, 4);
        parsed.kUeObjectNameOffset = compatibility.Value("kUeObjectNameOffset", 4096, 4);
        parsed.kUeObjectOuterOffset = compatibility.Value("kUeObjectOuterOffset", 4096, 8);
        parsed.kUeStructSuperOffset = compatibility.Value("kUeStructSuperOffset", 4096, 8);
        parsed.kUeStructPropertyLinkOffset =
            compatibility.Value("kUeStructPropertyLinkOffset", 4096, 8);
        parsed.kUeFieldNextOffset = compatibility.Value("kUeFieldNextOffset", 4096, 8);
        parsed.kUeFieldNameOffset = compatibility.Value("kUeFieldNameOffset", 4096, 4);
        parsed.kUeFieldOffsetOffset = compatibility.Value("kUeFieldOffsetOffset", 4096, 4);
        parsed.kUeFieldClassOffset = compatibility.Value("kUeFieldClassOffset", 4096, 8);
        parsed.kUeFieldClassNameOffset = compatibility.Value("kUeFieldClassNameOffset", 4096, 4);
        parsed.kFPropertyElementSizeOffset =
            compatibility.Value("kFPropertyElementSizeOffset", 4096, 4);
        parsed.kUeFunctionParmsSizeOffset =
            compatibility.Value("kUeFunctionParmsSizeOffset", 4096, 2);
        parsed.RegistryCount = compatibility.Value("RegistryCount", 4096, 4);
        parsed.RegistryChunks = compatibility.Value("RegistryChunks", 4096, 8);
        parsed.RegistrySerial = compatibility.Value("RegistrySerial", 64, 4);
        parsed.ObjectIndex = compatibility.Value("ObjectIndex", 4096, 4);
        parsed.ObjectsPerChunk = compatibility.Value("ObjectsPerChunk", 1u << 20u, 1);
        parsed.ObjectStride = compatibility.Value("ObjectStride", 4096, 1);
        parsed.RipDisplacement = compatibility.Value("RipDisplacement", 64, 1);
        parsed.RipSize = compatibility.Value("RipSize", 64, 1);
        if (parsed.ObjectsPerChunk == 0 || parsed.RipSize <= parsed.RipDisplacement ||
            parsed.ObjectStride < parsed.RegistrySerial + sizeof(std::uint32_t) ||
            parsed.ObjectStride % alignof(std::uintptr_t) != 0) {
            return false;
        }
        native_layout = parsed;
        return true;
    } catch (...) {
        return false;
    }
}

inline std::uintptr_t Address(const std::string_view symbol) noexcept {
    return compatibility.Address(symbol);
}

}  // 命名空间 time_of_day_profile