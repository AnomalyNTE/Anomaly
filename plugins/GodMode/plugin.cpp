// GodMode - standalone Anomaly plugin for NTE (HTGame.exe).
//
// Implements invincibility only, with no UI and no toggle:
//   * flips the game's own damage gates on the local HTPlayerAttributeSet
//     (LimitCanbeDamage, LimitReduceHP, LimitHitBack, LimitBeLinked,
//     LimitSuppress, LimitFloating_HitDown, LimitFloating_Floating,
//     LimitTraction, LimitHitPause) to 1 and IgnoreLimitCanbeDamage to 0;
//   * clears the local AHTAbilityCharacter's fall-damage floats
//     (bHaveFallDamage -> 0, CalcFallDamageThresholdSeconds -> 9999);
//   * keeps the attribute component's HPCurrent at MaxHP and MaxHPTemp pinned.
//
// It starts working as soon as the host starts the plugin and restores every
// field it changed via anomaly.game-lifecycle stop cleanup on the UE game
// thread when stopped or reloaded.
//
// Engine/UE base offsets and RIP-relative global references come from
// profile/compatibility.profile.json. All gameplay fields (damage gates,
// fall-damage floats, and health fields) are resolved via UE reflection by
// property name, validated by element size, field class, and (for byte
// switches) single-property ownership, and cached per owning UClass.
//
// Diagnostics are emitted at warning level because the host drops plugin info
// records from its log.
#include <anomaly/sdk/cpp.hpp>
#include <anomaly/sdk/profile.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace {

using A = std::uintptr_t;
using Clock = std::chrono::steady_clock;

constexpr std::uint32_t kMaxPlausibleHP = 100000000u;
constexpr std::size_t kMaxSavedFields = 2048;
constexpr auto kObjectScanThrottle = std::chrono::milliseconds(750);

struct GateSpec {
    const char* name;
    std::uint8_t target;
};

constexpr std::array<GateSpec, 10> kGateSpecs{{
    {"LimitCanbeDamage", 1},
    {"LimitReduceHP", 1},
    {"LimitHitBack", 1},
    {"LimitBeLinked", 1},
    {"LimitSuppress", 1},
    {"LimitFloating_HitDown", 1},
    {"LimitFloating_Floating", 1},
    {"LimitTraction", 1},
    {"LimitHitPause", 1},
    {"IgnoreLimitCanbeDamage", 0},
}};

// Engine and UE reflection layout loaded from profile/compatibility.profile.json.
struct EngineLayout {
    std::uint32_t object_internal_index{};
    std::uint32_t object_class{};
    std::uint32_t object_name{};
    std::uint32_t object_outer{};
    std::uint32_t object_array_objects{};
    std::uint32_t object_array_count{};
    std::uint32_t object_array_num_chunks{};
    std::uint32_t objects_per_chunk{};
    std::uint32_t object_item_size{};
    std::uint32_t object_item_object{};
    std::uint32_t world_game_instance{};
    std::uint32_t game_instance_local_players{};
    std::uint32_t tarray_data{};
    std::uint32_t tarray_num{};
    std::uint32_t local_player_controller{};
    std::uint32_t controller_pawn{};
    std::uint32_t controller_acknowledged_pawn{};
    std::uint32_t struct_super{};
    std::uint32_t struct_properties{};
    std::uint32_t field_class{};
    std::uint32_t field_class_name{};
    std::uint32_t field_next{};
    std::uint32_t field_name{};
    std::uint32_t property_element_size{};
    std::uint32_t property_offset{};
};

// A field written by this plugin, with the value it had before the first write.
// The full identity (object, outer, class pointer, class name, FName, offset,
// size) is kept so a later occupant of the same address can never be mistaken
// for it, even when the new occupant has the same class and outer.
struct SavedField {
    A object{};
    A outer{};
    A object_class{};
    std::string class_name;
    std::uint64_t object_name{};
    std::int32_t offset{};
    std::uint8_t size{};  // 1 or 4 bytes
    std::uint8_t original[4]{};
};

struct Context {
    const AnomalyHostApiV1* host{};
    const AnomalyCoreServiceV1* core{};
    const AnomalyGameLifecycleServiceV1* lifecycle{};
    const AnomalyUe5NamesServiceV1* names{};
    const AnomalyUe5AhudServiceV1* ahud{};
    AnomalyGenerationHandleV1 cleanup_handle{};
    AnomalyGenerationHandleV1 ahud_handle{};

    anomaly::sdk::ProfileSnapshot profile;
    EngineLayout layout{};
    A world_global{};   // address of the GWorld variable itself
    A world_pointer{};  // value stored in GWorld (re-read every frame)
    A objects_global{}; // address of the TUObjectArray global itself

    std::atomic<bool> running{false};
    std::mutex mutex;   // guards caches, journal and diagnostics
    std::vector<SavedField> saved;

    A cached_component{};
    A cached_component_class{};
    A cached_player_attr_set{};
    A cached_player_attr_set_class{};
    A cached_pawn{};
    bool cached_pawn_validated{};
    Clock::time_point next_object_scan{};

    // Per-UClass reflected offset caches; re-resolved whenever the owning class changes.
    A gate_offsets_class{};
    std::array<std::int32_t, kGateSpecs.size()> gate_offsets{};

    A offsets_component_class{};
    std::int32_t hp_offset{};
    std::int32_t max_hp_offset{};
    std::int32_t max_hp_temp_offset{};

    A fall_layout_class{};
    std::int32_t fall_damage_offset{};
    std::int32_t fall_threshold_offset{};

    bool god_gates_reported{};
    bool bitfield_multi_owner_reported{};
    bool pawn_probe_reported{};
    bool fall_flags_reported{};
    bool component_missing_reported{};
    bool journal_full_reported{};
};

AnomalyStatusV1 Fail(const char* message, unsigned code = ANOMALY_STATUS_V1_UNAVAILABLE) noexcept {
    return {code, 0, anomaly::sdk::StringView(message)};
}

void Log(Context& c, std::uint32_t level, std::string_view text) noexcept {
    if (c.core && c.core->log) {
        c.core->log(c.core->user, level, anomaly::sdk::StringView(text));
    }
}

// Warning level: host keeps these, info records from plugins are dropped.
void Diag(Context& c, const char* format, ...) noexcept {
    char buffer[4096];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    Log(c, ANOMALY_CORE_LOG_LEVEL_V1_WARNING, buffer);
}

template <class T>
bool Read(Context& c, A address, T& value) noexcept {
    return address && anomaly::sdk::Succeeded(c.core->read_memory(
        c.core->user, address,
        {reinterpret_cast<std::uint8_t*>(&value), sizeof(value)}));
}

template <class T>
bool Write(Context& c, A address, const T& value) noexcept {
    return address && anomaly::sdk::Succeeded(c.core->write_memory(
        c.core->user, address,
        {reinterpret_cast<const std::uint8_t*>(&value), sizeof(value)}));
}

bool Plausible(A address) noexcept {
    return address > 0x10000 && address < 0x00007FFFFFFFFFFFULL;
}

A Pointer(Context& c, A address) noexcept {
    A value{};
    return Read(c, address, value) ? value : 0;
}

// Distinguishes "the read failed" from "the field is legitimately null", which
// Pointer() by itself cannot. List walks must fail closed on the former.
bool ReadPointer(Context& c, A address, A& out) noexcept {
    out = 0;
    if (!Plausible(address)) return false;
    return Read(c, address, out);
}

bool LoadEngineLayout(const anomaly::sdk::ProfileSnapshot& profile, EngineLayout& out,
                      std::string& error) {
    try {
        EngineLayout parsed{};
        parsed.object_internal_index = profile.Value("objectInternalIndex", 4096u, 4u);
        parsed.object_class = profile.Value("objectClass", 4096u, 8u);
        parsed.object_name = profile.Value("objectName", 4096u, 4u);
        parsed.object_outer = profile.Value("objectOuter", 4096u, 8u);
        parsed.object_array_objects = profile.Value("objectArrayObjects", 4096u, 8u);
        parsed.object_array_count = profile.Value("objectArrayCount", 4096u, 4u);
        parsed.object_array_num_chunks = profile.Value("objectArrayNumChunks", 4096u, 4u);
        parsed.objects_per_chunk = profile.Value("objectsPerChunk", 0x100000u, 1u);
        parsed.object_item_size = profile.Value("objectItemSize", 4096u, 8u);
        parsed.object_item_object = profile.Value("objectItemObject", 4096u, 8u);
        parsed.world_game_instance = profile.Value("worldGameInstance", 16384u, 8u);
        parsed.game_instance_local_players = profile.Value("gameInstanceLocalPlayers", 16384u, 8u);
        parsed.tarray_data = profile.Value("tarrayData", 64u, 8u);
        parsed.tarray_num = profile.Value("tarrayNum", 64u, 4u);
        parsed.local_player_controller = profile.Value("localPlayerController", 16384u, 8u);
        parsed.controller_pawn = profile.Value("controllerPawn", 16384u, 8u);
        parsed.controller_acknowledged_pawn =
            profile.Value("controllerAcknowledgedPawn", 16384u, 8u);
        parsed.struct_super = profile.Value("structSuper", 4096u, 8u);
        parsed.struct_properties = profile.Value("structProperties", 4096u, 8u);
        parsed.field_class = profile.Value("fieldClass", 4096u, 8u);
        parsed.field_class_name = profile.Value("fieldClassName", 4096u, 4u);
        parsed.field_next = profile.Value("fieldNext", 4096u, 8u);
        parsed.field_name = profile.Value("fieldName", 4096u, 4u);
        parsed.property_element_size = profile.Value("propertyElementSize", 4096u, 4u);
        parsed.property_offset = profile.Value("propertyOffset", 4096u, 4u);

        if (parsed.objects_per_chunk == 0u || parsed.object_item_size < sizeof(A) ||
            parsed.object_item_object > parsed.object_item_size - sizeof(A)) {
            error = "invalid object array geometry in profile layout";
            return false;
        }
        out = parsed;
        return true;
    } catch (const std::exception& ex) {
        error = ex.what();
        return false;
    }
}

bool ResolveRipGlobal(Context& c, std::string_view symbol_name, A& out_global) {
    const A address = c.profile.Address(symbol_name);
    const auto* candidate = c.profile.Selected(symbol_name);
    if (!address || !candidate) return false;
    const auto disp_it = candidate->values.find("displacementOffset");
    const auto size_it = candidate->values.find("instructionSize");
    if (disp_it == candidate->values.end() || size_it == candidate->values.end()) return false;
    const std::uint32_t disp_offset = disp_it->second;
    const std::uint32_t insn_size = size_it->second;
    if (insn_size < sizeof(std::int32_t) || disp_offset > insn_size - sizeof(std::int32_t) ||
        insn_size > 16u) {
        return false;
    }
    std::int32_t disp{};
    if (!Read(c, address + disp_offset, disp)) return false;
    out_global = static_cast<A>(static_cast<std::int64_t>(address) +
                                static_cast<std::int64_t>(insn_size) +
                                static_cast<std::int64_t>(disp));
    return Plausible(out_global);
}

// ---- Names -----------------------------------------------------------------
std::string NameText(Context& c, A object) {
    if (!Plausible(object)) return {};
    std::uint32_t index{};
    if (!Read(c, object + c.layout.object_name, index) || index == 0) return {};
    std::array<char, 256> buffer{};
    std::size_t size = buffer.size();
    if (!anomaly::sdk::Succeeded(c.names->resolve_utf8(
            c.names->user, index, buffer.data(), &size)) ||
        size < 2 || size > buffer.size()) {
        return {};
    }
    return std::string(buffer.data(), size - 1);
}

A ObjectClass(Context& c, A object) {
    return Plausible(object) ? Pointer(c, object + c.layout.object_class) : 0;
}

A ObjectOuter(Context& c, A object) {
    return Plausible(object) ? Pointer(c, object + c.layout.object_outer) : 0;
}

// ---- GObjects --------------------------------------------------------------
struct ObjectArray {
    A base{};
    std::uint32_t count{};
    std::uint32_t chunk_count{};
    A chunk_base{};
};

bool LoadObjectArray(Context& c, ObjectArray& out) {
    if (!c.objects_global || c.layout.objects_per_chunk == 0u) return false;
    out.base = c.objects_global;
    out.chunk_base = Pointer(c, out.base + c.layout.object_array_objects);
    if (!Read(c, out.base + c.layout.object_array_count, out.count)) return false;
    std::uint32_t num_chunks{};
    if (!Read(c, out.base + c.layout.object_array_num_chunks, num_chunks)) return false;
    if (!Plausible(out.chunk_base) || out.count < 1000u || out.count > 0x4000000u) return false;
    if (num_chunks == 0u) return false;
    const std::uint64_t capacity =
        static_cast<std::uint64_t>(num_chunks) * c.layout.objects_per_chunk;
    if (out.count > capacity) return false;
    out.chunk_count = num_chunks;
    return true;
}

A ObjectAt(Context& c, const ObjectArray& array, std::uint32_t index) {
    if (index >= array.count || c.layout.objects_per_chunk == 0u) return 0;
    const std::uint32_t chunk_index = index / c.layout.objects_per_chunk;
    if (array.chunk_count == 0u || chunk_index >= array.chunk_count) return 0;
    const A chunk = Pointer(c, array.chunk_base + static_cast<A>(chunk_index) * sizeof(A));
    if (!Plausible(chunk)) return 0;
    const A item = chunk + static_cast<A>(index % c.layout.objects_per_chunk) *
                               c.layout.object_item_size;
    return Pointer(c, item + c.layout.object_item_object);
}

// O(1) liveness check: a live UObject stores its index into GUObjectArray at
// UObjectBase::InternalIndex. A freed slot usually keeps ClassPrivate and
// OuterPrivate intact, so those two fields alone cannot prove liveness; the
// index must still resolve back to the same address.
bool IsLiveObject(Context& c, A object) {
    if (!Plausible(object)) return false;
    std::int32_t index{};
    if (!Read(c, object + c.layout.object_internal_index, index) || index < 0) return false;
    ObjectArray array{};
    if (!LoadObjectArray(c, array)) return false;
    if (static_cast<std::uint32_t>(index) >= array.count) return false;
    return ObjectAt(c, array, static_cast<std::uint32_t>(index)) == object;
}

// ---- Local player ----------------------------------------------------------
void ResetPawnCaches(Context& c, A pawn);

A LocalPawn(Context& c) {
    // Any failure below means "no local pawn right now". Clear every per-pawn
    // cache on that path: if the allocator later hands the same address to a new
    // pawn, a surviving cached object pointer would be a use-after-free.
    auto no_pawn = [&c]() -> A {
        if (!Plausible(c.world_pointer)) c.world_pointer = 0;
        ResetPawnCaches(c, 0);
        return 0;
    };
    // Re-read GWorld every call, and drop the cached pointer when the world is
    // gone: a UWorld* kept across a map teardown points at freed memory.
    if (c.world_global) {
        const A fresh = Pointer(c, c.world_global);
        if (!Plausible(fresh)) {
            c.world_pointer = 0;
            return no_pawn();
        }
        c.world_pointer = fresh;
    }
    if (!Plausible(c.world_pointer)) return no_pawn();
    const A instance = Pointer(c, c.world_pointer + c.layout.world_game_instance);
    if (!Plausible(instance)) return no_pawn();
    const A players_array = instance + c.layout.game_instance_local_players;
    std::int32_t player_count{};
    if (!Read(c, players_array + c.layout.tarray_num, player_count) || player_count <= 0) {
        return no_pawn();
    }
    const A players = Pointer(c, players_array + c.layout.tarray_data);
    if (!Plausible(players)) return no_pawn();
    const A local = Pointer(c, players);
    if (!Plausible(local)) return no_pawn();
    const A controller = Pointer(c, local + c.layout.local_player_controller);
    if (!Plausible(controller)) {
        if (!c.pawn_probe_reported) {
            c.pawn_probe_reported = true;
            Diag(c, "pawn probe: world=0x%llX instance=0x%llX players=0x%llX local=0x%llX pc=0x0",
                 static_cast<unsigned long long>(c.world_pointer),
                 static_cast<unsigned long long>(instance),
                 static_cast<unsigned long long>(players),
                 static_cast<unsigned long long>(local));
        }
        return no_pawn();
    }
    const A acknowledged = Pointer(c, controller + c.layout.controller_acknowledged_pawn);
    const A replicated = Pointer(c, controller + c.layout.controller_pawn);
    if (!c.pawn_probe_reported) {
        c.pawn_probe_reported = true;
        Diag(c, "pawn probe: pc=0x%llX ack=0x%llX pawn=0x%llX",
             static_cast<unsigned long long>(controller),
             static_cast<unsigned long long>(acknowledged),
             static_cast<unsigned long long>(replicated));
    }
    if (Plausible(acknowledged) && IsLiveObject(c, acknowledged)) return acknowledged;
    if (Plausible(replicated) && IsLiveObject(c, replicated)) return replicated;
    return no_pawn();
}

// ---- Per-pawn object caches ------------------------------------------------
// Every cache below belongs to one pawn. When the pawn changes, all of them are
// dropped together: sharing a single cached_pawn while keeping another pawn's
// object pointer is a use-after-free waiting to happen.
void ResetPawnCaches(Context& c, A pawn) {
    if (pawn != 0 && c.cached_pawn == pawn && c.cached_pawn_validated) return;
    c.cached_pawn = pawn;
    c.cached_pawn_validated = (pawn != 0);
    c.cached_component = 0;
    c.cached_component_class = 0;
    c.cached_player_attr_set = 0;
    c.cached_player_attr_set_class = 0;
    c.next_object_scan = {};
    c.gate_offsets_class = 0;
    c.gate_offsets.fill(0);
    c.hp_offset = 0;
    c.max_hp_offset = 0;
    c.max_hp_temp_offset = 0;
    c.offsets_component_class = 0;
    c.component_missing_reported = false;
}

// Validates cached per-pawn component and attribute-set pointers, and if either
// is missing performs at most one throttled pass over GUObjectArray to find
// both together.
void ResolvePawnObjects(Context& c, A pawn) {
    if (!Plausible(pawn)) {
        ResetPawnCaches(c, 0);
        return;
    }
    ResetPawnCaches(c, pawn);

    if (c.cached_component) {
        bool valid = false;
        if (IsLiveObject(c, c.cached_component)) {
            const A outer = ObjectOuter(c, c.cached_component);
            const A cls = ObjectClass(c, c.cached_component);
            const std::string name = Plausible(cls) ? NameText(c, cls) : std::string();
            valid = outer == pawn && cls == c.cached_component_class &&
                    (name == "HTAttributeComponent" || name == "HTAbilitySystemComponent");
        }
        if (!valid) {
            c.cached_component = 0;
            c.cached_component_class = 0;
            c.next_object_scan = {};
        }
    }

    if (c.cached_player_attr_set) {
        bool valid = false;
        if (IsLiveObject(c, c.cached_player_attr_set)) {
            const A outer = ObjectOuter(c, c.cached_player_attr_set);
            const A cls = ObjectClass(c, c.cached_player_attr_set);
            valid = outer == pawn && cls == c.cached_player_attr_set_class && Plausible(cls) &&
                    NameText(c, cls) == "HTPlayerAttributeSet";
        }
        if (!valid) {
            c.cached_player_attr_set = 0;
            c.cached_player_attr_set_class = 0;
            c.next_object_scan = {};
        }
    }

    if (c.cached_component && c.cached_player_attr_set) return;

    const auto now = Clock::now();
    if (c.next_object_scan != Clock::time_point{} && now < c.next_object_scan) return;

    ObjectArray array{};
    if (!LoadObjectArray(c, array)) {
        c.next_object_scan = now + kObjectScanThrottle;
        return;
    }

    for (std::uint32_t i = 0; i < array.count; ++i) {
        const A object = ObjectAt(c, array, i);
        if (!Plausible(object) || ObjectOuter(c, object) != pawn) continue;
        const A cls = ObjectClass(c, object);
        if (!Plausible(cls)) continue;
        const std::string cls_name = NameText(c, cls);
        if (!c.cached_component &&
            (cls_name == "HTAttributeComponent" || cls_name == "HTAbilitySystemComponent")) {
            c.cached_component = object;
            c.cached_component_class = cls;
        } else if (!c.cached_player_attr_set && cls_name == "HTPlayerAttributeSet") {
            c.cached_player_attr_set = object;
            c.cached_player_attr_set_class = cls;
        }
        if (c.cached_component && c.cached_player_attr_set) break;
    }

    if (!c.cached_component || !c.cached_player_attr_set) {
        c.next_object_scan = now + kObjectScanThrottle;
    } else {
        c.next_object_scan = {};
    }
}

bool ClassInherits(Context& c, A cls, const char* base_name) {
    for (int guard = 0; Plausible(cls) && guard < 16; ++guard) {
        if (NameText(c, cls) == base_name) return true;
        cls = Pointer(c, cls + c.layout.struct_super);
    }
    return false;
}

// ---- Reflection helpers ----------------------------------------------------
// Reflected property lookup: resolves a property name to its offset on an
// object by walking the class chain, so no gameplay offset is hardcoded.
bool FindProperty(Context& c, A object, const char* wanted, std::int32_t& offset,
                  std::int32_t& element, A* out_prop = nullptr) {
    if (!Plausible(object)) return false;
    A cls = ObjectClass(c, object);
    for (int class_guard = 0; Plausible(cls) && class_guard < 12; ++class_guard) {
        A prop = Pointer(c, cls + c.layout.struct_properties);
        for (int prop_guard = 0; Plausible(prop) && prop_guard < 500; ++prop_guard) {
            std::uint32_t index{};
            if (Read(c, prop + c.layout.field_name, index) && index != 0) {
                std::array<char, 128> buffer{};
                std::size_t size = buffer.size();
                if (anomaly::sdk::Succeeded(c.names->resolve_utf8(
                        c.names->user, index, buffer.data(), &size)) &&
                    size >= 2 && size <= buffer.size() &&
                    std::string_view(buffer.data(), size - 1) == wanted) {
                    // Fail the lookup if either field cannot be read; returning
                    // true with a stale element/offset is how a type mismatch
                    // slips through into a write.
                    if (!Read(c, prop + c.layout.property_element_size, element)) return false;
                    if (!Read(c, prop + c.layout.property_offset, offset)) return false;
                    if (out_prop) *out_prop = prop;
                    return true;
                }
            }
            prop = Pointer(c, prop + c.layout.field_next);
        }
        cls = Pointer(c, cls + c.layout.struct_super);
    }
    return false;
}

// Name of the FFieldClass that owns an FProperty (e.g. "ByteProperty",
// "BoolProperty", "FloatProperty"), read from profile-validated offsets.
// Returns empty when unresolved; callers must treat empty as "unknown".
std::string FieldClassName(Context& c, A prop) {
    if (!Plausible(prop)) return {};
    const A field_class = Pointer(c, prop + c.layout.field_class);
    if (!Plausible(field_class)) return {};
    std::uint32_t index{};
    if (!Read(c, field_class + c.layout.field_class_name, index) || index == 0) return {};
    std::array<char, 128> buffer{};
    std::size_t size = buffer.size();
    if (!anomaly::sdk::Succeeded(c.names->resolve_utf8(
            c.names->user, index, buffer.data(), &size)) ||
        size < 2 || size > buffer.size()) {
        return {};
    }
    std::string name(buffer.data(), size - 1);
    if (name.size() >= 8 && name.compare(name.size() - 8, 8, "Property") == 0) {
        return name;
    }
    return {};
}

// Number of reflected properties of |object|'s class chain that map to the same
// byte offset. A packed UE bitfield stores several bools at one ByteOffset.
// Returns -1 when the walk could not be trusted (class chain unreadable, corrupt
// non-null pointer, or the property table overflowed), so callers fail closed.
int PropertiesAtOffset(Context& c, A object, std::int32_t offset) {
    int count = 0;
    A cls = ObjectClass(c, object);
    if (!Plausible(cls)) return -1;
    for (int class_guard = 0;; ++class_guard) {
        if (cls == 0) break;               // normal end of the class chain
        if (!Plausible(cls)) return -1;    // corrupt non-null pointer
        if (class_guard >= 12) return -1;  // too deep or cyclic
        A child{};
        if (!ReadPointer(c, cls + c.layout.struct_properties, child)) return -1;
        A prop = child;
        for (int guard = 0;; ++guard) {
            if (prop == 0) break;           // normal end of the property list
            if (!Plausible(prop)) return -1;
            if (guard >= 500) return -1;    // longer than we are willing to scan
            std::int32_t prop_offset{};
            if (!Read(c, prop + c.layout.property_offset, prop_offset)) return -1;
            if (prop_offset == offset) ++count;
            A next{};
            if (!ReadPointer(c, prop + c.layout.field_next, next)) return -1;
            if (!next) break;
            prop = next;
        }
        A super{};
        if (!ReadPointer(c, cls + c.layout.struct_super, super)) return -1;
        if (!super) break;
        cls = super;
    }
    return count;
}

// ---- Changed-field journal -------------------------------------------------
// Drops journal entries whose object is no longer present in GObjects.
bool PruneDeadSaved(Context& c) {
    if (c.saved.empty()) return false;
    std::unordered_set<A> wanted;
    wanted.reserve(c.saved.size());
    for (const SavedField& f : c.saved) {
        if (Plausible(f.object)) wanted.insert(f.object);
    }
    if (wanted.empty()) return false;
    ObjectArray array{};
    if (!LoadObjectArray(c, array)) return false;
    std::unordered_set<A> live;
    live.reserve(wanted.size());
    for (std::uint32_t i = 0; i < array.count && live.size() < wanted.size(); ++i) {
        const A object = ObjectAt(c, array, i);
        if (object && wanted.count(object)) live.insert(object);
    }
    const std::size_t before = c.saved.size();
    c.saved.erase(std::remove_if(c.saved.begin(), c.saved.end(),
                                 [&](const SavedField& f) { return live.count(f.object) == 0; }),
                  c.saved.end());
    if (c.saved.size() < before) {
        c.journal_full_reported = false;
        return true;
    }
    return false;
}

// Writes one field and records its original value the first time the field is
// touched, so StopCleanup can restore it. Identity is (object, outer, class
// pointer, class name, FName, offset, size): an address reused by another
// object has a different class or FName and its stale entry is replaced instead
// of reused. If the journal remains full even after pruning dead objects, fail
// closed and refuse new writes rather than evicting live originals.
bool WriteTracked(Context& c, A object, std::int32_t offset, std::uint8_t size,
                  const std::uint8_t* value) {
    if (!Plausible(object) || offset <= 0 || (size != 1 && size != 4) || !value) return false;
    const A object_class = ObjectClass(c, object);
    if (!Plausible(object_class)) return false;
    const std::string class_name = NameText(c, object_class);
    if (class_name.empty()) return false;
    const A outer = ObjectOuter(c, object);
    std::uint64_t object_name{};
    if (!Read(c, object + c.layout.object_name, object_name)) return false;

    bool already_saved = false;
    for (std::size_t i = 0; i < c.saved.size(); ++i) {
        if (c.saved[i].object != object || c.saved[i].offset != offset) continue;
        if (c.saved[i].object_class == object_class && c.saved[i].size == size &&
            c.saved[i].outer == outer && c.saved[i].class_name == class_name &&
            c.saved[i].object_name == object_name) {
            already_saved = true;
        } else {
            // Same address, different occupant/layout: the old original is stale.
            c.saved.erase(c.saved.begin() + static_cast<std::ptrdiff_t>(i));
        }
        break;
    }

    if (!already_saved) {
        if (c.saved.size() >= kMaxSavedFields) {
            PruneDeadSaved(c);
            if (c.saved.size() >= kMaxSavedFields) {
                if (!c.journal_full_reported) {
                    c.journal_full_reported = true;
                    Diag(c, "god: saved field journal full (%u), refusing new writes",
                         static_cast<unsigned>(c.saved.size()));
                }
                return false;
            }
        }
        SavedField f{};
        f.object = object;
        f.outer = outer;
        f.object_class = object_class;
        f.class_name = class_name;
        f.object_name = object_name;
        f.offset = offset;
        f.size = size;
        if (size == 1) {
            std::uint8_t v{};
            if (!Read(c, object + offset, v)) return false;
            f.original[0] = v;
        } else {
            float v{};
            if (!Read(c, object + offset, v)) return false;
            std::memcpy(f.original, &v, sizeof(v));
        }
        c.saved.push_back(std::move(f));
    }

    bool ok = false;
    if (size == 1) {
        ok = Write(c, object + offset, *value);
    } else {
        float v{};
        std::memcpy(&v, value, sizeof(v));
        ok = Write(c, object + offset, v);
    }
    if (!ok && !already_saved && !c.saved.empty()) {
        // The write failed, so the recorded original is not needed.
        c.saved.pop_back();
    }
    return ok;
}

// Validates and resolves one byte-sized damage-gate switch by property name.
// Returns the validated offset (> 0), or -1 if missing or unsafe to write.
std::int32_t ResolveGateOffset(Context& c, A object, const char* name) {
    std::int32_t offset{};
    std::int32_t element{};
    A prop{};
    if (!FindProperty(c, object, name, offset, element, &prop) || element != 1 || offset <= 0) {
        return -1;
    }
    // Refuse packed bitfields: the byte must be claimed by exactly one property.
    // Anything else (several owners, or an untrustworthy walk) fails closed.
    const int owners = PropertiesAtOffset(c, object, offset);
    if (owners != 1) {
        if (!c.bitfield_multi_owner_reported) {
            c.bitfield_multi_owner_reported = true;
            Diag(c, "gate '%s' at +0x%X skipped: property owners=%d (packed bitfield or unreadable table)",
                 name, static_cast<unsigned>(offset), owners);
        }
        return -1;
    }
    // Allowlist: only a plain byte property may be overwritten. A BoolProperty
    // can be a single-bit bitfield sharing the byte with unreflected flags, and
    // an unresolvable class name cannot be trusted either.
    const std::string field_class = FieldClassName(c, prop);
    if (field_class != "ByteProperty") {
        if (!c.bitfield_multi_owner_reported) {
            c.bitfield_multi_owner_reported = true;
            Diag(c, "gate '%s' at +0x%X skipped: field class '%s' is not ByteProperty",
                 name, static_cast<unsigned>(offset),
                 field_class.empty() ? "<unresolved>" : field_class.c_str());
        }
        return -1;
    }
    return offset;
}

void ApplyDamageGates(Context& c, A set) {
    if (!Plausible(set)) return;
    const A set_class = ObjectClass(c, set);
    if (!Plausible(set_class)) return;
    if (c.gate_offsets_class != set_class) {
        c.gate_offsets_class = set_class;
        for (std::size_t i = 0; i < kGateSpecs.size(); ++i) {
            c.gate_offsets[i] = ResolveGateOffset(c, set, kGateSpecs[i].name);
        }
    }

    std::array<bool, kGateSpecs.size()> changed{};
    bool any_limit_changed = false;
    for (std::size_t i = 0; i < kGateSpecs.size(); ++i) {
        const std::int32_t offset = c.gate_offsets[i];
        if (offset <= 0) continue;
        std::uint8_t existing{};
        if (!Read(c, set + offset, existing) || existing > 1 || existing == kGateSpecs[i].target) {
            continue;
        }
        const std::uint8_t target = kGateSpecs[i].target;
        if (WriteTracked(c, set, offset, 1, &target)) {
            changed[i] = true;
            if (i < 9) any_limit_changed = true;
        }
    }

    if (!c.god_gates_reported && any_limit_changed) {
        c.god_gates_reported = true;
        Diag(c, "god gates: CanbeDamage=%d ReduceHP=%d HitBack=%d BeLinked=%d "
                "Suppress=%d HitDown=%d Float=%d Traction=%d HitPause=%d",
             static_cast<int>(changed[0]), static_cast<int>(changed[1]),
             static_cast<int>(changed[2]), static_cast<int>(changed[3]),
             static_cast<int>(changed[4]), static_cast<int>(changed[5]),
             static_cast<int>(changed[6]), static_cast<int>(changed[7]),
             static_cast<int>(changed[8]));
    }
}

// Reflected fall-damage floats on AHTAbilityCharacter. Both offsets are
// resolved once per pawn UClass and verified as 4-byte FloatProperty fields.
void ApplyFallDamageFlags(Context& c, A pawn) {
    if (!Plausible(pawn)) return;
    const A pawn_class = ObjectClass(c, pawn);
    if (!Plausible(pawn_class)) return;
    if (!ClassInherits(c, pawn_class, "HTAbilityCharacter")) {
        if (!c.fall_flags_reported) {
            c.fall_flags_reported = true;
            const std::string class_name = NameText(c, pawn_class);
            Diag(c, "fall-damage flags skipped: pawn class='%s' is not HTAbilityCharacter",
                 class_name.c_str());
        }
        return;
    }
    if (c.fall_layout_class != pawn_class) {
        c.fall_layout_class = pawn_class;
        c.fall_damage_offset = -1;
        c.fall_threshold_offset = -1;
        auto resolve_float = [&](const char* name, std::int32_t& out_offset) {
            std::int32_t offset{};
            std::int32_t element{};
            A prop{};
            if (!FindProperty(c, pawn, name, offset, element, &prop)) return false;
            if (element != 4 || offset <= 0) return false;
            // A uint32:1 BoolProperty also reports ElementSize 4, so the field
            // class must be verified as an actual FloatProperty.
            if (FieldClassName(c, prop) != "FloatProperty") return false;
            out_offset = offset;
            return true;
        };
        const bool fall_ok = resolve_float("bHaveFallDamage", c.fall_damage_offset);
        const bool threshold_ok =
            resolve_float("CalcFallDamageThresholdSeconds", c.fall_threshold_offset);
        Diag(c, "fall layout: bHaveFallDamage=%s(0x%X) CalcFallDamageThresholdSeconds=%s(0x%X)",
             fall_ok ? "ok" : "missing",
             fall_ok ? static_cast<unsigned>(c.fall_damage_offset) : 0u,
             threshold_ok ? "ok" : "missing",
             threshold_ok ? static_cast<unsigned>(c.fall_threshold_offset) : 0u);
    }

    if (c.fall_damage_offset > 0) {
        float current_fall{};
        if (Read(c, pawn + c.fall_damage_offset, current_fall) && std::isfinite(current_fall) &&
            current_fall > 0.0f && current_fall < 1.0e5f) {
            const float zero = 0.0f;
            WriteTracked(c, pawn, c.fall_damage_offset, 4,
                         reinterpret_cast<const std::uint8_t*>(&zero));
        }
    }
    if (c.fall_threshold_offset > 0) {
        float threshold{};
        if (Read(c, pawn + c.fall_threshold_offset, threshold) && std::isfinite(threshold) &&
            threshold >= 0.0f && threshold < 1000.0f) {
            const float safe = 9999.0f;
            WriteTracked(c, pawn, c.fall_threshold_offset, 4,
                         reinterpret_cast<const std::uint8_t*>(&safe));
        }
    }
}

void ApplyGod(Context& c) {
    const A pawn = LocalPawn(c);
    if (!Plausible(pawn)) return;

    ResolvePawnObjects(c, pawn);

    // Damage gates first: they do not depend on the attribute component, so an
    // unreadable/overshielded HP value must not skip them.
    if (Plausible(c.cached_player_attr_set)) {
        ApplyDamageGates(c, c.cached_player_attr_set);
    }

    ApplyFallDamageFlags(c, pawn);

    const A component = c.cached_component;
    if (!Plausible(component)) {
        if (!c.component_missing_reported) {
            c.component_missing_reported = true;
            Diag(c, "god: pawn=0x%llX component not found (world=0x%llX)",
                 static_cast<unsigned long long>(pawn),
                 static_cast<unsigned long long>(c.world_pointer));
        }
        return;
    }
    c.component_missing_reported = false;

    // Offsets are bound to the class they were resolved from: if the component
    // resolves to a different class later, the previous offsets are discarded.
    // Every offset is commit-only-after-validation (name + element size +
    // field class), so a type mismatch can never leave a wrong offset in use.
    const A component_class = ObjectClass(c, component);
    if (c.hp_offset == 0 || c.max_hp_offset == 0 || c.offsets_component_class != component_class) {
        c.offsets_component_class = component_class;
        c.hp_offset = 0;
        c.max_hp_offset = 0;
        c.max_hp_temp_offset = 0;

        auto resolve_float = [&](A target, const char* name, std::int32_t& out_offset) {
            std::int32_t offset{};
            std::int32_t element{};
            A prop{};
            if (!FindProperty(c, target, name, offset, element, &prop)) return false;
            if (element != 4 || offset <= 0) return false;
            if (FieldClassName(c, prop) != "FloatProperty") return false;
            out_offset = offset;
            return true;
        };
        const bool hp_ok = resolve_float(component, "HPCurrent", c.hp_offset);
        const bool max_ok = resolve_float(component, "MaxHP", c.max_hp_offset);
        const bool temp_ok = resolve_float(component, "MaxHPTemp", c.max_hp_temp_offset);
        Diag(c, "god offsets: HPCurrent=%s(0x%X) MaxHP=%s(0x%X) MaxHPTemp=%s(0x%X)",
             hp_ok ? "ok" : "missing", static_cast<unsigned>(c.hp_offset),
             max_ok ? "ok" : "missing", static_cast<unsigned>(c.max_hp_offset),
             temp_ok ? "ok" : "missing", static_cast<unsigned>(c.max_hp_temp_offset));
        if (!hp_ok || !max_ok) {
            c.hp_offset = -1;  // stop retrying every tick
            c.max_hp_offset = -1;
        }
    }
    if (c.hp_offset <= 0 || c.max_hp_offset <= 0) return;

    float hp{};
    float max_hp{};
    if (!Read(c, component + c.hp_offset, hp) || !Read(c, component + c.max_hp_offset, max_hp)) {
        return;
    }
    // Positive range tests so NaN and infinities fail and bail out.
    if (!(max_hp > 0.0f && max_hp < static_cast<float>(kMaxPlausibleHP))) return;
    if (!(hp >= 0.0f && hp <= max_hp * 1.5f)) return;

    // HPCurrent is intentionally not journaled: when the plugin is disabled the
    // refill stops and the restored gates let damage apply again. Restoring a
    // stale HP value could hurt the player after healing/leveling.
    if (hp < max_hp) {
        Write(c, component + c.hp_offset, max_hp);
    }
    // MaxHPTemp participates in several damage paths; keeping it pinned at the
    // real maximum leaves no room for a hit to land in between frames.
    if (c.max_hp_temp_offset > 0) {
        float max_hp_temp{};
        if (Read(c, component + c.max_hp_temp_offset, max_hp_temp) && max_hp_temp >= 0.0f &&
            max_hp_temp < max_hp) {
            WriteTracked(c, component, c.max_hp_temp_offset, 4,
                         reinterpret_cast<const std::uint8_t*>(&max_hp));
        }
    }
}

// Restores every field this plugin changed. Each remembered address is first
// validated against the live GObjects array, then by class pointer, class name,
// outer, and FName: an object that was freed and whose address was reused can
// never be written, and objects belonging to another (still alive) pawn are
// restored too.
bool RestoreSaved(Context& c) {
    if (c.saved.empty()) return true;

    std::unordered_set<A> wanted;
    wanted.reserve(c.saved.size());
    for (const SavedField& f : c.saved) {
        if (Plausible(f.object)) wanted.insert(f.object);
    }
    if (wanted.empty()) {
        c.saved.clear();
        c.journal_full_reported = false;
        return true;
    }
    ObjectArray array{};
    if (!LoadObjectArray(c, array)) {
        Diag(c, "god: restore skipped, GObjects unavailable");
        return false;
    }
    std::unordered_set<A> live;
    live.reserve(wanted.size());
    for (std::uint32_t i = 0; i < array.count && live.size() < wanted.size(); ++i) {
        const A object = ObjectAt(c, array, i);
        if (object && wanted.count(object)) live.insert(object);
    }

    std::size_t restored = 0;
    for (const SavedField& f : c.saved) {
        if (!live.count(f.object)) continue;                 // freed or never seen
        if (!Plausible(f.object_class)) continue;
        const A cls = ObjectClass(c, f.object);
        if (cls != f.object_class) continue;                 // different class now
        if (NameText(c, cls) != f.class_name) continue;      // class name mismatch
        if (ObjectOuter(c, f.object) != f.outer) continue;   // reparented
        std::uint64_t object_name{};
        if (!Read(c, f.object + c.layout.object_name, object_name) ||
            object_name != f.object_name) {
            continue;                                        // reused by another instance
        }
        if (f.size == 1) {
            const std::uint8_t v = f.original[0];
            if (Write(c, f.object + f.offset, v)) ++restored;
        } else {
            float v{};
            std::memcpy(&v, f.original, sizeof(v));
            if (Write(c, f.object + f.offset, v)) ++restored;
        }
    }
    Diag(c, "god: restored %u/%u field(s)",
         static_cast<unsigned>(restored), static_cast<unsigned>(c.saved.size()));
    c.saved.clear();
    c.journal_full_reported = false;
    return true;
}

AnomalyStatusV1 ANOMALY_CALL StopCleanup(void* user) noexcept {
    auto* c = static_cast<Context*>(user);
    if (!c) return anomaly::sdk::Ok();
    // Runs on the UE game thread after the host freezes and drains AHUD ticks.
    // No game resources depend on this DLL, so warn and return Ok even if world
    // teardown prevented reading GObjects.
    try {
        std::scoped_lock lock(c->mutex);
        RestoreSaved(*c);
        ResetPawnCaches(*c, 0);
    } catch (...) {
        Diag(*c, "god: exception during stop cleanup");
    }
    return anomaly::sdk::Ok();
}

void ANOMALY_CALL AhudTick(void* user, const AnomalyUe5AhudFrameV1*) noexcept {
    auto* c = static_cast<Context*>(user);
    if (!c || !c->running.load(std::memory_order_acquire)) return;
    // Never let an exception escape across the host's C ABI boundary.
    try {
        std::scoped_lock lock(c->mutex);
        if (c->running.load(std::memory_order_relaxed)) ApplyGod(*c);
    } catch (...) {
    }
}

// ---- Lifecycle -------------------------------------------------------------
AnomalyStatusV1 ANOMALY_CALL Load(const AnomalyHostApiV1* host, void** output) noexcept {
    if (!host || !output) return Fail("invalid arguments", ANOMALY_STATUS_V1_INVALID_ARGUMENT);
    *output = nullptr;
    try {
        auto context = std::make_unique<Context>();
        Context& c = *context;
        c.host = host;
        const anomaly::sdk::Host services(host);
        c.core = services.Query<AnomalyCoreServiceV1>(ANOMALY_CORE_SERVICE_V1_ID).get();
        c.lifecycle = services.Query<AnomalyGameLifecycleServiceV1>(
                                  ANOMALY_GAME_LIFECYCLE_SERVICE_V1_ID)
                          .get();
        c.names = services.Query<AnomalyUe5NamesServiceV1>(ANOMALY_UE5_NAMES_SERVICE_V1_ID, 1).get();
        c.ahud = services.Query<AnomalyUe5AhudServiceV1>(ANOMALY_UE5_AHUD_SERVICE_V1_ID).get();

        constexpr std::size_t kCoreMinSize =
            offsetof(AnomalyCoreServiceV1, write_memory) +
            sizeof(AnomalyCoreServiceV1::write_memory);
        constexpr std::size_t kLifecycleMinSize =
            offsetof(AnomalyGameLifecycleServiceV1, unregister_stop_cleanup) +
            sizeof(AnomalyGameLifecycleServiceV1::unregister_stop_cleanup);
        constexpr std::size_t kNamesMinSize =
            offsetof(AnomalyUe5NamesServiceV1, resolve_utf8) +
            sizeof(AnomalyUe5NamesServiceV1::resolve_utf8);
        constexpr std::size_t kAhudMinSize =
            offsetof(AnomalyUe5AhudServiceV1, unsubscribe) +
            sizeof(AnomalyUe5AhudServiceV1::unsubscribe);

        if (!c.core || c.core->struct_size < kCoreMinSize || !c.core->read_memory ||
            !c.core->write_memory || !c.lifecycle || c.lifecycle->struct_size < kLifecycleMinSize ||
            !c.lifecycle->register_stop_cleanup || !c.lifecycle->unregister_stop_cleanup ||
            !c.names || c.names->struct_size < kNamesMinSize || !c.names->resolve_utf8 || !c.ahud ||
            c.ahud->struct_size < kAhudMinSize || !c.ahud->subscribe || !c.ahud->unsubscribe) {
            return Fail("required SDK service unavailable");
        }

        std::string diagnostic;
        if (!c.profile.Load(host, "compatibility.profile.json",
                            {"nte", "HTGame.exe", ".text", "godmode-v1"}, {}, true, "", &diagnostic)) {
            Log(c, ANOMALY_CORE_LOG_LEVEL_V1_ERROR, diagnostic);
            return Fail("profile validation failed");
        }
        if (!LoadEngineLayout(c.profile, c.layout, diagnostic)) {
            Log(c, ANOMALY_CORE_LOG_LEVEL_V1_ERROR, diagnostic);
            return Fail("profile layout validation failed");
        }
        if (!ResolveRipGlobal(c, "world", c.world_global) ||
            !ResolveRipGlobal(c, "objects-rip", c.objects_global)) {
            return Fail("profile symbols unresolved");
        }

        ObjectArray objects{};
        if (!Plausible(c.world_global) || !Plausible(c.objects_global) ||
            !LoadObjectArray(c, objects)) {
            return Fail("engine globals unresolved");
        }
        const A current_world = Pointer(c, c.world_global);
        c.world_pointer = Plausible(current_world) ? current_world : 0;
        Diag(c, "globals worldGlobal=0x%llX objectsGlobal=0x%llX objectsCount=%u",
             static_cast<unsigned long long>(c.world_global),
             static_cast<unsigned long long>(c.objects_global),
             static_cast<unsigned>(objects.count));

        *output = context.release();
        return anomaly::sdk::Ok();
    } catch (...) {
        return Fail("GodMode load failed", ANOMALY_STATUS_V1_FAILED);
    }
}

AnomalyStatusV1 ANOMALY_CALL Start(void* context) noexcept {
    auto* c = static_cast<Context*>(context);
    if (!c) return Fail("missing context", ANOMALY_STATUS_V1_INVALID_ARGUMENT);
    if (c->running.load(std::memory_order_acquire)) return anomaly::sdk::Ok();
    try {
        {
            std::scoped_lock lock(c->mutex);
            ResetPawnCaches(*c, 0);
            c->fall_layout_class = 0;
            c->fall_damage_offset = 0;
            c->fall_threshold_offset = 0;
            c->god_gates_reported = false;
            c->bitfield_multi_owner_reported = false;
            c->pawn_probe_reported = false;
            c->fall_flags_reported = false;
            c->component_missing_reported = false;
            c->journal_full_reported = false;
        }
        if (c->cleanup_handle.id == 0) {
            const auto registered = c->lifecycle->register_stop_cleanup(
                c->lifecycle->user, &StopCleanup, c, &c->cleanup_handle);
            if (!anomaly::sdk::Succeeded(registered)) return registered;
        }
        if (c->ahud_handle.id == 0) {
            const auto status = c->ahud->subscribe(c->ahud->user, &AhudTick, c, &c->ahud_handle);
            if (!anomaly::sdk::Succeeded(status)) {
                if (c->cleanup_handle.id != 0) {
                    c->lifecycle->unregister_stop_cleanup(c->lifecycle->user, c->cleanup_handle);
                    c->cleanup_handle = {};
                }
                return status;
            }
        }
    } catch (...) {
        return Fail("GodMode start failed", ANOMALY_STATUS_V1_FAILED);
    }
    c->running.store(true, std::memory_order_release);
    Diag(*c, "GodMode started");
    return anomaly::sdk::Ok();
}

AnomalyStatusV1 ANOMALY_CALL Stop(void* context, std::uint32_t) noexcept {
    auto* c = static_cast<Context*>(context);
    if (!c) return anomaly::sdk::Ok();
    try {
        c->running.store(false, std::memory_order_release);
        AnomalyStatusV1 status = anomaly::sdk::Ok();
        if (c->ahud_handle.id != 0) {
            const auto unsubscribed = c->ahud->unsubscribe(c->ahud->user, c->ahud_handle);
            if (anomaly::sdk::Succeeded(unsubscribed) ||
                unsubscribed.code == ANOMALY_STATUS_V1_NOT_FOUND) {
                c->ahud_handle = {};
            } else {
                status = unsubscribed;
            }
        }
        {
            std::scoped_lock lock(c->mutex);
            ResetPawnCaches(*c, 0);
        }
        Diag(*c, "GodMode stopped");
        return status;
    } catch (...) {
        return Fail("GodMode stop failed", ANOMALY_STATUS_V1_FAILED);
    }
}

void ANOMALY_CALL Unload(void* context) noexcept {
    std::unique_ptr<Context> c(static_cast<Context*>(context));
    if (!c) return;
    if (c->ahud_handle.id != 0 && c->ahud && c->ahud->unsubscribe) {
        c->ahud->unsubscribe(c->ahud->user, c->ahud_handle);
        c->ahud_handle = {};
    }
    if (c->cleanup_handle.id != 0 && c->lifecycle && c->lifecycle->unregister_stop_cleanup) {
        c->lifecycle->unregister_stop_cleanup(c->lifecycle->user, c->cleanup_handle);
        c->cleanup_handle = {};
    }
}

}  // namespace

ANOMALY_SDK_EXPORT AnomalyStatusV1 ANOMALY_CALL AnomalyPluginEntryV1(
    AnomalyPluginDescriptorV1* descriptor) noexcept {
    if (!descriptor || descriptor->struct_size < sizeof(*descriptor)) {
        return Fail("invalid descriptor", ANOMALY_STATUS_V1_INVALID_ARGUMENT);
    }
    descriptor->struct_size = sizeof(*descriptor);
    descriptor->api_major = ANOMALY_PLUGIN_API_V1_MAJOR;
    descriptor->api_minor = ANOMALY_PLUGIN_API_V1_MINOR;
    descriptor->id = anomaly::sdk::StringView("nekoniko.godmode");
    descriptor->name = anomaly::sdk::StringView("GodMode");
    descriptor->author = anomaly::sdk::StringView("NEKONIKO");
    descriptor->version = anomaly::sdk::StringView("1.0.4");
    descriptor->on_load = &Load;
    descriptor->on_start = &Start;
    descriptor->on_stop = &Stop;
    descriptor->on_unload = &Unload;
    descriptor->on_update = nullptr;
    descriptor->on_draw = nullptr;
    descriptor->on_overlay = nullptr;
    return anomaly::sdk::Ok();
}
