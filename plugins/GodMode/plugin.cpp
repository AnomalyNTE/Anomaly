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
// It starts working as soon as the host starts the plugin and stops as soon as
// the host stops it; every field it changed is restored from a saved original.
//
// Offsets are resolved through the engine's reflection (property names) and
// every write is guarded by class / element-size / field-class checks; the few
// native (non-reflected) offsets are validated once per class against reflected
// FloatProperty offsets before use.
//
// Diagnostics are emitted at warning level because the host drops plugin info
// records from its log.
#include <anomaly/sdk/cpp.hpp>
#include <anomaly/sdk/profile.hpp>

#include <Windows.h>

#include <array>
#include <atomic>
#include <chrono>
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace {

using A = std::uintptr_t;

// ---- Engine layout (UE 5.6, validated at runtime before use) ---------------
constexpr std::uint32_t kObjectClass = 0x10;      // UObject::Class
constexpr std::uint32_t kObjectName = 0x18;       // UObject::Name (FName)
constexpr std::uint32_t kObjectOuter = 0x20;      // UObject::Outer
constexpr std::uint32_t kObjectsCount = 0x14;     // TUObjectArray::NumElements
constexpr std::uint32_t kObjectsPerChunk = 0x10000;
constexpr std::uint32_t kObjectItemStride = 0x18;

// ---- Local player chain (World -> GameInstance -> LocalPlayers -> PC -> Pawn)
constexpr std::uint32_t kWorldGameInstance = 560;
constexpr std::uint32_t kLocalPlayers = 56;
constexpr std::uint32_t kController = 48;
constexpr std::uint32_t kPawn = 776;
// APlayerController::AcknowledgedPawn: the pawn the local client controls.
constexpr std::uint32_t kAcknowledgedPawn = 0x370;

constexpr std::uint32_t kMaxPlausibleHP = 100000000u;

// Native (non-reflected) floats on AHTAbilityCharacter. Their offsets are
// cross-checked against reflected FloatProperty offsets before any write.
constexpr std::uint32_t kHaveFallDamage = 0xA88;         // float
constexpr std::uint32_t kFallDamageThreshold = 0xB08;    // float
constexpr std::size_t kMaxSavedFields = 2048;            // bounded journal

// A field written by this plugin, with the value it had before the first write.
// The full identity (object, outer, class pointer, class name, FName, offset,
// size) is kept so a later occupant of the same address can never be mistaken
// for it, even when the new occupant has the same class and outer.
struct SavedField {
    A object{};
    A outer{};
    A object_class{};
    std::string class_name;
    std::uint64_t object_name{};   // UObject::Name (FName, 8 bytes at +0x18)
    std::int32_t offset{};
    std::uint8_t size{};       // 1 or 4 bytes
    std::uint8_t original[4]{};
};

struct Context {
    const AnomalyHostApiV1* host{};
    const AnomalyCoreServiceV1* core{};
    const AnomalyUe5NamesServiceV1* names{};
    const AnomalyUe5AhudServiceV1* ahud{};
    AnomalyGenerationHandleV1 ahud_handle{};

    anomaly::sdk::ProfileSnapshot profile;
    A world_address{};
    A objects_address{};
    A world_global{};             // address of the GWorld variable itself
    A world_pointer{};            // value stored in GWorld (re-read every frame)
    A objects_global{};           // address of the TUObjectArray global itself
    A objects_pointer{};          // value of TUObjectArray::Objects

    std::atomic<bool> running{false};
    std::mutex mutex;             // guards the caches, journal and counters
    std::vector<SavedField> saved;

    // Restore handshake: Stop asks with a monotonically increasing generation,
    // the game-thread tick performs the restore and acknowledges it; Stop then
    // unsubscribes. All state is protected by wait_mutex. restore_active is
    // cleared by Start so a stale request cannot be acknowledged after a restart.
    std::uint64_t restore_gen{0};
    std::uint64_t restore_ack{0};
    bool restore_active{};
    std::mutex wait_mutex;
    std::condition_variable wait_cv;
    bool ever_subscribed{};

    A cached_component{};
    A cached_component_class{};
    A cached_player_attr_set{};
    A cached_player_attr_set_class{};
    A cached_pawn{};
    // UClass each cached offset was resolved from; offsets are re-resolved
    // whenever the owning class changes so a class switch cannot mix layouts.
    A offsets_component_class{};
    std::int32_t hp_offset{};
    std::int32_t max_hp_offset{};
    std::int32_t max_hp_temp_offset{};
    A native_layout_class{};      // UClass the native offsets were verified against
    bool native_layout_ok{};
    bool cached_pawn_validated{};

    bool god_gates_reported{};
    bool bitfield_multi_owner_reported{};
    bool pawn_probe_reported{};
    bool native_flags_reported{};
    std::uint64_t next_field_diag_ms{};
    std::uint64_t next_sample_ms{};
    float hp_min{-1.0f};
    std::uint64_t stat_refills{};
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

A Pointer(Context& c, A address) noexcept {
    A value{};
    return Read(c, address, value) ? value : 0;
}

// Distinguishes "the read failed" from "the field is legitimately null", which
// Pointer() by itself cannot. List walks must fail closed on the former.
bool ReadPointer(Context& c, A address, A& out) noexcept {
    out = 0;
    if (!(address > 0x10000 && address < 0x00007FFFFFFFFFFFULL)) return false;
    return Read(c, address, out);
}

bool Plausible(A address) noexcept {
    return address > 0x10000 && address < 0x00007FFFFFFFFFFFULL;
}

// ---- Names -----------------------------------------------------------------
std::string NameText(Context& c, A object) {
    if (!Plausible(object)) return {};
    std::uint32_t index{};
    if (!Read(c, object + kObjectName, index) || index == 0) return {};
    std::array<char, 256> buffer{};
    std::size_t size = buffer.size();
    if (!anomaly::sdk::Succeeded(c.names->resolve_utf8(
            c.names->user, index, buffer.data(), &size)) ||
        size < 2 || size > buffer.size()) {
        return {};
    }
    return std::string(buffer.data(), size - 1);
}

A ObjectClass(Context& c, A object) { return Plausible(object) ? Pointer(c, object + kObjectClass) : 0; }
A ObjectOuter(Context& c, A object) { return Plausible(object) ? Pointer(c, object + kObjectOuter) : 0; }

// ---- GObjects --------------------------------------------------------------
struct ObjectArray {
    A base{};
    std::uint32_t count{};
    std::uint32_t chunk_count{};
    A chunk_base{};
};

bool LoadObjectArray(Context& c, ObjectArray& out) {
    if (!c.objects_global) return false;
    // TUObjectArray lives at the global address:
    //   Objects @ +0x00, MaxElements @ +0x10, NumElements @ +0x14, NumChunks @ +0x1C
    out.base = c.objects_global;
    out.chunk_base = Pointer(c, out.base);
    if (!Read(c, out.base + kObjectsCount, out.count)) return false;
    std::uint32_t num_chunks{};
    if (!Read(c, out.base + 0x1C, num_chunks)) return false;   // fail closed
    if (!Plausible(out.chunk_base) || out.count < 1000 || out.count > 0x4000000u) return false;
    if (num_chunks == 0) return false;                          // fail closed
    const std::uint64_t capacity = static_cast<std::uint64_t>(num_chunks) * kObjectsPerChunk;
    if (out.count > capacity) return false;
    out.chunk_count = num_chunks;
    return true;
}

A ObjectAt(Context& c, const ObjectArray& array, std::uint32_t index) {
    if (index >= array.count) return 0;                         // index bound
    const std::uint32_t chunk_index = index / kObjectsPerChunk;
    if (array.chunk_count == 0 || chunk_index >= array.chunk_count) return 0;
    const A chunk = Pointer(c, array.chunk_base + static_cast<A>(chunk_index) * 8);
    if (!Plausible(chunk)) return 0;
    return Pointer(c, chunk + static_cast<A>(index % kObjectsPerChunk) * kObjectItemStride);
}

// O(1) liveness check: a live UObject stores its index into GUObjectArray at
// UObjectBase::InternalIndex (+0x0C). A freed slot usually keeps ClassPrivate
// and OuterPrivate intact, so those two fields alone cannot prove liveness; the
// index must still resolve back to the same address.
bool IsLiveObject(Context& c, A object) {
    if (!Plausible(object)) return false;
    std::int32_t index{};
    if (!Read(c, object + 0x0C, index) || index < 0) return false;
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
    const A instance = Pointer(c, c.world_pointer + kWorldGameInstance);
    if (!Plausible(instance)) return no_pawn();
    // LocalPlayers is a TArray<ULocalPlayer*> at instance + kLocalPlayers:
    // Data at +0, Num at +8. Read Num from the array itself, not from Data.
    std::int32_t player_count{};
    if (!Read(c, instance + kLocalPlayers + 8, player_count) || player_count <= 0) return no_pawn();
    const A players = Pointer(c, instance + kLocalPlayers);
    if (!Plausible(players)) return no_pawn();
    const A local = Pointer(c, players);
    if (!Plausible(local)) return no_pawn();
    const A controller = Pointer(c, local + kController);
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
    const A acknowledged = Pointer(c, controller + kAcknowledgedPawn);
    const A replicated = Pointer(c, controller + kPawn);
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
    c.hp_offset = 0;
    c.max_hp_offset = 0;
    c.max_hp_temp_offset = 0;
    c.offsets_component_class = 0;
}

A AttributeComponent(Context& c, A pawn) {
    if (!Plausible(pawn)) {
        ResetPawnCaches(c, 0);
        return 0;
    }
    ResetPawnCaches(c, pawn);
    if (c.cached_component) {
        // Liveness FIRST: ObjectClass/ObjectOuter/NameText must not touch a
        // cached pointer that may already have been freed.
        bool valid = false;
        if (IsLiveObject(c, c.cached_component)) {
            const A outer = ObjectOuter(c, c.cached_component);
            const A cls = ObjectClass(c, c.cached_component);
            const std::string name = Plausible(cls) ? NameText(c, cls) : std::string();
            valid = outer == pawn && cls == c.cached_component_class &&
                    (name == "HTAttributeComponent" || name == "HTAbilitySystemComponent");
        }
        if (valid) return c.cached_component;
        c.cached_component = 0;
        c.cached_component_class = 0;
    }
    ObjectArray array{};
    if (!LoadObjectArray(c, array)) return 0;
    for (std::uint32_t i = 0; i < array.count; ++i) {
        const A object = ObjectAt(c, array, i);
        if (!Plausible(object) || ObjectOuter(c, object) != pawn) continue;
        const std::string cls = NameText(c, ObjectClass(c, object));
        if (cls == "HTAttributeComponent" || cls == "HTAbilitySystemComponent") {
            c.cached_component = object;
            c.cached_component_class = ObjectClass(c, object);
            return object;
        }
    }
    return 0;
}

// HTPlayerAttributeSet carries the game's own Limit*/Ignore* damage gates.
A PlayerAttributeSetOf(Context& c, A pawn) {
    if (!Plausible(pawn)) {
        ResetPawnCaches(c, 0);
        return 0;
    }
    ResetPawnCaches(c, pawn);
    if (c.cached_player_attr_set) {
        // Liveness FIRST: never read ClassPrivate/OuterPrivate or chase the
        // class pointer of a cached object that may have been freed.
        bool valid = false;
        if (IsLiveObject(c, c.cached_player_attr_set)) {
            const A outer = ObjectOuter(c, c.cached_player_attr_set);
            const A cls = ObjectClass(c, c.cached_player_attr_set);
            valid = outer == pawn && cls == c.cached_player_attr_set_class && Plausible(cls) &&
                    NameText(c, cls) == "HTPlayerAttributeSet";
        }
        if (valid) return c.cached_player_attr_set;
        c.cached_player_attr_set = 0;
        c.cached_player_attr_set_class = 0;
    }
    ObjectArray array{};
    if (!LoadObjectArray(c, array)) return 0;
    for (std::uint32_t i = 0; i < array.count; ++i) {
        const A object = ObjectAt(c, array, i);
        if (!Plausible(object) || ObjectOuter(c, object) != pawn) continue;
        if (NameText(c, ObjectClass(c, object)) == "HTPlayerAttributeSet") {
            c.cached_player_attr_set = object;
            c.cached_player_attr_set_class = ObjectClass(c, object);
            return object;
        }
    }
    return 0;
}

bool ClassInherits(Context& c, A cls, const char* base_name) {
    for (int guard = 0; Plausible(cls) && guard < 16; ++guard) {
        if (NameText(c, cls) == base_name) return true;
        cls = Pointer(c, cls + 0x40);   // UStruct::SuperStruct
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
        A prop = Pointer(c, cls + 0x50);   // UStruct::ChildProperties
        for (int prop_guard = 0; Plausible(prop) && prop_guard < 500; ++prop_guard) {
            std::uint32_t index{};
            if (Read(c, prop + 0x20, index) && index != 0) {
                std::array<char, 128> buffer{};
                std::size_t size = buffer.size();
                if (anomaly::sdk::Succeeded(c.names->resolve_utf8(
                        c.names->user, index, buffer.data(), &size)) &&
                    size >= 2 && size <= buffer.size() &&
                    std::string(buffer.data(), size - 1) == wanted) {
                    // Fail the lookup if either field cannot be read; returning
                    // true with a stale element/offset is how a type mismatch
                    // slips through into a write.
                    if (!Read(c, prop + 0x34, element)) return false;
                    if (!Read(c, prop + 0x44, offset)) return false;
                    if (out_prop) *out_prop = prop;
                    return true;
                }
            }
            prop = Pointer(c, prop + 0x18);   // FField::Next
        }
        cls = Pointer(c, cls + 0x40);         // UStruct::SuperStruct
    }
    return false;
}

// Name of the FFieldClass that owns an FProperty (e.g. "ByteProperty",
// "BoolProperty", "FloatProperty"). UE revisions disagree on where FFieldClass
// keeps its FName (some put it at +0x00, others at +0x08), so both slots are
// probed and the first one that resolves to a "*Property" name wins. Returns
// empty when neither resolves, and callers must treat empty as "unknown".
std::string FieldClassName(Context& c, A prop) {
    if (!Plausible(prop)) return {};
    const A field_class = Pointer(c, prop + 0x08);   // FField::ClassPrivate
    if (!Plausible(field_class)) return {};
    for (const std::uint32_t at : {0x00u, 0x08u}) {
        std::uint32_t index{};
        if (!Read(c, field_class + at, index) || index == 0) continue;
        std::array<char, 128> buffer{};
        std::size_t size = buffer.size();
        if (!anomaly::sdk::Succeeded(c.names->resolve_utf8(c.names->user, index,
                buffer.data(), &size)) || size < 2 || size > buffer.size()) {
            continue;
        }
        std::string name(buffer.data(), size - 1);
        if (name.size() >= 8 && name.compare(name.size() - 8, 8, "Property") == 0) {
            return name;
        }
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
        if (cls == 0) break;                      // normal end of the class chain
        if (!Plausible(cls)) return -1;           // corrupt non-null pointer
        if (class_guard >= 12) return -1;         // too deep or cyclic
        A child{};
        if (!ReadPointer(c, cls + 0x50, child)) return -1;   // ChildProperties
        A prop = child;
        for (int guard = 0;; ++guard) {
            if (prop == 0) break;                 // normal end of the property list
            if (!Plausible(prop)) return -1;      // corrupt non-null pointer
            if (guard >= 500) return -1;          // longer than we are willing to scan
            std::int32_t prop_offset{};
            if (!Read(c, prop + 0x44, prop_offset)) return -1;
            if (prop_offset == offset) ++count;
            A next{};
            if (!ReadPointer(c, prop + 0x18, next)) return -1;   // FField::Next
            if (!next) break;
            prop = next;
        }
        A super{};
        if (!ReadPointer(c, cls + 0x40, super)) return -1;       // SuperStruct
        if (!super) break;
        cls = super;
    }
    return count;
}

// ---- Changed-field journal ------------------------------------------------
// Drops journal entries whose object is no longer present in GObjects. Used
// before evicting live entries when the journal is full.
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
    return c.saved.size() < before;
}

// Writes one field and records its original value the first time the field is
// touched, so Stop can restore it. Identity is (object, outer, class pointer,
// class name, FName, offset, size): an address reused by another object has a
// different class or FName and its stale entry is replaced instead of reused.
bool WriteTracked(Context& c, A object, std::int32_t offset, std::uint8_t size,
                  const std::uint8_t* value) {
    if (!Plausible(object) || offset <= 0 || (size != 1 && size != 4) || !value) return false;
    const A object_class = ObjectClass(c, object);
    if (!Plausible(object_class)) return false;
    const std::string class_name = NameText(c, object_class);
    if (class_name.empty()) return false;
    const A outer = ObjectOuter(c, object);
    std::uint64_t object_name{};
    if (!Read(c, object + kObjectName, object_name)) return false;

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
            // Prefer dropping entries whose objects are gone; only if that does
            // not free enough space drop the oldest quarter.
            PruneDeadSaved(c);
            if (c.saved.size() >= kMaxSavedFields) {
                const std::size_t drop = kMaxSavedFields / 4;
                c.saved.erase(c.saved.begin(), c.saved.begin() + static_cast<std::ptrdiff_t>(drop));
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


// Writes a reflected bool switch by name; no offset is hardcoded.
bool ForceBool(Context& c, A object, const char* name, std::uint8_t value) {
    std::int32_t offset{};
    std::int32_t element{};
    A prop{};
    if (!FindProperty(c, object, name, offset, element, &prop) || element != 1 || offset <= 0) {
        return false;
    }
    // Refuse packed bitfields: the byte must be claimed by exactly one property.
    // Anything else (several owners, or an untrustworthy walk) fails closed.
    const int owners = PropertiesAtOffset(c, object, offset);
    if (owners != 1) {
        if (!c.bitfield_multi_owner_reported) {
            c.bitfield_multi_owner_reported = true;
            Diag(c, "ForceBool skipped '%s' at +0x%X: property owners=%d (packed bitfield or unreadable table)",
                 name, static_cast<unsigned>(offset), owners);
        }
        return false;
    }
    // Allowlist: only a plain byte property may be overwritten. A BoolProperty
    // can be a single-bit bitfield sharing the byte with unreflected flags, and
    // an unresolvable class name cannot be trusted either.
    const std::string field_class = FieldClassName(c, prop);
    if (field_class != "ByteProperty") {
        if (!c.bitfield_multi_owner_reported) {
            c.bitfield_multi_owner_reported = true;
            Diag(c, "ForceBool skipped '%s' at +0x%X: field class '%s' is not ByteProperty",
                 name, static_cast<unsigned>(offset),
                 field_class.empty() ? "<unresolved>" : field_class.c_str());
        }
        return false;
    }
    std::uint8_t existing{};
    if (!Read(c, object + offset, existing)) return false;
    if (existing > 1) return false;
    if (existing == value) return false;
    return WriteTracked(c, object, offset, 1, &value);
}

// Native (non-reflected) fall-damage floats on AHTAbilityCharacter. The two
// reflected FloatProperty offsets act as a build fingerprint: only when both
// match the expected offsets is the hardcoded layout trusted.
void ApplyNativeFlags(Context& c, A pawn) {
    if (!Plausible(pawn)) return;
    const A pawn_class = ObjectClass(c, pawn);
    const std::string class_name = NameText(c, pawn_class);
    if (!ClassInherits(c, pawn_class, "HTAbilityCharacter")) {
        if (!c.native_flags_reported) {
            c.native_flags_reported = true;
            Diag(c, "native flags skipped: pawn class='%s' is not AHTAbilityCharacter",
                 class_name.c_str());
        }
        return;
    }
    if (c.native_layout_class != pawn_class) {
        c.native_layout_class = pawn_class;
        std::int32_t fall_offset{};
        std::int32_t fall_element{};
        std::int32_t threshold_offset{};
        std::int32_t threshold_element{};
        A fall_prop{};
        A threshold_prop{};
        // A uint32:1 BoolProperty also reports ElementSize 4, so the element size
        // alone is not proof: the field class must be an actual FloatProperty.
        const bool fall_ok = FindProperty(c, pawn, "bHaveFallDamage", fall_offset, fall_element,
                                          &fall_prop) &&
                             fall_element == 4 &&
                             fall_offset == static_cast<std::int32_t>(kHaveFallDamage) &&
                             FieldClassName(c, fall_prop) == "FloatProperty";
        const bool threshold_ok =
            FindProperty(c, pawn, "CalcFallDamageThresholdSeconds", threshold_offset,
                         threshold_element, &threshold_prop) &&
            threshold_element == 4 &&
            threshold_offset == static_cast<std::int32_t>(kFallDamageThreshold) &&
            FieldClassName(c, threshold_prop) == "FloatProperty";
        c.native_layout_ok = fall_ok && threshold_ok;
        Diag(c, "native layout check: bHaveFallDamage=%s(0x%X) CalcFallDamageThresholdSeconds=%s(0x%X) -> %s",
             fall_ok ? "ok" : "mismatch", static_cast<unsigned>(fall_offset),
             threshold_ok ? "ok" : "mismatch", static_cast<unsigned>(threshold_offset),
             c.native_layout_ok ? "trusted" : "refused");
    }
    if (!c.native_layout_ok) return;

    float current_fall{};
    if (Read(c, pawn + kHaveFallDamage, current_fall) && std::isfinite(current_fall) &&
        current_fall > 0.0f && current_fall < 1.0e5f) {
        const float zero = 0.0f;
        WriteTracked(c, pawn, kHaveFallDamage, 4, reinterpret_cast<const std::uint8_t*>(&zero));
    }
    float threshold{};
    if (Read(c, pawn + kFallDamageThreshold, threshold) && std::isfinite(threshold) &&
        threshold >= 0.0f && threshold < 1000.0f) {
        const float safe = 9999.0f;
        WriteTracked(c, pawn, kFallDamageThreshold, 4,
                     reinterpret_cast<const std::uint8_t*>(&safe));
    }
}

void ApplyGod(Context& c) {
    const A pawn = LocalPawn(c);
    if (!Plausible(pawn)) return;

    // Damage gates first: they do not depend on the attribute component, so an
    // unreadable/overshielded HP value must not skip them.
    const A set = PlayerAttributeSetOf(c, pawn);
    if (Plausible(set)) {
        const bool a = ForceBool(c, set, "LimitCanbeDamage", 1);
        const bool b = ForceBool(c, set, "LimitReduceHP", 1);
        const bool d = ForceBool(c, set, "LimitHitBack", 1);
        const bool e = ForceBool(c, set, "LimitBeLinked", 1);
        const bool f = ForceBool(c, set, "LimitSuppress", 1);
        const bool g = ForceBool(c, set, "LimitFloating_HitDown", 1);
        const bool h = ForceBool(c, set, "LimitFloating_Floating", 1);
        const bool i = ForceBool(c, set, "LimitTraction", 1);
        const bool j = ForceBool(c, set, "LimitHitPause", 1);
        // This one must stay off: it re-enables the damage path.
        ForceBool(c, set, "IgnoreLimitCanbeDamage", 0);
        if (!c.god_gates_reported && (a || b || d || e || f || g || h || i || j)) {
            c.god_gates_reported = true;
            Diag(c, "god gates: CanbeDamage=%d ReduceHP=%d HitBack=%d BeLinked=%d "
                    "Suppress=%d HitDown=%d Float=%d Traction=%d HitPause=%d",
                 a, b, d, e, f, g, h, i, j);
        }
    }

    ApplyNativeFlags(c, pawn);

    const A component = AttributeComponent(c, pawn);
    if (!Plausible(component)) {
        const std::uint64_t now = GetTickCount64();
        if (now >= c.next_field_diag_ms) {
            c.next_field_diag_ms = now + 10000;
            Diag(c, "god: pawn=0x%llX component not found (world=0x%llX)",
                 static_cast<unsigned long long>(pawn),
                 static_cast<unsigned long long>(c.world_pointer));
        }
        return;
    }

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

        std::int32_t offset{};
        std::int32_t element{};
        A prop{};
        auto resolve_float = [&](A target, const char* name, std::int32_t& out_offset) {
            offset = 0;
            element = 0;
            prop = 0;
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
            c.hp_offset = -1;   // stop retrying every tick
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

    if (c.hp_min < 0.0f || hp < c.hp_min) c.hp_min = hp;

    // HPCurrent is intentionally not journaled: when the plugin is disabled the
    // refill stops and the restored gates let damage apply again. Restoring a
    // stale HP value could hurt the player after healing/leveling.
    if (hp < max_hp) {
        if (Write(c, component + c.hp_offset, max_hp)) ++c.stat_refills;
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

    const std::uint64_t now = GetTickCount64();
    if (now >= c.next_sample_ms) {
        c.next_sample_ms = now + 5000;
        Diag(c, "god: hp=%.1f/%.1f hpMin=%.1f refills=%llu",
             hp, max_hp, c.hp_min, static_cast<unsigned long long>(c.stat_refills));
    }
}

// Restores every field this plugin changed. Each remembered address is first
// validated against the live GObjects array, then by class pointer, class name
// and outer: an object that was freed and whose address was reused can never be
// written, and objects belonging to another (still alive) pawn are restored too.
bool RestoreSaved(Context& c) {
    if (c.saved.empty()) return true;

    std::unordered_set<A> wanted;
    wanted.reserve(c.saved.size());
    for (const SavedField& f : c.saved) {
        if (Plausible(f.object)) wanted.insert(f.object);
    }
    if (wanted.empty()) {
        c.saved.clear();
        return true;
    }
    ObjectArray array{};
    if (!LoadObjectArray(c, array)) {
        // GObjects is unavailable right now; keep the journal so a later Stop
        // can retry instead of silently losing the originals.
        Diag(c, "god: restore deferred, GObjects unavailable");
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
        if (!Read(c, f.object + kObjectName, object_name) || object_name != f.object_name) {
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
    return true;
}

void ANOMALY_CALL AhudTick(void* user, const AnomalyUe5AhudFrameV1*) {
    auto* c = static_cast<Context*>(user);
    if (!c) return;
    // Never let an exception escape across the host's C ABI boundary.
    try {
        std::uint64_t gen = 0;
        {
            std::lock_guard<std::mutex> wl(c->wait_mutex);
            gen = c->restore_active ? c->restore_gen : 0;
        }
        if (gen != 0) {
            bool restored = false;
            {
                std::scoped_lock lock(c->mutex);
                restored = RestoreSaved(*c);
            }
            if (restored) {
                // Acknowledge only if this exact request is still current; Start
                // may have cancelled it while we were restoring.
                std::lock_guard<std::mutex> wl(c->wait_mutex);
                if (c->restore_active && c->restore_gen == gen) {
                    c->restore_active = false;
                    c->restore_ack = gen;
                    c->wait_cv.notify_all();
                }
            }
        } else if (c->running.load(std::memory_order_acquire)) {
            std::scoped_lock lock(c->mutex);
            if (c->running.load(std::memory_order_relaxed)) ApplyGod(*c);
        }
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
        c.names = services.Query<AnomalyUe5NamesServiceV1>(ANOMALY_UE5_NAMES_SERVICE_V1_ID, 2).get();
        c.ahud = services.Query<AnomalyUe5AhudServiceV1>(ANOMALY_UE5_AHUD_SERVICE_V1_ID).get();
        if (!c.core || !c.core->read_memory || !c.core->write_memory || !c.names ||
            !c.names->resolve_utf8 || !c.ahud || !c.ahud->subscribe || !c.ahud->unsubscribe) {
            return Fail("required SDK service unavailable");
        }

        std::string diagnostic;
        if (!c.profile.Load(host, "compatibility.profile.json",
                            {"nte", "HTGame.exe", ".text", "godmode-v1"}, {}, true, "", &diagnostic)) {
            Log(c, ANOMALY_CORE_LOG_LEVEL_V1_ERROR, diagnostic);
            return Fail("profile validation failed");
        }
        c.world_address = c.profile.Address("world");
        c.objects_address = c.profile.Address("objects-rip");
        if (!c.world_address || !c.objects_address) return Fail("profile symbols unresolved");

        // Both symbols are RIP-relative loads: disp32 at +3, instruction length 7.
        std::int32_t world_disp{};
        std::int32_t objects_disp{};
        if (!Read(c, c.world_address + 3, world_disp) ||
            !Read(c, c.objects_address + 3, objects_disp)) {
            return Fail("profile displacement read failed");
        }
        // Keep the address of GWorld itself so the value can be re-read every
        // frame; a cached UWorld* dangles as soon as the world is swapped.
        c.world_global = c.world_address + 7 + world_disp;
        c.world_pointer = Pointer(c, c.world_global);
        c.objects_global = c.objects_address + 7 + objects_disp;
        c.objects_pointer = Pointer(c, c.objects_global);
        Diag(c, "globals world=0x%llX objectsGlobal=0x%llX objects=0x%llX",
             static_cast<unsigned long long>(c.world_pointer),
             static_cast<unsigned long long>(c.objects_global),
             static_cast<unsigned long long>(c.objects_pointer));
        if (!Plausible(c.world_pointer) || !Plausible(c.objects_pointer)) {
            return Fail("engine globals unresolved");
        }

        *output = context.release();
        return anomaly::sdk::Ok();
    } catch (...) {
        return Fail("GodMode load failed", ANOMALY_STATUS_V1_FAILED);
    }
}

AnomalyStatusV1 ANOMALY_CALL Start(void* context) noexcept {
    auto* c = static_cast<Context*>(context);
    if (!c) return Fail("missing context", ANOMALY_STATUS_V1_INVALID_ARGUMENT);
    if (c->running.load()) return anomaly::sdk::Ok();
    try {
        {
            std::scoped_lock lock(c->mutex);
            ResetPawnCaches(*c, 0);
            c->god_gates_reported = false;
            c->native_flags_reported = false;
            c->bitfield_multi_owner_reported = false;
            c->pawn_probe_reported = false;
            c->next_field_diag_ms = 0;
            c->next_sample_ms = 0;
            c->hp_min = -1.0f;
            c->stat_refills = 0;
            c->native_layout_class = 0;
            c->native_layout_ok = false;
        }
        {
            std::lock_guard<std::mutex> wl(c->wait_mutex);
            // Cancel any stale restore request from a timed-out Stop without
            // rewinding the generation counter (it must stay monotonic).
            c->restore_active = false;
        }
        // A previous Stop may have timed out with the subscription still live;
        // reuse it instead of overwriting (and leaking) the handle.
        if (c->ahud_handle.id == 0) {
            const auto status = c->ahud->subscribe(c->ahud->user, &AhudTick, c, &c->ahud_handle);
            if (!anomaly::sdk::Succeeded(status)) return status;
            c->ever_subscribed = true;
        }
    } catch (...) {
        return Fail("GodMode start failed", ANOMALY_STATUS_V1_FAILED);
    }
    c->running.store(true);
    Diag(*c, "GodMode started");
    return anomaly::sdk::Ok();
}

AnomalyStatusV1 ANOMALY_CALL Stop(void* context, std::uint32_t deadline_ms) noexcept {
    auto* c = static_cast<Context*>(context);
    if (!c) return anomaly::sdk::Ok();
    try {
        c->running.store(false);
        AnomalyStatusV1 status = anomaly::sdk::Ok();
        if (c->ahud_handle.id) {
            // Restore on the UE game thread: publish a generation number, wait
            // for the AHUD tick to restore and acknowledge it, then unsubscribe.
            // Off-thread writes would race with game-thread GC and teardown.
            std::uint64_t my_gen = 0;
            {
                std::lock_guard<std::mutex> wl(c->wait_mutex);
                my_gen = ++c->restore_gen;
                c->restore_active = true;
                c->restore_ack = 0;
            }
            const std::uint32_t wait_ms =
                deadline_ms < 500u ? 500u : (deadline_ms > 3000u ? 3000u : deadline_ms);
            bool done = false;
            {
                std::unique_lock<std::mutex> lock(c->wait_mutex);
                done = c->wait_cv.wait_for(lock, std::chrono::milliseconds(wait_ms),
                                           [c, my_gen] { return c->restore_ack == my_gen; });
            }
            if (!done) {
                // No game-thread frame arrived in time. Keep the subscription
                // and the active request; the next tick finishes the restore and
                // a later Stop/Unload can unsubscribe.
                return Fail("restore pending: no game frame", ANOMALY_STATUS_V1_TIMEOUT);
            }
            status = c->ahud->unsubscribe(c->ahud->user, c->ahud_handle);
            if (anomaly::sdk::Succeeded(status)) c->ahud_handle = {};
        } else {
            // No subscription exists to run a game-thread restore. Never touch
            // live UE objects from this (host) thread; keep the journal so the
            // module can be retained and a future Start can restore it.
            std::scoped_lock lock(c->mutex);
            if (!c->saved.empty()) {
                Diag(*c, "god: stop without subscription, journal retained (%u fields)",
                     static_cast<unsigned>(c->saved.size()));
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

void PinModuleForUnload() {
    HMODULE retained{};
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       reinterpret_cast<LPCWSTR>(&PinModuleForUnload), &retained);
}

void ANOMALY_CALL Unload(void* context) noexcept {
    auto* c = static_cast<Context*>(context);
    if (!c) return;
    if (!anomaly::sdk::Succeeded(Stop(c, 2000))) {
        // Restore could not complete; keep the module mapped and the context alive.
        PinModuleForUnload();
        return;
    }
    // The SDK documents unsubscribe as "normally drains" an already-entered
    // callback; there is no hard guarantee. A callback preempted around the
    // subscribe/unsubscribe boundary could outlive the context, so once this
    // plugin has ever subscribed, the module and context are retained.
    if (c->ever_subscribed) {
        PinModuleForUnload();
        return;
    }
    delete c;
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
