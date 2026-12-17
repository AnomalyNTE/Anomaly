#pragma once
// 天气对象的只读 UE 反射辅助，以及通过 ProcessEvent 调用游戏自身的时间/天气设置函数。
// 对象句柄来自 anomaly.ue5.objects；原始指针只在本文件内用于遍历
// Class/SuperStruct/PropertyLink，不会外泄。这里不写游戏内存：唯一的变更
// 是由宿主发起的 UFunction 调用。

#include "anomaly/sdk/cpp.hpp"
#include "anomaly/sdk/services/core.h"
#include "anomaly/sdk/services/ue5.h"

#include "time_profile.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace time_of_day_ue {

using anomaly::sdk::StringView;

template <typename Struct, typename Field>
bool HasField(const Struct* value, const std::size_t offset) noexcept {
    return value != nullptr && value->struct_size >= offset + sizeof(Field);
}

// 游戏反射出的一项 UFunction 参数。
struct ParameterInfo final {
    std::string name;
    std::string type;
    std::int32_t offset{};
    std::uint32_t size{};
};

struct FunctionInfo final {
    AnomalyGenerationHandleV1 handle{};
    std::uintptr_t object{};
    std::uintptr_t owner{};
    std::uint32_t parms_size{};
    // 反射出的 ReturnValue 在参数缓冲中的偏移；函数无返回值时为 -1。
    std::int32_t return_offset{-1};
    std::vector<ParameterInfo> parameters;
};

inline const AnomalyCoreServiceV1* g_core{};
inline const AnomalyUe5NamesServiceV1* g_names{};
inline const AnomalyUe5ObjectsServiceV1* g_objects{};
inline const AnomalyUe5ProcessEventServiceV1* g_process_events{};

// 交给 ProcessEvent 的参数缓冲上限。本插件调用的函数只接收或返回单个值，
// 超过这个大小说明不是预期的函数。
constexpr std::uint32_t kMaximumParmsSize = 16;
constexpr std::uint32_t kMaximumObjectCount = 8u * 1024u * 1024u;
constexpr int kMaximumClassDepth = 64;
constexpr int kMaximumParameterCount = 64;

inline std::uintptr_t g_registry{};
inline std::chrono::steady_clock::time_point g_registry_retry{};

inline bool ReadBytes(const std::uintptr_t address, void* destination,
                      const std::size_t size) noexcept {
    if (g_core == nullptr ||
        !HasField<AnomalyCoreServiceV1, decltype(AnomalyCoreServiceV1::read_memory)>(
            g_core, offsetof(AnomalyCoreServiceV1, read_memory)) ||
        g_core->read_memory == nullptr || destination == nullptr || size == 0 ||
        address < 0x10000) {
        return false;
    }
    AnomalyMutableByteSpanV1 span{static_cast<std::uint8_t*>(destination), size};
    return g_core->read_memory(g_core->user, address, span).code == ANOMALY_STATUS_V1_OK;
}

template <typename T>
inline bool Read(const std::uintptr_t address, T& value) noexcept {
    return ReadBytes(address, &value, sizeof(T));
}

inline std::string NameString(const std::uint32_t name_id) {
    if (g_names == nullptr ||
        !HasField<AnomalyUe5NamesServiceV1, decltype(AnomalyUe5NamesServiceV1::resolve_utf8)>(
            g_names, offsetof(AnomalyUe5NamesServiceV1, resolve_utf8)) ||
        g_names->resolve_utf8 == nullptr || name_id == 0) {
        return {};
    }
    char buffer[192]{};
    std::size_t size = sizeof(buffer);
    if (g_names->resolve_utf8(g_names->user, name_id, buffer, &size).code != ANOMALY_STATUS_V1_OK)
        return {};
    return std::string(buffer, size > 0 ? size - 1 : 0);
}

inline std::string NameOf(const std::uintptr_t object) {
    if (object == 0) return {};
    std::uint32_t name_id{};
    return Read(object + time_of_day_profile::native_layout.kUeObjectNameOffset, name_id)
        ? NameString(name_id)
        : std::string{};
}

inline std::string FieldClassOf(const std::uintptr_t field) {
    std::uintptr_t field_class{};
    if (!Read(field + time_of_day_profile::native_layout.kUeFieldClassOffset, field_class) ||
        field_class == 0) {
        return {};
    }
    std::uint32_t name_id{};
    if (!Read(field_class + time_of_day_profile::native_layout.kUeFieldClassNameOffset, name_id))
        return {};
    return NameString(name_id);
}

inline std::uintptr_t ClassOf(const std::uintptr_t object) noexcept {
    std::uintptr_t cls{};
    return Read(object + time_of_day_profile::native_layout.kUeObjectClassOffset, cls) ? cls : 0;
}

inline std::uintptr_t OuterOf(const std::uintptr_t object) noexcept {
    std::uintptr_t outer{};
    return Read(object + time_of_day_profile::native_layout.kUeObjectOuterOffset, outer) ? outer : 0;
}

inline bool DerivesFrom(std::uintptr_t cls, const std::uintptr_t base) noexcept {
    for (int depth = 0; cls != 0 && base != 0 && depth < kMaximumClassDepth; ++depth) {
        if (cls == base) return true;
        std::uintptr_t parent{};
        if (!Read(cls + time_of_day_profile::native_layout.kUeStructSuperOffset, parent) ||
            parent == cls) {
            return false;
        }
        cls = parent;
    }
    return false;
}

// 沿 Outer 链向上查找；Actor 挂在 Level 下，Level 挂在 World 下。
inline bool OuterChainContains(const std::uintptr_t object, const std::uintptr_t expected,
                               const int limit) noexcept {
    if (expected == 0) return true;
    std::uintptr_t current = object;
    for (int depth = 0; current != 0 && depth < limit; ++depth) {
        if (current == expected) return true;
        const std::uintptr_t outer = OuterOf(current);
        if (outer == current) return false;
        current = outer;
    }
    return false;
}

inline std::uintptr_t EnsureRegistry() noexcept {
    if (g_registry != 0) return g_registry;
    const auto now = std::chrono::steady_clock::now();
    if (now < g_registry_retry) return 0;
    g_registry_retry = now + std::chrono::seconds(5);

    const auto instruction = time_of_day_profile::Address("Objects");
    if (instruction == 0) return 0;
    std::int32_t displacement{};
    if (!Read(instruction + time_of_day_profile::native_layout.RipDisplacement, displacement))
        return 0;
    const auto resolved = static_cast<std::intptr_t>(instruction) +
                          static_cast<std::intptr_t>(time_of_day_profile::native_layout.RipSize) +
                          static_cast<std::intptr_t>(displacement) -
                          static_cast<std::intptr_t>(
                              time_of_day_profile::native_layout.RegistryChunks);
    if (resolved <= 0) return 0;
    g_registry = static_cast<std::uintptr_t>(resolved);
    return g_registry;
}

inline void ResetRegistry() noexcept {
    g_registry = 0;
    g_registry_retry = {};
}

// 句柄 -> 对象指针，并用注册表自身的索引与序列号校验。
inline std::uintptr_t ResolveHandle(const AnomalyGenerationHandleV1 handle, const bool verify) {
    if (g_registry == 0 || handle.id == 0) return 0;
    if (verify) {
        if (g_objects == nullptr ||
            !HasField<AnomalyUe5ObjectsServiceV1,
                      decltype(AnomalyUe5ObjectsServiceV1::snapshot_by_handle)>(
                g_objects, offsetof(AnomalyUe5ObjectsServiceV1, snapshot_by_handle)) ||
            g_objects->snapshot_by_handle == nullptr) {
            return 0;
        }
        AnomalyUe5ObjectSnapshotV1 snapshot{};
        snapshot.struct_size = sizeof(snapshot);
        if (g_objects->snapshot_by_handle(g_objects->user, handle, &snapshot).code !=
            ANOMALY_STATUS_V1_OK) {
            return 0;
        }
    }
    const auto index = ANOMALY_UE5_OBJECT_HANDLE_INDEX(handle);
    const auto serial = ANOMALY_UE5_OBJECT_HANDLE_SERIAL(handle);
    std::uint32_t count{};
    std::uintptr_t chunks{};
    if (!Read(g_registry + time_of_day_profile::native_layout.RegistryCount, count) ||
        count > kMaximumObjectCount || index >= count) {
        return 0;
    }
    if (!Read(g_registry + time_of_day_profile::native_layout.RegistryChunks, chunks) ||
        chunks == 0) {
        return 0;
    }
    const auto per_chunk = time_of_day_profile::native_layout.ObjectsPerChunk;
    std::uintptr_t chunk{};
    if (!Read(chunks + sizeof(std::uintptr_t) * (index / per_chunk), chunk) || chunk == 0) return 0;
    const auto item = chunk +
                      static_cast<std::uintptr_t>(time_of_day_profile::native_layout.ObjectStride) *
                          (index % per_chunk);
    std::uintptr_t object{};
    std::uint32_t item_serial{};
    std::int32_t internal_index{};
    if (!Read(item, object) || object == 0) return 0;
    if (!Read(item + time_of_day_profile::native_layout.RegistrySerial, item_serial) ||
        item_serial != serial) {
        return 0;
    }
    if (!Read(object + time_of_day_profile::native_layout.ObjectIndex, internal_index) ||
        internal_index != static_cast<std::int32_t>(index)) {
        return 0;
    }
    return object;
}

inline bool FindPath(const std::string_view path, AnomalyGenerationHandleV1& handle) {
    handle = {};
    if (g_objects == nullptr ||
        !HasField<AnomalyUe5ObjectsServiceV1, decltype(AnomalyUe5ObjectsServiceV1::find_exact)>(
            g_objects, offsetof(AnomalyUe5ObjectsServiceV1, find_exact)) ||
        g_objects->find_exact == nullptr) {
        return false;
    }
    return g_objects->find_exact(g_objects->user, StringView(path), &handle).code ==
               ANOMALY_STATUS_V1_OK &&
           handle.id != 0;
}

inline bool SnapshotAt(const std::uint32_t index, AnomalyUe5ObjectSnapshotV1& snapshot) {
    snapshot = {};
    snapshot.struct_size = sizeof(snapshot);
    return g_objects != nullptr &&
           HasField<AnomalyUe5ObjectsServiceV1, decltype(AnomalyUe5ObjectsServiceV1::snapshot_at)>(
               g_objects, offsetof(AnomalyUe5ObjectsServiceV1, snapshot_at)) &&
           g_objects->snapshot_at != nullptr &&
           g_objects->snapshot_at(g_objects->user, index, &snapshot).code ==
               ANOMALY_STATUS_V1_OK;
}

inline std::uint32_t ObjectCount() noexcept {
    if (g_objects == nullptr ||
        !HasField<AnomalyUe5ObjectsServiceV1, decltype(AnomalyUe5ObjectsServiceV1::count)>(
            g_objects, offsetof(AnomalyUe5ObjectsServiceV1, count)) ||
        g_objects->count == nullptr) {
        return 0;
    }
    const std::uint64_t count = g_objects->count(g_objects->user);
    return count > kMaximumObjectCount ? kMaximumObjectCount
                                       : static_cast<std::uint32_t>(count);
}

inline bool CollectParameters(const std::uintptr_t function,
                              std::vector<ParameterInfo>& parameters) {
    parameters.clear();
    std::uintptr_t field{};
    if (!Read(function + time_of_day_profile::native_layout.kUeStructPropertyLinkOffset, field))
        return false;
    for (int index = 0; field != 0 && index < kMaximumParameterCount; ++index) {
        ParameterInfo parameter;
        std::uint32_t name_id{};
        if (!Read(field + time_of_day_profile::native_layout.kUeFieldNameOffset, name_id))
            return false;
        parameter.name = NameString(name_id);
        parameter.type = FieldClassOf(field);
        if (!Read(field + time_of_day_profile::native_layout.kUeFieldOffsetOffset,
                  parameter.offset)) {
            return false;
        }
        if (!Read(field + time_of_day_profile::native_layout.kFPropertyElementSizeOffset,
                  parameter.size)) {
            return false;
        }
        parameters.push_back(std::move(parameter));
        std::uintptr_t next{};
        if (!Read(field + time_of_day_profile::native_layout.kUeFieldNextOffset, next) ||
            next == field) {
            break;
        }
        field = next;
    }
    return true;
}

inline std::string DescribeFunction(const FunctionInfo& function) {
    std::string text = "parms=" + std::to_string(function.parms_size) + " params=";
    for (std::size_t index = 0; index < function.parameters.size(); ++index) {
        if (index != 0) text += ",";
        const ParameterInfo& parameter = function.parameters[index];
        text += parameter.name + ":" + parameter.type + "@" + std::to_string(parameter.offset) +
                "/" + std::to_string(parameter.size);
    }
    return text;
}

// 校验注册表扫描或路径查找得到的 UFunction。`detail` 返回实际签名，
// 便于从日志诊断契约不匹配。
inline bool AdoptFunction(const AnomalyGenerationHandleV1 handle, const std::uintptr_t object,
                          FunctionInfo& function, std::string& detail) {
    function = {};
    if (object == 0) {
        detail = "function object is null";
        return false;
    }
    const std::uintptr_t cls = ClassOf(object);
    if (cls == 0 || NameOf(cls) != "Function") {
        detail = "object is not a UFunction";
        return false;
    }
    std::uint16_t parms_size{};
    if (!Read(object + time_of_day_profile::native_layout.kUeFunctionParmsSizeOffset, parms_size) ||
        parms_size > kMaximumParmsSize) {
        detail = "unexpected ParmsSize for " + NameOf(object);
        return false;
    }
    std::vector<ParameterInfo> parameters;
    if (!CollectParameters(object, parameters)) {
        detail = "parameter chain unreadable for " + NameOf(object);
        return false;
    }
    function.handle = handle;
    function.object = object;
    function.owner = OuterOf(object);
    function.parms_size = parms_size;
    function.return_offset = -1;
    for (const ParameterInfo& parameter : parameters) {
        if (parameter.name == "ReturnValue" && parameter.offset >= 0 &&
            static_cast<std::uint32_t>(parameter.offset) < parms_size) {
            function.return_offset = parameter.offset;
            break;
        }
    }
    function.parameters = std::move(parameters);
    return true;
}

// 按对象路径定位 UFunction，再经 AdoptFunction 校验。
inline bool LoadFunction(const std::string_view path, FunctionInfo& function,
                         std::string& detail) {
    function = {};
    AnomalyGenerationHandleV1 handle{};
    if (!FindPath(path, handle)) {
        detail = "object path not found: " + std::string(path);
        return false;
    }
    const std::uintptr_t object = ResolveHandle(handle, true);
    if (object == 0) {
        detail = "handle did not resolve: " + std::string(path);
        return false;
    }
    return AdoptFunction(handle, object, function, detail);
}

// SetTimeOfDayEx(float Time, bool bNeedBroadcast) -> bool：本地设置使用游戏时间单位，
// 不接管任务的时间锁，也不请求广播。参数大小来自反射，不能用 C++ 尾部对齐后的 sizeof。
inline bool IsTimeWriter(const FunctionInfo& function) {
    if (function.parms_size != 6 || function.return_offset != 5 ||
        function.parameters.size() != 3) return false;
    bool value = false;
    bool broadcast = false;
    bool result = false;
    for (const ParameterInfo& parameter : function.parameters) {
        if (parameter.name == "Time" && parameter.type == "FloatProperty" &&
            parameter.offset == 0 && parameter.size == sizeof(float) && !value) {
            value = true;
        } else if (parameter.name == "bNeedBroadcast" && parameter.type == "BoolProperty" &&
                   parameter.offset == 4 && parameter.size == 1 && !broadcast) {
            broadcast = true;
        } else if (parameter.name == "ReturnValue" && parameter.type == "BoolProperty" &&
                   parameter.offset == 5 && parameter.size == 1 && !result) {
            result = true;
        } else return false;
    }
    return value && broadcast && result;
}

// GetTimeOfDayNormalized()：无入参，偏移 0 处一个 float ReturnValue。
inline bool IsFloatGetter(const FunctionInfo& function) {
    return function.parms_size >= sizeof(float) && function.parms_size <= kMaximumParmsSize &&
           function.parameters.size() == 1 &&
           function.parameters[0].name == "ReturnValue" &&
           function.parameters[0].type == "FloatProperty" &&
           function.parameters[0].size == sizeof(float) && function.parameters[0].offset == 0;
}

// ChangeWeather(EWeatherIndex)：偏移 0 处一个整型参数（按字节存储的枚举或 int32），
// 可选一个 bool ReturnValue（void 返回时没有 ReturnValue）。
inline bool IsIntegerWriter(const FunctionInfo& function) {
    const ParameterInfo* value = nullptr;
    const ParameterInfo* result = nullptr;
    for (const ParameterInfo& parameter : function.parameters) {
        if (parameter.name == "ReturnValue") {
            if (result != nullptr || parameter.type != "BoolProperty" || parameter.size != 1)
                return false;
            result = &parameter;
            continue;
        }
        if (value != nullptr) return false;
        value = &parameter;
    }
    if (value == nullptr || value->offset != 0) return false;
    const bool byte_like =
        (value->type == "ByteProperty" || value->type == "EnumProperty") && value->size == 1;
    const bool int_like = value->type == "IntProperty" && value->size == 4;
    if (!(byte_like || int_like) || function.parms_size < value->size) return false;
    if (result != nullptr &&
        (result->offset < 0 ||
         static_cast<std::uint32_t>(result->offset) + result->size > function.parms_size)) {
        return false;
    }
    return true;
}

// GetCurrentWeatherIndex()：无入参，偏移 0 处一个整型 ReturnValue。
inline bool IsIntegerGetter(const FunctionInfo& function) {
    if (function.parameters.size() != 1) return false;
    const ParameterInfo& parameter = function.parameters[0];
    if (parameter.name != "ReturnValue" || parameter.offset != 0) return false;
    const bool byte_like = (parameter.type == "ByteProperty" || parameter.type == "EnumProperty") &&
                           parameter.size == 1;
    const bool int_like = parameter.type == "IntProperty" && parameter.size == 4;
    return (byte_like || int_like) && function.parms_size >= parameter.size;
}

inline bool Invoke(const AnomalyGenerationHandleV1 object,
                   const AnomalyGenerationHandleV1 function, void* parameters,
                   const std::size_t size) {
    if (g_process_events == nullptr) return false;
    constexpr std::size_t required =
        offsetof(AnomalyUe5ProcessEventServiceV1, invoke) +
        sizeof(AnomalyUe5ProcessEventServiceV1::invoke);
    if (g_process_events->struct_size < required || g_process_events->invoke == nullptr)
        return false;
    return g_process_events->invoke(g_process_events->user, object, function, parameters, size).code ==
           ANOMALY_STATUS_V1_OK;
}

inline void Reset() noexcept {
    g_core = nullptr;
    g_names = nullptr;
    g_objects = nullptr;
    g_process_events = nullptr;
    ResetRegistry();
}

}  // 命名空间 time_of_day_ue
