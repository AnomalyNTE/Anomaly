#include "anomaly/ue5_reflection_query.hpp"
#include "anomaly/ue5_ftext.hpp"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace anomaly {
namespace {

constexpr std::uint32_t kMaximumActors = 16384;
constexpr std::uint32_t kMaximumObjects = 16U * 1024U * 1024U;
constexpr std::uint32_t kMaximumObjectChunks = 4096;
constexpr std::int64_t kMaximumLayoutOffset = 64LL * 1024LL * 1024LL;
constexpr std::size_t kMaximumNameBytes = 1024;

std::string Quote(std::string_view value) {
    std::string result;
    result.reserve(value.size() + 2U);
    result.push_back('"');
    for (const unsigned char character : value) {
        switch (character) {
        case '\\': result += "\\\\"; break;
        case '"': result += "\\\""; break;
        case '\n': result += "\\n"; break;
        case '\r': result += "\\r"; break;
        case '\t': result += "\\t"; break;
        default:
            if (character < 0x20U) {
                constexpr char kHex[] = "0123456789abcdef";
                result += "\\u00";
                result.push_back(kHex[character >> 4U]);
                result.push_back(kHex[character & 0x0fU]);
            } else {
                result.push_back(static_cast<char>(character));
            }
            break;
        }
    }
    result.push_back('"');
    return result;
}

std::string Error(std::string_view message) {
    return "{\"ok\":false,\"error\":" + Quote(message) + "}";
}

std::string Ok(std::string_view payload) {
    return "{\"ok\":true," + std::string(payload) + "}";
}

std::string_view Trim(std::string_view value) noexcept {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1U);
}

std::pair<std::string_view, std::string_view> Shift(std::string_view value) noexcept {
    value = Trim(value);
    const auto split = value.find_first_of(" \t");
    if (split == std::string_view::npos) return {value, {}};
    return {value.substr(0, split), Trim(value.substr(split + 1U))};
}

std::optional<std::uint64_t> ParseUnsigned(std::string_view value) noexcept {
    if (value.empty()) return std::nullopt;
    std::uint64_t result{};
    const auto parsed = std::from_chars(
        value.data(), value.data() + value.size(), result, 10);
    return parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size()
        ? std::optional(result)
        : std::nullopt;
}

std::string HexAddress(std::uintptr_t value) {
    constexpr char kHex[] = "0123456789ABCDEF";
    std::string result{"0x"};
    bool started{};
    for (int shift = static_cast<int>(sizeof(value) * 8U) - 4; shift >= 0; shift -= 4) {
        const auto nibble = static_cast<unsigned>((value >> shift) & 0xfU);
        if (nibble != 0U || started || shift == 0) {
            started = true;
            result.push_back(kHex[nibble]);
        }
    }
    return result;
}

bool AddAddress(
    const std::uintptr_t base,
    const std::int64_t offset,
    std::uintptr_t& result) noexcept {
    if (base == 0 || offset < 0 ||
        static_cast<std::uint64_t>(offset) >
            (std::numeric_limits<std::uintptr_t>::max)() - base) {
        return false;
    }
    result = base + static_cast<std::uintptr_t>(offset);
    return true;
}

bool AddUnsignedAddress(
    const std::uintptr_t base,
    const std::uint64_t offset,
    std::uintptr_t& result) noexcept {
    if (base == 0 || offset > (std::numeric_limits<std::uintptr_t>::max)() - base) {
        return false;
    }
    result = base + static_cast<std::uintptr_t>(offset);
    return true;
}

template <typename Value>
bool ReadValue(
    const SymbolMemory& memory,
    const std::uintptr_t address,
    Value& value) noexcept {
    return address != 0 && memory.Read(address, &value, sizeof(value));
}

std::optional<std::int64_t> Layout(
    const BuildProfile& profile,
    const std::string_view key) noexcept {
    const auto found = profile.layout.find(key);
    if (found == profile.layout.end() || found->second < 0 ||
        found->second > kMaximumLayoutOffset) {
        return std::nullopt;
    }
    return found->second;
}

bool HasLayout(
    const BuildProfile& profile,
    std::initializer_list<std::string_view> keys) noexcept {
    return std::all_of(keys.begin(), keys.end(), [&profile](const std::string_view key) {
        return Layout(profile, key).has_value();
    });
}

char LowerAscii(const char value) noexcept {
    return static_cast<char>(std::tolower(static_cast<unsigned char>(value)));
}

bool EqualsInsensitive(std::string_view left, std::string_view right) noexcept {
    return left.size() == right.size() && std::equal(
        left.begin(), left.end(), right.begin(), [](const char first, const char second) {
            return LowerAscii(first) == LowerAscii(second);
        });
}

bool ContainsInsensitive(std::string_view value, std::string_view filter) noexcept {
    if (filter == "*") return true;
    if (filter.empty() || filter.size() > value.size()) return false;
    return std::search(
               value.begin(), value.end(), filter.begin(), filter.end(),
               [](const char left, const char right) {
                   return LowerAscii(left) == LowerAscii(right);
               }) != value.end();
}

struct ParsedRequest final {
    enum class Kind : std::uint8_t { Actors, Functions, Objects };

    Kind kind{};
    std::string_view filter;
    std::size_t limit{};
    std::uint32_t cursor{};
};

std::optional<ParsedRequest> ParseRequest(
    std::string_view request,
    const Ue5ReflectionQueryOptions& options,
    std::string& error) {
    const auto [kind, after_kind] = Shift(request);
    ParsedRequest parsed;
    if (kind == "actors") {
        parsed.kind = ParsedRequest::Kind::Actors;
    } else if (kind == "functions") {
        parsed.kind = ParsedRequest::Kind::Functions;
    } else if (kind == "objects") {
        parsed.kind = ParsedRequest::Kind::Objects;
    } else {
        error = "usage: ue actors|objects|functions <filter|*> [limit] [cursor]";
        return std::nullopt;
    }

    const auto [filter, after_filter] = Shift(after_kind);
    if (filter.empty() || filter.size() > 128U) {
        error = "reflection filter must contain 1 to 128 bytes";
        return std::nullopt;
    }
    parsed.filter = filter;
    parsed.limit = (std::min)(options.maximum_results, std::size_t{64});
    if (parsed.limit == 0 || options.maximum_objects_per_request == 0) {
        error = "reflection query limits are disabled";
        return std::nullopt;
    }

    const auto [limit_text, after_limit] = Shift(after_filter);
    if (!limit_text.empty()) {
        const auto limit = ParseUnsigned(limit_text);
        if (!limit || *limit == 0 || *limit > options.maximum_results) {
            error = "reflection limit is outside the configured bound";
            return std::nullopt;
        }
        parsed.limit = static_cast<std::size_t>(*limit);
    }

    const auto [cursor_text, trailing] = Shift(after_limit);
    if (!cursor_text.empty()) {
        const auto cursor = ParseUnsigned(cursor_text);
        if (!cursor || *cursor > (std::numeric_limits<std::uint32_t>::max)()) {
            error = "reflection cursor is invalid";
            return std::nullopt;
        }
        parsed.cursor = static_cast<std::uint32_t>(*cursor);
    }
    if (!trailing.empty()) {
        error = "reflection query has too many arguments";
        return std::nullopt;
    }
    return parsed;
}

class NameResolver final {
public:
    NameResolver(const BuildProfile& profile, const ProfileResolutionSnapshot& resolution,
                 const SymbolMemory& memory) noexcept
        : profile_(profile), resolution_(resolution), memory_(memory) {
        const auto* const symbol = resolution_.FindSymbol("ue5.FNamePool");
        const auto blocks_offset = Layout(profile_, "names.blocksOffset");
        const auto block_bits = Layout(profile_, "names.blockBits");
        const auto entry_stride = Layout(profile_, "names.entryStride");
        const auto length_shift = Layout(profile_, "names.headerLengthShift");
        if (symbol != nullptr && symbol->Available() && blocks_offset && block_bits &&
            entry_stride && length_shift && *block_bits > 0 && *block_bits < 31 &&
            *entry_stride > 0 && *length_shift > 0 && *length_shift < 16) {
            available_ = true;
            names_address_ = symbol->address;
            blocks_offset_ = static_cast<std::uint64_t>(*blocks_offset);
            block_bits_ = static_cast<std::uint32_t>(*block_bits);
            entry_stride_ = static_cast<std::uint64_t>(*entry_stride);
            length_shift_ = static_cast<std::uint32_t>(*length_shift);
        }
    }

    [[nodiscard]] bool Available() const noexcept {
        return available_;
    }

    [[nodiscard]] std::string Resolve(const std::uint32_t id) const noexcept {
        if (id == 0 || !available_) return {};
        if (const auto cached = name_cache_.find(id); cached != name_cache_.end()) {
            return cached->second;
        }
        const std::uint32_t block_index = id >> block_bits_;
        const std::uint32_t entry_index = id & ((std::uint32_t{1} << block_bits_) - 1U);
        std::uintptr_t block{};
        if (const auto cached_block = block_cache_.find(block_index);
            cached_block != block_cache_.end()) {
            block = cached_block->second;
        } else {
            const auto block_stride = static_cast<std::uint64_t>(block_index) *
                sizeof(std::uintptr_t);
            std::uintptr_t block_slot{};
            if (block_stride > static_cast<std::uint64_t>(kMaximumLayoutOffset) ||
                !AddUnsignedAddress(names_address_, blocks_offset_ + block_stride, block_slot) ||
                !ReadValue(memory_, block_slot, block) || block == 0) {
                return {};
            }
            block_cache_.emplace(block_index, block);
        }

        const auto entry_distance = static_cast<std::uint64_t>(entry_index) * entry_stride_;
        std::uintptr_t entry{};
        std::uint16_t header{};
        if (!AddUnsignedAddress(block, entry_distance, entry) ||
            !ReadValue(memory_, entry, header)) {
            return {};
        }
        const std::size_t length = header >> length_shift_;
        const bool wide = (header & 1U) != 0;
        if (length == 0 || length > kMaximumNameBytes) return {};
        std::uintptr_t text{};
        if (!AddUnsignedAddress(entry, sizeof(header), text)) return {};
        std::string result;
        if (!wide) {
            result.resize(length);
            if (!memory_.Read(text, result.data(), result.size())) return {};
        } else {
            std::vector<wchar_t> wide_value(length);
            if (!memory_.Read(text, wide_value.data(), wide_value.size() * sizeof(wchar_t))) return {};
            const int required = WideCharToMultiByte(
                CP_UTF8, WC_ERR_INVALID_CHARS, wide_value.data(), static_cast<int>(wide_value.size()),
                nullptr, 0, nullptr, nullptr);
            if (required <= 0) return {};
            result.resize(static_cast<std::size_t>(required));
            if (WideCharToMultiByte(
                    CP_UTF8, WC_ERR_INVALID_CHARS, wide_value.data(), static_cast<int>(wide_value.size()),
                    result.data(), required, nullptr, nullptr) != required) {
                return {};
            }
        }
        name_cache_.emplace(id, result);
        return result;
    }

    [[nodiscard]] std::string ResolveFText(const std::uintptr_t address) const noexcept {
        return ReadUe5FTextUtf8(profile_, resolution_, memory_, address);
    }

private:
    const BuildProfile& profile_;
    const ProfileResolutionSnapshot& resolution_;
    const SymbolMemory& memory_;
    bool available_{};
    std::uintptr_t names_address_{};
    std::uint64_t blocks_offset_{};
    std::uint32_t block_bits_{};
    std::uint64_t entry_stride_{};
    std::uint32_t length_shift_{};
    mutable std::unordered_map<std::uint32_t, std::uintptr_t> block_cache_;
    mutable std::unordered_map<std::uint32_t, std::string> name_cache_;
};

std::optional<std::uintptr_t> ParseAddress(std::string_view value) noexcept {
    if (value.empty()) return std::nullopt;
    const std::string owned(value);
    char* end{};
    const auto parsed = _strtoui64(owned.c_str(), &end, 0);
    if (end == owned.c_str() || *end != '\0' ||
        parsed > static_cast<unsigned long long>((std::numeric_limits<std::uintptr_t>::max)())) {
        return std::nullopt;
    }
    return static_cast<std::uintptr_t>(parsed);
}

std::string NameQuery(
    const Ue5ReflectionQueryContext& context, std::string_view argument) noexcept {
    const auto [id_text, trailing] = Shift(argument);
    if (id_text.empty() || !trailing.empty()) return Error("usage: ue fname <id>");
    const auto id = ParseUnsigned(id_text);
    if (!id || *id > UINT32_MAX) return Error("FName id is invalid");
    NameResolver names(context.profile, context.resolution, context.memory);
    const auto value = names.Resolve(static_cast<std::uint32_t>(*id));
    if (value.empty()) return Error("FName is unavailable");
    return Ok("\"kind\":\"fname\",\"id\":" + std::to_string(*id) +
              ",\"value\":" + Quote(value));
}

std::string FTextQuery(
    const Ue5ReflectionQueryContext& context, std::string_view argument) noexcept {
    const auto [address_text, trailing] = Shift(argument);
    if (address_text.empty() || !trailing.empty()) return Error("usage: ue ftext <address>");
    const auto address = ParseAddress(address_text);
    if (!address) return Error("FText address is invalid");
    NameResolver names(context.profile, context.resolution, context.memory);
    const auto value = names.ResolveFText(*address);
    if (value.empty()) return Error("FText is unavailable");
    return Ok("\"kind\":\"ftext\",\"address\":" + HexAddress(*address) +
              ",\"value\":" + Quote(value));
}

struct ObjectDescription final {
    std::string name;
    std::string class_name;
    std::string outer_name;
};

bool DescribeObject(
    const Ue5ReflectionQueryContext& context,
    const NameResolver& names,
    const std::uintptr_t object,
    ObjectDescription& output) noexcept {
    const auto name_offset = Layout(context.profile, "object.nameOffset");
    const auto class_offset = Layout(context.profile, "object.class");
    const auto outer_offset = Layout(context.profile, "object.outer");
    if (!name_offset || !class_offset || !outer_offset) return false;

    std::uintptr_t field{};
    std::uint32_t name_id{};
    if (!AddAddress(object, *name_offset, field) || !ReadValue(context.memory, field, name_id)) {
        return false;
    }
    output.name = names.Resolve(name_id);

    std::uintptr_t class_object{};
    if (AddAddress(object, *class_offset, field) && ReadValue(context.memory, field, class_object) &&
        class_object != 0 && AddAddress(class_object, *name_offset, field) &&
        ReadValue(context.memory, field, name_id)) {
        output.class_name = names.Resolve(name_id);
    }

    std::uintptr_t outer_object{};
    if (AddAddress(object, *outer_offset, field) && ReadValue(context.memory, field, outer_object) &&
        outer_object != 0 && AddAddress(outer_object, *name_offset, field) &&
        ReadValue(context.memory, field, name_id)) {
        output.outer_name = names.Resolve(name_id);
    }
    return true;
}

std::string FunctionPropsQuery(
    const Ue5ReflectionQueryContext& context, std::string_view argument) noexcept {
    const auto [address_text, trailing] = Shift(argument);
    if (address_text.empty() || !trailing.empty()) return Error("usage: ue fnprops <address>");
    const auto function = ParseAddress(address_text);
    if (!function) return Error("UFunction address is invalid");
    if (!context.resolution.FeatureAvailable("ue5.functions")) {
        return Error("ue5.functions is unavailable for the selected profile");
    }
    if (!HasLayout(context.profile, {
            "object.class", "object.nameOffset", "object.outer",
            "ustruct.propertyLink", "ffield.next", "ffield.class", "ffield.name",
            "ffieldClass.name", "fproperty.arrayDim", "fproperty.elementSize",
            "fproperty.offsetInternal", "fboolProperty.fieldSize",
            "fboolProperty.byteOffset", "fboolProperty.byteMask",
            "fboolProperty.fieldMask", "fstructProperty.struct",
            "fobjectProperty.propertyClass", "farrayProperty.inner",
            "fclassProperty.metaClass"})) {
        return Error("ue5.fnprops layout is unavailable for the selected profile");
    }
    const NameResolver names(context.profile, context.resolution, context.memory);
    if (!names.Available()) {
        return Error("ue5.FNamePool layout is unavailable for the selected profile");
    }
    ObjectDescription description;
    if (!DescribeObject(context, names, *function, description) ||
        (description.name.empty() && description.class_name.empty())) {
        return Error("UFunction object is unreadable");
    }

    std::uintptr_t field{};
    std::uint8_t num_parms{};
    std::uint16_t parms_size{};
    std::uint16_t return_offset{};
    const auto num_parms_key = Layout(context.profile, "ufunction.numParms");
    const auto parms_size_key = Layout(context.profile, "ufunction.parmsSize");
    const auto return_offset_key = Layout(context.profile, "ufunction.returnValueOffset");
    const bool metadata_readable =
        num_parms_key.has_value() &&
        AddAddress(*function, *num_parms_key, field) &&
        ReadValue(context.memory, field, num_parms) &&
        parms_size_key.has_value() &&
        AddAddress(*function, *parms_size_key, field) &&
        ReadValue(context.memory, field, parms_size) &&
        return_offset_key.has_value() &&
        AddAddress(*function, *return_offset_key, field) &&
        ReadValue(context.memory, field, return_offset);

    const auto children_key = *Layout(context.profile, "ustruct.propertyLink");
    const auto next_key = *Layout(context.profile, "ffield.next");
    const auto name_key = *Layout(context.profile, "ffield.name");
    const auto class_key = *Layout(context.profile, "ffield.class");
    const auto class_name_key = *Layout(context.profile, "ffieldClass.name");
    const auto array_dim_key = *Layout(context.profile, "fproperty.arrayDim");
    const auto element_size_key = *Layout(context.profile, "fproperty.elementSize");
    const auto offset_internal_key = *Layout(context.profile, "fproperty.offsetInternal");
    const auto bool_field_size_key = *Layout(context.profile, "fboolProperty.fieldSize");
    const auto bool_byte_offset_key = *Layout(context.profile, "fboolProperty.byteOffset");
    const auto bool_byte_mask_key = *Layout(context.profile, "fboolProperty.byteMask");
    const auto bool_field_mask_key = *Layout(context.profile, "fboolProperty.fieldMask");
    const auto struct_struct_key = *Layout(context.profile, "fstructProperty.struct");
    const auto object_property_class_key = *Layout(context.profile, "fobjectProperty.propertyClass");
    const auto array_inner_key = *Layout(context.profile, "farrayProperty.inner");
    const auto class_meta_class_key = *Layout(context.profile, "fclassProperty.metaClass");

    const auto resolve_object_name = [&](const std::uintptr_t object,
                                        const std::string fallback) -> std::string {
        std::uintptr_t slot{};
        std::uint32_t id{};
        const auto name_offset = Layout(context.profile, "object.nameOffset");
        if (object == 0 || !name_offset ||
            !AddAddress(object, *name_offset, slot) ||
            !ReadValue(context.memory, slot, id)) {
            return fallback;
        }
        const auto resolved = names.Resolve(id);
        return resolved.empty() ? fallback : resolved;
    };
    const auto resolve_ffield_name = [&](const std::uintptr_t ffield) -> std::string {
        std::uintptr_t slot{};
        std::uint32_t id{};
        if (ffield == 0 || !AddAddress(ffield, name_key, slot) ||
            !ReadValue(context.memory, slot, id)) {
            return {};
        }
        return names.Resolve(id);
    };
    const auto resolve_ffield_class = [&](const std::uintptr_t ffield) -> std::string {
        std::uintptr_t slot{};
        std::uintptr_t field_class{};
        std::uint32_t id{};
        if (ffield == 0 || !AddAddress(ffield, class_key, slot) ||
            !ReadValue(context.memory, slot, field_class) || field_class == 0 ||
            !AddAddress(field_class, class_name_key, slot) ||
            !ReadValue(context.memory, slot, id)) {
            return {};
        }
        return names.Resolve(id);
    };

    std::string properties;
    std::size_t property_count{};
    std::uintptr_t child_slot{};
    std::uintptr_t child{};
    if (AddAddress(*function, children_key, child_slot)) {
        ReadValue(context.memory, child_slot, child);
        while (child != 0 && property_count < 512U) {
            const auto property_name = resolve_ffield_name(child);
            const auto property_class = resolve_ffield_class(child);
            std::int32_t offset_internal{};
            std::int32_t array_dim{};
            std::int32_t element_size{};
            std::uintptr_t slot{};
            const bool base_readable =
                AddAddress(child, offset_internal_key, slot) &&
                ReadValue(context.memory, slot, offset_internal) &&
                AddAddress(child, array_dim_key, slot) &&
                ReadValue(context.memory, slot, array_dim) &&
                AddAddress(child, element_size_key, slot) &&
                ReadValue(context.memory, slot, element_size);
            if (property_count != 0) properties.push_back(',');
            properties += "{\"name\":";
            properties += Quote(property_name);
            properties += ",\"type\":";
            properties += Quote(property_class);
            if (base_readable) {
                properties += ",\"offset\":" + std::to_string(offset_internal) +
                    ",\"arrayDim\":" + std::to_string(array_dim) +
                    ",\"elementSize\":" + std::to_string(element_size);
            }
            if (property_class == "BoolProperty") {
                std::uint8_t field_size{};
                std::uint8_t byte_offset{};
                std::uint8_t byte_mask{};
                std::uint8_t field_mask{};
                const bool bool_readable =
                    AddAddress(child, bool_field_size_key, slot) &&
                    ReadValue(context.memory, slot, field_size) &&
                    AddAddress(child, bool_byte_offset_key, slot) &&
                    ReadValue(context.memory, slot, byte_offset) &&
                    AddAddress(child, bool_byte_mask_key, slot) &&
                    ReadValue(context.memory, slot, byte_mask) &&
                    AddAddress(child, bool_field_mask_key, slot) &&
                    ReadValue(context.memory, slot, field_mask);
                if (bool_readable) {
                    properties += ",\"bit\":" + std::to_string(field_size) +
                        ",\"byteOffset\":" + std::to_string(byte_offset) +
                        ",\"byteMask\":" + std::to_string(byte_mask) +
                        ",\"fieldMask\":" + std::to_string(field_mask);
                }
            } else if (property_class == "StructProperty") {
                std::uintptr_t structure{};
                if (AddAddress(child, struct_struct_key, slot) &&
                    ReadValue(context.memory, slot, structure)) {
                    properties += ",\"struct\":";
                    properties += Quote(resolve_object_name(structure, {}));
                }
            } else if (property_class == "ObjectProperty" ||
                       property_class == "ObjectPtrProperty" ||
                       property_class == "SoftObjectProperty") {
                std::uintptr_t property_class_object{};
                if (AddAddress(child, object_property_class_key, slot) &&
                    ReadValue(context.memory, slot, property_class_object)) {
                    properties += ",\"objectClass\":";
                    properties += Quote(resolve_object_name(property_class_object, {}));
                }
            } else if (property_class == "ArrayProperty") {
                std::uintptr_t inner{};
                if (AddAddress(child, array_inner_key, slot) &&
                    ReadValue(context.memory, slot, inner) && inner != 0) {
                    properties += ",\"inner\":{\"name\":";
                    properties += Quote(resolve_ffield_name(inner));
                    properties += ",\"type\":";
                    properties += Quote(resolve_ffield_class(inner));
                    std::int32_t inner_element_size{};
                    if (AddAddress(inner, element_size_key, slot) &&
                        ReadValue(context.memory, slot, inner_element_size)) {
                        properties += ",\"elementSize\":" + std::to_string(inner_element_size);
                    }
                    if (const auto inner_class = resolve_ffield_class(inner);
                        inner_class == "StructProperty") {
                        std::uintptr_t structure{};
                        if (AddAddress(inner, struct_struct_key, slot) &&
                            ReadValue(context.memory, slot, structure)) {
                            properties += ",\"struct\":";
                            properties += Quote(resolve_object_name(structure, {}));
                        }
                    }
                    properties += '}';
                }
            } else if (property_class == "ClassProperty" ||
                       property_class == "SoftClassProperty") {
                std::uintptr_t meta_class{};
                if (AddAddress(child, class_meta_class_key, slot) &&
                    ReadValue(context.memory, slot, meta_class)) {
                    properties += ",\"metaClass\":";
                    properties += Quote(resolve_object_name(meta_class, {}));
                }
            }
            properties += '}';
            ++property_count;
            std::uintptr_t next{};
            if (!AddAddress(child, next_key, slot) ||
                !ReadValue(context.memory, slot, next)) {
                break;
            }
            child = next;
        }
    }

    std::string payload =
        "\"kind\":\"fnprops\",\"address\":" + HexAddress(*function) +
        ",\"name\":" + Quote(description.name) +
        ",\"class\":" + Quote(description.class_name) +
        ",\"owner\":" + Quote(description.outer_name) +
        ",\"metadataReadable\":" + std::string(metadata_readable ? "true" : "false");
    if (metadata_readable) {
        payload += ",\"numParms\":" + std::to_string(num_parms) +
            ",\"parmsSize\":" + std::to_string(parms_size) +
            ",\"returnValueOffset\":" + std::to_string(return_offset);
    }
    payload += ",\"propertyCount\":" + std::to_string(property_count) +
        ",\"properties\":[" + properties + "]";
    return Ok(payload);
}



bool Matches(const ObjectDescription& value, const std::string_view filter) noexcept {
    return ContainsInsensitive(value.name, filter) ||
        ContainsInsensitive(value.class_name, filter) ||
        ContainsInsensitive(value.outer_name, filter);
}

struct ObjectRegistry final {
    std::uintptr_t items{};
    std::uint32_t count{};
    std::uint32_t max_count{};
    std::uint32_t max_chunks{};
    std::uint32_t num_chunks{};
    std::uint32_t chunk_size{};
    std::uint32_t item_stride{};
    std::uint32_t object_offset{};
    std::uint32_t serial_offset{};
};

bool LoadObjectRegistry(
    const Ue5ReflectionQueryContext& context,
    ObjectRegistry& output) noexcept {
    const auto* const objects = context.resolution.FindSymbol("ue5.GObjects");
    const auto items_offset = Layout(context.profile, "objects.itemsOffset");
    const auto count_offset = Layout(context.profile, "objects.countOffset");
    const auto max_count_offset = Layout(context.profile, "objects.maxCountOffset");
    const auto max_chunks_offset = Layout(context.profile, "objects.maxChunksOffset");
    const auto num_chunks_offset = Layout(context.profile, "objects.numChunksOffset");
    const auto chunk_size = Layout(context.profile, "objects.chunkSize");
    const auto item_stride = Layout(context.profile, "objects.itemStride");
    const auto object_offset = Layout(context.profile, "objects.objectOffset");
    const auto serial_offset = Layout(context.profile, "objects.serialOffset");
    const auto chunk_count_size = Layout(context.profile, "objects.chunkCountSize").value_or(
        static_cast<std::int64_t>(sizeof(std::uint32_t)));
    if (objects == nullptr || !objects->Available() || !items_offset || !count_offset ||
        !max_count_offset || !max_chunks_offset || !num_chunks_offset || !chunk_size ||
        !item_stride || !object_offset || !serial_offset || *items_offset > 4096 ||
        *count_offset > 4096 || *max_count_offset > 4096 || *max_chunks_offset > 4096 ||
        *num_chunks_offset > 4096 || *chunk_size <= 0 ||
        *chunk_size > static_cast<std::int64_t>(kMaximumObjects) ||
        (*chunk_size & (*chunk_size - 1)) != 0 ||
        *item_stride < static_cast<std::int64_t>(sizeof(std::uintptr_t)) ||
        *item_stride > 4096 || *object_offset > *item_stride -
            static_cast<std::int64_t>(sizeof(std::uintptr_t)) ||
        *serial_offset > *item_stride - static_cast<std::int64_t>(sizeof(std::uint32_t)) ||
        (chunk_count_size != static_cast<std::int64_t>(sizeof(std::uint16_t)) &&
         chunk_count_size != static_cast<std::int64_t>(sizeof(std::uint32_t)))) {
        return false;
    }

    ObjectRegistry registry;
    registry.chunk_size = static_cast<std::uint32_t>(*chunk_size);
    registry.item_stride = static_cast<std::uint32_t>(*item_stride);
    registry.object_offset = static_cast<std::uint32_t>(*object_offset);
    registry.serial_offset = static_cast<std::uint32_t>(*serial_offset);
    std::uintptr_t field{};
    if (!AddAddress(objects->address, *items_offset, field) ||
        !ReadValue(context.memory, field, registry.items) || registry.items == 0 ||
        !AddAddress(objects->address, *count_offset, field) ||
        !ReadValue(context.memory, field, registry.count) ||
        !AddAddress(objects->address, *max_count_offset, field) ||
        !ReadValue(context.memory, field, registry.max_count) ||
        !AddAddress(objects->address, *max_chunks_offset, field) ||
        !AddAddress(objects->address, *num_chunks_offset, field)) {
        return false;
    }

    const auto read_chunk_count = [&](const std::uintptr_t address, std::uint32_t& value) {
        if (chunk_count_size == static_cast<std::int64_t>(sizeof(std::uint16_t))) {
            std::uint16_t packed{};
            if (!ReadValue(context.memory, address, packed)) return false;
            value = packed;
            return true;
        }
        return ReadValue(context.memory, address, value);
    };
    std::uintptr_t max_chunks_address{};
    std::uintptr_t num_chunks_address{};
    if (!AddAddress(objects->address, *max_chunks_offset, max_chunks_address) ||
        !AddAddress(objects->address, *num_chunks_offset, num_chunks_address) ||
        !read_chunk_count(max_chunks_address, registry.max_chunks) ||
        !read_chunk_count(num_chunks_address, registry.num_chunks) || registry.count > registry.max_count ||
        registry.max_count == 0 || registry.max_count > kMaximumObjects ||
        registry.max_chunks == 0 || registry.max_chunks > kMaximumObjectChunks ||
        registry.num_chunks > registry.max_chunks ||
        static_cast<std::uint64_t>(registry.max_count) >
            static_cast<std::uint64_t>(registry.max_chunks) * registry.chunk_size) {
        return false;
    }
    const auto required_chunks = registry.count == 0 ? 0U :
        static_cast<std::uint32_t>(
            (static_cast<std::uint64_t>(registry.count) + registry.chunk_size - 1U) /
            registry.chunk_size);
    if (required_chunks > registry.num_chunks) return false;
    output = registry;
    return true;
}

bool ReadObjectSlot(
    const Ue5ReflectionQueryContext& context,
    const ObjectRegistry& registry,
    const std::uint32_t index,
    std::uintptr_t& object,
    std::uint32_t& serial) noexcept {
    if (index >= registry.count || registry.chunk_size == 0) return false;
    const std::uint32_t page = index / registry.chunk_size;
    const std::uint32_t slot = index % registry.chunk_size;
    if (page >= registry.num_chunks) return false;
    std::uintptr_t page_slot{};
    std::uintptr_t chunk{};
    std::uintptr_t item{};
    std::uintptr_t object_address{};
    std::uintptr_t serial_address{};
    return AddUnsignedAddress(
               registry.items, static_cast<std::uint64_t>(page) * sizeof(std::uintptr_t), page_slot) &&
        ReadValue(context.memory, page_slot, chunk) && chunk != 0 &&
        AddUnsignedAddress(
            chunk, static_cast<std::uint64_t>(slot) * registry.item_stride, item) &&
        AddUnsignedAddress(item, registry.object_offset, object_address) &&
        AddUnsignedAddress(item, registry.serial_offset, serial_address) &&
        ReadValue(context.memory, object_address, object) &&
        ReadValue(context.memory, serial_address, serial);
}

std::string ActorsJson(
    const Ue5ReflectionQueryContext& context,
    const ParsedRequest& request) {
    if (!context.resolution.FeatureAvailable("ue5.actors")) {
        return Error("ue5.actors is unavailable for the selected profile");
    }
    if (!HasLayout(context.profile, {
            "world.persistentLevel", "level.actors", "object.class", "object.nameOffset", "object.outer"})) {
        return Error("ue5.actors layout is unavailable for the selected profile");
    }
    const auto* const world_symbol = context.resolution.FindSymbol("ue5.GWorld");
    if (world_symbol == nullptr || !world_symbol->Available()) {
        return Error("ue5.GWorld is unavailable for the selected profile");
    }
    const NameResolver names(context.profile, context.resolution, context.memory);
    if (!names.Available()) return Error("ue5.FNamePool layout is unavailable for the selected profile");

    std::uintptr_t world{};
    const auto persistent_level_offset = *Layout(context.profile, "world.persistentLevel");
    const auto actors_offset = *Layout(context.profile, "level.actors");
    std::uintptr_t field{};
    std::uintptr_t level{};
    if (!ReadValue(context.memory, world_symbol->address, world) || world == 0 ||
        !AddAddress(world, persistent_level_offset, field) ||
        !ReadValue(context.memory, field, level) || level == 0) {
        return Error("current world or persistent level is unavailable");
    }

    struct ArrayHeader final {
        std::uintptr_t data{};
        std::int32_t count{};
        std::int32_t capacity{};
    } actors;
    if (!AddAddress(level, actors_offset, field) ||
        !ReadValue(context.memory, field, actors) || actors.count < 0 ||
        actors.count > static_cast<std::int32_t>(kMaximumActors) || actors.capacity < actors.count ||
        (actors.count != 0 && actors.data == 0)) {
        return Error("persistent level actor array is unavailable or outside the supported bound");
    }
    const std::uint32_t count = static_cast<std::uint32_t>(actors.count);
    if (request.cursor > count) return Error("actor cursor is beyond the current actor array");
    const std::uint32_t maximum_scan = static_cast<std::uint32_t>((std::min)(
        context.options.maximum_objects_per_request,
        static_cast<std::size_t>((std::numeric_limits<std::uint32_t>::max)())));
    const std::uint32_t end = (std::min)(count, request.cursor + (std::min)(
        maximum_scan, count - request.cursor));

    std::string entries;
    std::size_t matched{};
    std::size_t unreadable{};
    std::uint32_t next = end;
    for (std::uint32_t slot = request.cursor; slot < end; ++slot) {
        std::uintptr_t object_slot{};
        std::uintptr_t actor{};
        if (!AddUnsignedAddress(
                actors.data, static_cast<std::uint64_t>(slot) * sizeof(std::uintptr_t), object_slot) ||
            !ReadValue(context.memory, object_slot, actor)) {
            ++unreadable;
            continue;
        }
        if (actor == 0) continue;
        ObjectDescription description;
        if (!DescribeObject(context, names, actor, description)) {
            ++unreadable;
            continue;
        }
        if (!Matches(description, request.filter)) continue;
        if (matched != 0) entries.push_back(',');
        entries += "{\"slot\":" + std::to_string(slot) +
            ",\"address\":" + Quote(HexAddress(actor)) +
            ",\"name\":" + Quote(description.name) +
            ",\"class\":" + Quote(description.class_name) +
            ",\"outer\":" + Quote(description.outer_name) + "}";
        ++matched;
        if (matched == request.limit) {
            next = slot + 1U;
            break;
        }
    }
    const bool complete = next >= count;
    return Ok(std::string{"\"profileMode\":\"exact\""} +
              ",\"kind\":\"actors\",\"filter\":" + Quote(request.filter) +
              ",\"actorCount\":" + std::to_string(count) +
              ",\"cursor\":" + std::to_string(request.cursor) +
              ",\"nextCursor\":" + (complete ? std::string("null") : std::to_string(next)) +
              ",\"complete\":" + (complete ? "true" : "false") +
              ",\"scanned\":" + std::to_string(next - request.cursor) +
              ",\"unreadable\":" + std::to_string(unreadable) +
              ",\"actors\":[" + entries + "]");
}

std::string FunctionsJson(
    const Ue5ReflectionQueryContext& context,
    const ParsedRequest& request) {
    if (!context.resolution.FeatureAvailable("ue5.functions")) {
        return Error("ue5.functions is unavailable for the selected profile");
    }
    if (!HasLayout(context.profile, {
            "object.class", "object.nameOffset", "object.outer", "ufunction.numParms",
            "ufunction.parmsSize", "ufunction.returnValueOffset"})) {
        return Error("ue5.functions layout is unavailable for the selected profile");
    }
    const NameResolver names(context.profile, context.resolution, context.memory);
    if (!names.Available()) return Error("ue5.FNamePool layout is unavailable for the selected profile");
    ObjectRegistry registry;
    if (!LoadObjectRegistry(context, registry)) {
        return Error("ue5.GObjects registry is unavailable for the selected profile");
    }
    if (request.cursor > registry.count) return Error("function cursor is beyond the current object registry");

    const std::uint32_t maximum_scan = static_cast<std::uint32_t>((std::min)(
        context.options.maximum_objects_per_request,
        static_cast<std::size_t>((std::numeric_limits<std::uint32_t>::max)())));
    const std::uint32_t end = (std::min)(registry.count, request.cursor + (std::min)(
        maximum_scan, registry.count - request.cursor));
    const auto name_offset = *Layout(context.profile, "object.nameOffset");
    const auto class_offset = *Layout(context.profile, "object.class");
    const auto num_parms_offset = *Layout(context.profile, "ufunction.numParms");
    const auto parms_size_offset = *Layout(context.profile, "ufunction.parmsSize");
    const auto return_value_offset = *Layout(context.profile, "ufunction.returnValueOffset");

    std::unordered_map<std::uintptr_t, bool> function_class_cache;
    std::unordered_map<std::uint32_t, std::uintptr_t> chunk_cache;
    std::string entries;
    std::size_t matched{};
    std::size_t unreadable{};
    std::uint32_t next = end;
    for (std::uint32_t index = request.cursor; index < end; ++index) {
        std::uintptr_t object{};
        std::uint32_t serial{};
        const std::uint32_t page = index / registry.chunk_size;
        const std::uint32_t slot = index % registry.chunk_size;
        std::uintptr_t chunk{};
        if (const auto cached_chunk = chunk_cache.find(page); cached_chunk != chunk_cache.end()) {
            chunk = cached_chunk->second;
        } else if (page < registry.num_chunks) {
            std::uintptr_t page_slot{};
            if (AddUnsignedAddress(
                    registry.items, static_cast<std::uint64_t>(page) * sizeof(std::uintptr_t),
                    page_slot) &&
                ReadValue(context.memory, page_slot, chunk) && chunk != 0) {
                chunk_cache.emplace(page, chunk);
            }
        }
        std::uintptr_t item{};
        std::uintptr_t object_address{};
        std::uintptr_t serial_address{};
        if (chunk == 0 ||
            !AddUnsignedAddress(chunk, static_cast<std::uint64_t>(slot) * registry.item_stride, item) ||
            !AddUnsignedAddress(item, registry.object_offset, object_address) ||
            !AddUnsignedAddress(item, registry.serial_offset, serial_address) ||
            !ReadValue(context.memory, object_address, object) ||
            !ReadValue(context.memory, serial_address, serial)) {
            ++unreadable;
            continue;
        }
        if (object == 0) continue;
        // Fast class filter: skip ~98% of non-UFunction objects before decoding names.
        std::uintptr_t class_field{};
        std::uintptr_t class_object{};
        if (AddAddress(object, class_offset, class_field) &&
            ReadValue(context.memory, class_field, class_object) && class_object != 0) {
            auto [it, inserted] = function_class_cache.try_emplace(class_object, false);
            if (inserted) {
                std::uintptr_t cls_name_field{};
                std::uint32_t cls_name_id{};
                if (AddAddress(class_object, name_offset, cls_name_field) &&
                    ReadValue(context.memory, cls_name_field, cls_name_id)) {
                    it->second = EqualsInsensitive(names.Resolve(cls_name_id), "Function");
                }
            }
            if (!it->second) continue;
        } else {
            // Still verify readability if object header itself is unreadable.
            std::uintptr_t name_field{};
            std::uint32_t probe{};
            if (!AddAddress(object, name_offset, name_field) ||
                !ReadValue(context.memory, name_field, probe)) {
                ++unreadable;
            }
            continue;
        }
        ObjectDescription description;
        if (!DescribeObject(context, names, object, description)) {
            ++unreadable;
            continue;
        }
        if (!EqualsInsensitive(description.class_name, "Function") ||
            !Matches(description, request.filter)) {
            continue;
        }

        std::uintptr_t field{};
        std::uint8_t num_parms{};
        std::uint16_t parms_size{};
        std::uint16_t return_offset{};
        const bool metadata_readable =
            AddAddress(object, num_parms_offset, field) && ReadValue(context.memory, field, num_parms) &&
            AddAddress(object, parms_size_offset, field) && ReadValue(context.memory, field, parms_size) &&
            AddAddress(object, return_value_offset, field) && ReadValue(context.memory, field, return_offset);
        if (matched != 0) entries.push_back(',');
        entries += "{\"index\":" + std::to_string(index) +
            ",\"serial\":" + std::to_string(serial) +
            ",\"address\":" + Quote(HexAddress(object)) +
            ",\"name\":" + Quote(description.name) +
            ",\"class\":" + Quote(description.class_name) +
            ",\"owner\":" + Quote(description.outer_name) +
            ",\"metadataReadable\":" + (metadata_readable ? "true" : "false");
        if (metadata_readable) {
            entries += ",\"numParms\":" + std::to_string(num_parms) +
                ",\"parmsSize\":" + std::to_string(parms_size) +
                ",\"returnValueOffset\":" + std::to_string(return_offset);
        }
        entries += '}';
        ++matched;
        if (matched == request.limit) {
            next = index + 1U;
            break;
        }
    }
    const bool complete = next >= registry.count;
    return Ok(std::string{"\"profileMode\":\"exact\""} +
              ",\"kind\":\"functions\",\"filter\":" + Quote(request.filter) +
              ",\"objectCount\":" + std::to_string(registry.count) +
              ",\"cursor\":" + std::to_string(request.cursor) +
              ",\"nextCursor\":" + (complete ? std::string("null") : std::to_string(next)) +
              ",\"complete\":" + (complete ? "true" : "false") +
              ",\"scanned\":" + std::to_string(next - request.cursor) +
              ",\"unreadable\":" + std::to_string(unreadable) +
              ",\"functions\":[" + entries + "]");
}

std::string ObjectsJson(
    const Ue5ReflectionQueryContext& context,
    const ParsedRequest& request) {
    if (!context.resolution.FeatureAvailable("ue5.functions")) {
        return Error("ue5 object enumeration is unavailable for the selected profile");
    }
    if (!HasLayout(context.profile, {
            "object.class", "object.nameOffset", "object.outer"})) {
        return Error("ue5 object layout is unavailable for the selected profile");
    }
    const NameResolver names(context.profile, context.resolution, context.memory);
    if (!names.Available()) return Error("ue5.FNamePool layout is unavailable for the selected profile");
    ObjectRegistry registry;
    if (!LoadObjectRegistry(context, registry)) {
        return Error("ue5.GObjects registry is unavailable for the selected profile");
    }
    if (request.cursor > registry.count) return Error("object cursor is beyond the current object registry");
    const std::uint32_t maximum_scan = static_cast<std::uint32_t>((std::min)(
        context.options.maximum_objects_per_request,
        static_cast<std::size_t>((std::numeric_limits<std::uint32_t>::max)())));
    const std::uint32_t end = (std::min)(registry.count, request.cursor + (std::min)(
        maximum_scan, registry.count - request.cursor));
    std::string entries;
    std::size_t matched{};
    std::size_t unreadable{};
    std::uint32_t next = end;
    for (std::uint32_t index = request.cursor; index < end; ++index) {
        std::uintptr_t object{};
        std::uint32_t serial{};
        if (!ReadObjectSlot(context, registry, index, object, serial)) {
            ++unreadable;
            continue;
        }
        if (object == 0) continue;
        ObjectDescription description;
        if (!DescribeObject(context, names, object, description)) {
            ++unreadable;
            continue;
        }
        if (!Matches(description, request.filter)) continue;
        if (matched != 0) entries.push_back(',');
        entries += "{\"index\":" + std::to_string(index) +
            ",\"serial\":" + std::to_string(serial) +
            ",\"address\":" + Quote(HexAddress(object)) +
            ",\"name\":" + Quote(description.name) +
            ",\"class\":" + Quote(description.class_name) +
            ",\"outer\":" + Quote(description.outer_name) + "}";
        ++matched;
        if (matched == request.limit) {
            next = index + 1U;
            break;
        }
    }
    const bool complete = next >= registry.count;
    return Ok(std::string{"\"profileMode\":\"exact\""} +
              ",\"kind\":\"objects\",\"filter\":" + Quote(request.filter) +
              ",\"objectCount\":" + std::to_string(registry.count) +
              ",\"cursor\":" + std::to_string(request.cursor) +
              ",\"nextCursor\":" + (complete ? std::string("null") : std::to_string(next)) +
              ",\"complete\":" + (complete ? "true" : "false") +
              ",\"scanned\":" + std::to_string(next - request.cursor) +
              ",\"unreadable\":" + std::to_string(unreadable) +
              ",\"objects\":[" + entries + "]");
}

}  // namespace

std::string ExecuteUe5ReflectionQuery(
    const Ue5ReflectionQueryContext& context,
    const std::string_view request) noexcept {
    try {
        const auto [kind, arguments] = Shift(request);
        if (kind == "fname") return NameQuery(context, arguments);
        if (kind == "ftext") return FTextQuery(context, arguments);
        if (kind == "fnprops") return FunctionPropsQuery(context, arguments);
        std::string error;
        const auto parsed = ParseRequest(request, context.options, error);
        if (!parsed) return Error(error);
        switch (parsed->kind) {
        case ParsedRequest::Kind::Actors: return ActorsJson(context, *parsed);
        case ParsedRequest::Kind::Functions: return FunctionsJson(context, *parsed);
        case ParsedRequest::Kind::Objects: return ObjectsJson(context, *parsed);
        }
        return Error("unknown UE reflection query kind");
    } catch (...) {
        return Error("UE reflection query failed");
    }
}

}  // namespace anomaly
