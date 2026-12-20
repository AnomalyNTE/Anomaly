#include <anomaly/sdk/cpp.hpp>
#include <anomaly/sdk/localization.hpp>
#include <anomaly/sdk/profile.hpp>

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include <fstream>
#include <chrono>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cstddef>
#include <sstream>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace infinite_stamina {
using namespace anomaly::sdk;
using Address = std::uintptr_t;
using Handle = AnomalyGenerationHandleV1;

// Only the engine's reflection layout is versioned here. Gameplay offsets are
// resolved by property name and type, never copied from the dumped player layout.
struct Layout {
    std::uint32_t object_class{}, object_name{}, super{}, properties{}, struct_size{};
    std::uint32_t field_class{}, field_class_name{}, field_next{}, field_name{};
    std::uint32_t array_dim{}, element_size{}, property_offset{};
    std::uint32_t object_index{}, object_outer{}, children{}, ufield_next{};
    std::uint32_t function_num_parms{}, function_parms_size{}, function_return_offset{};
};

Layout ParseLayout(const Profile& profile) {
    return {
        profile.Value("objectClass", 4096, alignof(Address)),
        profile.Value("objectName", 4096, 4),
        profile.Value("structSuper", 4096, alignof(Address)),
        profile.Value("structProperties", 4096, alignof(Address)),
        profile.Value("structSize", 4096, 4),
        profile.Value("fieldClass", 4096, alignof(Address)),
        profile.Value("fieldClassName", 4096, 4),
        profile.Value("fieldNext", 4096, alignof(Address)),
        profile.Value("fieldName", 4096, 4),
        profile.Value("propertyArrayDim", 4096, 4),
        profile.Value("propertyElementSize", 4096, 4),
        profile.Value("propertyOffset", 4096, 4),
        profile.Value("objectInternalIndex", 4096, 4),
        profile.Value("objectOuter", 4096, alignof(Address)),
        profile.Value("structChildren", 4096, alignof(Address)),
        profile.Value("ufieldNext", 4096, alignof(Address)),
        profile.Value("functionNumParms", 4096),
        profile.Value("functionParmsSize", 4096, 2),
        profile.Value("functionReturnOffset", 4096, 2)};
}

struct Binding {
    Address object_class{};
    std::int32_t first{}, second{};
};

struct Context {
    explicit Context(const AnomalyHostApiV1* api) : localizer(api) {}
    Localizer localizer;
    const AnomalyCoreServiceV1* core{};
    const AnomalyUe5NamesServiceV1* names{};
    const AnomalyUe5ObjectsServiceV1* objects{};
    const AnomalyUe5ProcessEventServiceV1* events{};
    const AnomalyNtePlayerServiceV1* player{};
    Layout layout;
    std::atomic<bool> running{false};
    // Game domain only. Cache reflected class metadata, never instance pointers.
    Handle get_pawn{};
    Binding pawn_fields{}, strength_fields{};
    std::string_view last_status;
    std::uint32_t last_code{};
    bool update_reported{};
    std::atomic<bool> always_on{false};
    int ui_open = 1;
    int ui_check = 0;
    Address eff_pawn{}, eff_state{};
    Address eff_owner[16]{}, eff_cls[16]{};
    Address eff_addrs[16]{};
    std::int32_t eff_base_off[16]{}, eff_cur_off[16]{};
    float eff_orig_base[16]{}, eff_orig_cur[16]{};
    int eff_count{};
    bool eff_missing_logged{}, eff_found_logged{};
    // HUD stamina bar hiding (reflection only, no code patch).
    Address hud_pawn_class{}, hud_ctrl_class{}, hud_comp_class{}, hud_widget_class{};
    std::int32_t hud_ctrl_off{}, hud_comp_off{}, hud_widget_off{}, hud_vis_off{};
    Handle hud_set_vis{};
    Address hud_last_widget{};
    bool hud_lookup_failed{}, hud_ok_logged{}, hud_hook_logged{}, hud_collapsed{};
    std::uint64_t hud_last_ms{}, hud_lookup_retry_ms{}, stat_ms{};
    unsigned hud_hides{};
};

std::uint64_t NowMs() noexcept {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

template<class T> const T* Service(Host host, const char* id) noexcept {
    const auto* service = host.Query<T>(id).get();
    return service && service->struct_size >= sizeof(T) ? service : nullptr;
}

template<class T> bool Read(const Context& c, Address address, T& value) noexcept {
    return address && Succeeded(c.core->read_memory(c.core->user, address,
        {reinterpret_cast<std::uint8_t*>(&value), sizeof(value)}));
}

template<class T> bool Write(const Context& c, Address address, T value) noexcept {
    return address && Succeeded(c.core->write_memory(c.core->user, address,
        {reinterpret_cast<const std::uint8_t*>(&value), sizeof(value)}));
}

Address Pointer(const Context& c, Address address) noexcept {
    Address value{};
    return Read(c, address, value) ? value : 0;
}

std::string Name(const Context& c, Address address) {
    std::uint32_t id{};
    std::array<char, 256> text{};
    std::size_t size = text.size();
    if (!Read(c, address, id) || !Succeeded(c.names->resolve_utf8(
            c.names->user, id, text.data(), &size)) || size < 2 || size > text.size()) return {};
    return {text.data(), size - 1};
}

Address FindClass(const Context& c, Address type, std::string_view name) {
    for (unsigned depth = 0; type && depth < 32; ++depth) {
        if (Name(c, type + c.layout.object_name) == name) return type;
        type = Pointer(c, type + c.layout.super);
    }
    return 0;
}

// snapshot_at supplies a real registry handle, including generation and serial.
// Never fabricate a UObject handle from a borrowed address.
Handle ObjectHandle(const Context& c, Address object) {
    std::int32_t index{};
    std::uint32_t name{};
    AnomalyUe5ObjectSnapshotV1 snapshot{sizeof(snapshot)};
    if (!Read(c, object + c.layout.object_index, index) || index < 0 ||
        !Read(c, object + c.layout.object_name, name) ||
        !Succeeded(c.objects->snapshot_at(c.objects->user, static_cast<std::uint32_t>(index), &snapshot)) ||
        snapshot.name_id != name) return {};
    return snapshot.handle;
}

// HTGame_parameters.hpp: OnRep_StrengthCurrent(float OldValue), no return.
// Validate the actual UFunction and its sole scalar parameter before dispatch.
Handle StrengthNotifier(const Context& c, Address owner) {
    if (!owner) return {};
    Address function = Pointer(c, owner + c.layout.children);
    for (unsigned count = 0; function && count < 4096; ++count) {
        if (Name(c, function + c.layout.object_name) == "OnRep_StrengthCurrent") {
            const Address type = Pointer(c, function + c.layout.object_class);
            std::uint8_t parameter_count{};
            std::uint16_t size{}, return_offset{};
            if (!type || Name(c, type + c.layout.object_name) != "Function" ||
                Pointer(c, function + c.layout.object_outer) != owner ||
                !Read(c, function + c.layout.function_num_parms, parameter_count) || parameter_count != 1 ||
                !Read(c, function + c.layout.function_parms_size, size) || size != sizeof(float) ||
                !Read(c, function + c.layout.function_return_offset, return_offset) || return_offset != UINT16_MAX)
                return {};
            const Address parameter = Pointer(c, function + c.layout.properties);
            const Address parameter_type = parameter ? Pointer(c, parameter + c.layout.field_class) : 0;
            std::int32_t dimension{}, element{}, offset{};
            Address next_parameter{};
            if (!parameter_type || Name(c, parameter_type + c.layout.field_class_name) != "FloatProperty" ||
                Name(c, parameter + c.layout.field_name) != "OldValue" ||
                !Read(c, parameter + c.layout.array_dim, dimension) || dimension != 1 ||
                !Read(c, parameter + c.layout.element_size, element) || element != sizeof(float) ||
                !Read(c, parameter + c.layout.property_offset, offset) || offset != 0 ||
                !Read(c, parameter + c.layout.field_next, next_parameter) || next_parameter != 0) return {};
            return ObjectHandle(c, function);
        }
        function = Pointer(c, function + c.layout.ufield_next);
    }
    return {};
}

// The declared owner, scalar dimension, field class, alignment and owner size
// must all match. A BoolProperty with a four-byte element is not a float.
std::int32_t Property(const Context& c, Address owner, std::string_view name,
                      std::string_view field_type, std::int32_t size) {
    if (!owner) return 0;
    std::int32_t owner_size{};
    if (!Read(c, owner + c.layout.struct_size, owner_size) || owner_size <= size ||
        owner_size > 1024 * 1024) return 0;
    Address field = Pointer(c, owner + c.layout.properties);
    for (unsigned count = 0; field && count < 4096; ++count) {
        if (Name(c, field + c.layout.field_name) == name) {
            const Address type = Pointer(c, field + c.layout.field_class);
            std::int32_t dimension{}, element{}, offset{};
            if (!type || Name(c, type + c.layout.field_class_name) != field_type ||
                !Read(c, field + c.layout.array_dim, dimension) || dimension != 1 ||
                !Read(c, field + c.layout.element_size, element) || element != size ||
                !Read(c, field + c.layout.property_offset, offset) || offset <= 0 ||
                offset % size || offset > owner_size - size) return 0;
            return offset;
        }
        field = Pointer(c, field + c.layout.field_next);
    }
    return 0;
}

void Report(Context& c, std::string_view key, std::string_view fallback,
            std::uint32_t code = ANOMALY_STATUS_V1_UNAVAILABLE) {
    if (c.last_status == key && c.last_code == code) return;
    c.last_status = key;
    c.last_code = code;
    const auto value = std::to_string(code);
    const std::array<std::string_view,1> args{value};
    const auto message = c.localizer.Format(key, fallback, args);
    const auto level = (code == ANOMALY_STATUS_V1_OK)
        ? ANOMALY_CORE_LOG_LEVEL_V1_INFO
        : ANOMALY_CORE_LOG_LEVEL_V1_WARNING;
    c.core->log(c.core->user, level, StringView(message));
}

void Warn(Context& c) {
    Report(c, "status.unavailable",
        "Stamina refill is unavailable: the player layout, values or memory access could not be validated");
}

// Engine_parameters.hpp: Controller_K2_GetPawn is one pointer return, no inputs.
void CaptureSample(Context& c, Address pawn, Address state, float current, float maximum);

struct GetPawnParams { Address result{}; };
static_assert(sizeof(GetPawnParams) == 8 && offsetof(GetPawnParams, result) == 0);

std::int32_t PropInChain(const Context& c, Address owner, std::string_view name,
                          std::string_view field_type, std::int32_t size) {
    for (Address cls = owner; cls;) {
        const auto off = Property(c, cls, name, field_type, size);
        if (off > 0) return off;
        cls = Pointer(c, cls + c.layout.super);
    }
    return 0;
}

static bool WriteF32(const Context& c, Address at, float v) {
    return at && Succeeded(c.core->write_memory(c.core->user, at,
        {reinterpret_cast<const std::uint8_t*>(&v), sizeof(v)}));
}

void DumpProps(Context& c, Address cls, const char* tag) {
    if (!cls) return;
    std::string out = std::string("diag ") + tag + " props:";
    for (Address cl = cls; cl;) {
        Address field = Pointer(c, cl + c.layout.properties);
        for (unsigned n = 0; field && n < 4096; ++n) {
            const std::string nm = Name(c, field + c.layout.field_name);
            if (nm.find("Ability") != std::string::npos || nm.find("Attribute") != std::string::npos ||
                nm.find("ASC") != std::string::npos || nm.find("Spawned") != std::string::npos ||
                nm.find("Strength") != std::string::npos) {
                const Address ft = Pointer(c, field + c.layout.field_class);
                std::int32_t off{};
                Read(c, field + c.layout.property_offset, off);
                out += " " + nm + "@" + std::to_string(off);
            }
            field = Pointer(c, field + c.layout.field_next);
        }
        cl = Pointer(c, cl + c.layout.super);
    }
    c.core->log(c.core->user, ANOMALY_CORE_LOG_LEVEL_V1_WARNING, StringView(out));
}

// Find UGameplayAttributeSet instance on AbilitySystemComponent.SpawnedAttributes.
std::int32_t EffOffsetOnClass(const Context& c, Address cls, int& base_off, int& cur_off) {
    if (!cls) return 0;
    std::int32_t off = PropInChain(c, cls, "StrengthUseEfficiency", "StructProperty", 16);
    if (off > 0) { base_off = 8; cur_off = 12; return off; }
    off = PropInChain(c, cls, "StrengthUseEfficiency", "StructProperty", 8);
    if (off > 0) { base_off = 0; cur_off = 4; return off; }
    return 0;
}

void AddEffAttr(Context& c, Address attr) {
    if (!attr || c.eff_count >= 16) return;
    const Address cls = Pointer(c, attr + c.layout.object_class);
    if (!cls) return;
    int bo{}, co{};
    const std::int32_t off = EffOffsetOnClass(c, cls, bo, co);
    if (!off) return;
    const Address eff = attr + off;
    for (int i = 0; i < c.eff_count; ++i) if (c.eff_addrs[i] == eff) return;
    float b{}, cur{};
    if (!Read(c, eff + bo, b) || !Read(c, eff + co, cur)) return;
    const int i = c.eff_count++;
    c.eff_owner[i] = attr;
    c.eff_cls[i] = cls;
    c.eff_addrs[i] = eff;
    c.eff_base_off[i] = bo; c.eff_cur_off[i] = co;
    c.eff_orig_base[i] = b; c.eff_orig_cur[i] = cur;
}

void ResolveEfficiency(Context& c, Address pawn, Address state) {
    if (c.eff_count || (!state && !pawn)) return;
    const char* direct[] = {"AbilityAttributeSet", "CharacterAttribute", "DefaultMovementAttributeSet",
                            "FirstJumpMovementAttributeSet", "SecondJumpMovementAttributeSet"};
    for (Address obj : {pawn, state}) {
        if (!obj) continue;
        const Address cls = Pointer(c, obj + c.layout.object_class);
        if (!cls) continue;
        for (const char* nm : direct) {
            const auto off = PropInChain(c, cls, nm, "ObjectProperty", 8);
            if (!off) continue;
            const Address attr = Pointer(c, obj + off);
            if (attr) AddEffAttr(c, attr);
        }
    }
    Address asc{};
    for (Address obj : {pawn, state}) {
        if (!obj) continue;
        const Address cls = Pointer(c, obj + c.layout.object_class);
        if (!cls) continue;
        for (const char* nm : {"HTAbilitySystemComponent", "AbilitySystemComponent"}) {
            const auto off = PropInChain(c, cls, nm, "ObjectProperty", 8);
            if (off) { asc = Pointer(c, obj + off); if (asc) break; }
        }
        if (asc) break;
    }
    if (!asc) return;
    const Address asc_cls = Pointer(c, asc + c.layout.object_class);
    if (!asc_cls) return;
    const int32_t arr = PropInChain(c, asc_cls, "SpawnedAttributes", "ArrayProperty", 16);
    if (!arr) return;
    const Address data = Pointer(c, asc + arr);
    std::int32_t num{};
    if (!data || !Read(c, asc + arr + 8, num) || num <= 0 || num > 64) return;
    for (std::int32_t i = 0; i < num && c.eff_count < 16; ++i) {
        const Address attr = Pointer(c, data + static_cast<Address>(i) * sizeof(Address));
        if (attr) AddEffAttr(c, attr);
    }
    // Also try ASC-level attribute subobjects with the same property name on class.
    const auto attr_off = PropInChain(c, asc_cls, "AbilityAttributeSet", "ObjectProperty", 8);
    if (attr_off) {
        const Address attr = Pointer(c, asc + attr_off);
        if (attr) AddEffAttr(c, attr);
    }
}

void RestoreEfficiency(Context& c) {
    for (int i = 0; i < c.eff_count; ++i) {
        if (!c.eff_owner[i] || !c.eff_cls[i] ||
            Pointer(c, c.eff_owner[i] + c.layout.object_class) != c.eff_cls[i]) continue;
        WriteF32(c, c.eff_addrs[i] + c.eff_base_off[i], c.eff_orig_base[i]);
        WriteF32(c, c.eff_addrs[i] + c.eff_cur_off[i], c.eff_orig_cur[i]);
    }
    c.eff_count = 0;
}

void LockEfficiency(Context& c, Address pawn, Address state) {
    if (c.eff_pawn != pawn || c.eff_state != state) {
        if (c.eff_count > 0) RestoreEfficiency(c);
        c.eff_pawn = pawn; c.eff_state = state;
        c.eff_count = 0;
        c.eff_found_logged = c.eff_missing_logged = false;
    }
    if (!c.eff_count) ResolveEfficiency(c, pawn, state);
    if (!c.eff_count) {
        if (!c.eff_missing_logged) {
            c.eff_missing_logged = true;
            c.core->log(c.core->user, ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
                StringView("eff lock NOT resolved (ASC/SpawnedAttributes/GameplayAttributeSet)"));
            if (state) DumpProps(c, Pointer(c, state + c.layout.object_class), "state");
            if (pawn) DumpProps(c, Pointer(c, pawn + c.layout.object_class), "pawn");
        }
        return;
    }
    if (!c.eff_found_logged) {
        c.eff_found_logged = true;
        char b[160]{};
        std::snprintf(b, sizeof(b), "eff lock resolved: %d attr set(s), first=0x%llX off=0x%X/0x%X",
            c.eff_count, static_cast<unsigned long long>(c.eff_addrs[0]),
            c.eff_base_off[0], c.eff_cur_off[0]);
        c.core->log(c.core->user, ANOMALY_CORE_LOG_LEVEL_V1_INFO, StringView(b));
    }
    for (int i = 0; i < c.eff_count; ++i) {
        if (!c.eff_owner[i] || !c.eff_cls[i] ||
            Pointer(c, c.eff_owner[i] + c.layout.object_class) != c.eff_cls[i]) {
            c.eff_count = 0;
            break;
        }
        float b{}, cur{};
        const Address base = c.eff_addrs[i] + c.eff_base_off[i];
        const Address curr = c.eff_addrs[i] + c.eff_cur_off[i];
        if (Read(c, base, b) && b != 0.0f) WriteF32(c, base, 0.0f);
        if (Read(c, curr, cur) && cur != 0.0f) WriteF32(c, curr, 0.0f);
    }
}

// Direct guard at AHTPlayerState::ModifyStrength:
// 0x85DD5F6: 0F 84 30 01 00 00 (je cleanup when New==Old)
// -> 90 E9 30 01 00 00 (always jump to cleanup; never writes StrengthCurrent or calls OnRep).
static std::uint8_t* g_nd_site = nullptr;
static std::uint8_t g_nd_orig[6]{};
static bool g_nd_applied = false, g_nd_failed = false;

static bool SafeEqual6(const std::uint8_t* p, const std::uint8_t* pat) noexcept {
    __try { return std::memcmp(p, pat, 6) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static bool SafeCopy6(std::uint8_t* dst, const std::uint8_t* src) noexcept {
    __try { std::memcpy(dst, src, 6); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void ApplyNoDrainPatch(Context& c) {
    if (g_nd_applied || g_nd_failed) return;
    auto* base = reinterpret_cast<std::uint8_t*>(GetModuleHandleW(nullptr));
    if (!base) return;
    std::uint8_t* site = base + 0x85DD5F6;
    const std::uint8_t expect[6]{0x0F,0x84,0x30,0x01,0x00,0x00};
    const std::uint8_t repl[6]{0x90,0xE9,0x30,0x01,0x00,0x00};
    if (SafeEqual6(site, repl)) {
        // A previous generation left the patch in place; adopt it and restore to the original bytes later.
        std::memcpy(g_nd_orig, expect, 6);
        g_nd_site = site;
        g_nd_applied = true;
        c.core->log(c.core->user, ANOMALY_CORE_LOG_LEVEL_V1_INFO,
            StringView("no-drain patch applied at 85DD5F6 (adopted existing patch)"));
        return;
    }
    if (!SafeEqual6(site, expect)) {
        g_nd_failed = true;
        c.core->log(c.core->user, ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
            StringView("no-drain patch site mismatch at 85DD5F6"));
        return;
    }
    DWORD op{};
    if (!VirtualProtect(site, 6, PAGE_EXECUTE_READWRITE, &op)) { g_nd_failed = true; return; }
    std::memcpy(g_nd_orig, expect, 6);
    const bool wrote = SafeCopy6(site, repl);
    FlushInstructionCache(GetCurrentProcess(), site, 6);
    DWORD ig{};
    VirtualProtect(site, 6, op, &ig);
    if (!wrote) { g_nd_failed = true; return; }
    g_nd_site = site;
    g_nd_applied = true;
    c.core->log(c.core->user, ANOMALY_CORE_LOG_LEVEL_V1_INFO,
        StringView("no-drain patch applied at 85DD5F6 (skip StrengthCurrent write + OnRep)"));
}

void RestoreNoDrainPatch(Context& c) {
    if (!g_nd_applied || !g_nd_site) return;
    DWORD op{};
    if (VirtualProtect(g_nd_site, 6, PAGE_EXECUTE_READWRITE, &op)) {
        std::memcpy(g_nd_site, g_nd_orig, 6);
        FlushInstructionCache(GetCurrentProcess(), g_nd_site, 6);
        DWORD ig{};
        VirtualProtect(g_nd_site, 6, op, &ig);
    }
    g_nd_applied = false;
    g_nd_site = nullptr;
    c.core->log(c.core->user, ANOMALY_CORE_LOG_LEVEL_V1_INFO,
        StringView("no-drain patch restored at 85DD5F6"));
}

// HUD stamina bar: AHTPlayerController.StrengthBarWidgetComponent -> Widget (UHTUI_StrengthBar).
// The game itself hides the bar with UWidget::SetVisibility(Collapsed). We do the same through the
// reflected UFunction, resolved by name, so no game function is patched and no null object is touched.
// ESlateVisibility: Visible=0 Collapsed=1 Hidden=2 HitTestInvisible=3 SelfHitTestInvisible=4.
struct SetVisibilityParams { std::uint8_t visibility{}; std::uint8_t pad[7]{}; };
static_assert(sizeof(SetVisibilityParams) == 8);

namespace hud_hook {
void SetWidget(Address widget) noexcept;
int EnsureInstalled();
unsigned BlockedCount() noexcept;
void Restore();
} // namespace hud_hook

// Walks Pawn.Controller -> StrengthBarWidgetComponent -> Widget by reflection every call.
// Only class-level property offsets are cached; every object pointer is re-read each tick,
// so respawns and character switches are followed immediately.
static Address ResolveHudWidget(Context& c, Address pawn) {
    if (!pawn) return 0;
    const Address pawn_class = Pointer(c, pawn + c.layout.object_class);
    if (!pawn_class) return 0;
    if (c.hud_pawn_class != pawn_class) {
        c.hud_pawn_class = pawn_class;
        c.hud_ctrl_off = PropInChain(c, pawn_class, "Controller", "ObjectProperty", sizeof(Address));
    }
    if (!c.hud_ctrl_off) return 0;
    const Address ctrl = Pointer(c, pawn + c.hud_ctrl_off);
    if (!ctrl) return 0;
    const Address ctrl_class = Pointer(c, ctrl + c.layout.object_class);
    if (!ctrl_class) return 0;
    if (c.hud_ctrl_class != ctrl_class) {
        c.hud_ctrl_class = ctrl_class;
        c.hud_comp_off = PropInChain(c, ctrl_class, "StrengthBarWidgetComponent", "ObjectProperty", sizeof(Address));
    }
    if (!c.hud_comp_off) return 0;
    const Address comp = Pointer(c, ctrl + c.hud_comp_off);
    if (!comp) return 0;
    const Address comp_class = Pointer(c, comp + c.layout.object_class);
    if (!comp_class) return 0;
    if (c.hud_comp_class != comp_class) {
        c.hud_comp_class = comp_class;
        c.hud_widget_off = PropInChain(c, comp_class, "Widget", "ObjectProperty", sizeof(Address));
    }
    if (!c.hud_widget_off) return 0;
    const Address widget = Pointer(c, comp + c.hud_widget_off);
    if (!widget) return 0;
    const Address widget_class = Pointer(c, widget + c.layout.object_class);
    if (!widget_class) return 0;
    if (c.hud_widget_class != widget_class) {
        c.hud_widget_class = widget_class;
        c.hud_vis_off = PropInChain(c, widget_class, "Visibility", "EnumProperty", 1);
        if (!c.hud_vis_off) c.hud_vis_off = PropInChain(c, widget_class, "Visibility", "ByteProperty", 1);
    }
    return widget;
}

void HideStrengthBar(Context& c, Address pawn) {
    const Address widget = ResolveHudWidget(c, pawn);
    hud_hook::SetWidget(widget);
    if (!widget) {
        c.hud_last_widget = 0;
        c.hud_collapsed = false;
        return;
    }
    if (widget != c.hud_last_widget) {
        c.hud_last_widget = widget;
        c.hud_collapsed = false;
        c.hud_last_ms = 0;
    }
    const int hook_state = hud_hook::EnsureInstalled();
    if (!c.hud_hook_logged && hook_state != 0) {
        c.hud_hook_logged = true;
        c.core->log(c.core->user,
            hook_state > 0 ? ANOMALY_CORE_LOG_LEVEL_V1_INFO : ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
            StringView(hook_state > 0 ? "HUD show hook installed at 9DFC0B0 (suppresses ShowStrengthBar for the local bar)"
                                      : "HUD show hook NOT installed (prologue mismatch at 9DFC0B0); polling SetVisibility only"));
    }
    const std::uint64_t now_ms = NowMs();
    constexpr std::uint64_t kHudPollIntervalMs = 300;
    constexpr std::uint64_t kHudLookupRetryMs = 2000;
    if (c.hud_vis_off) {
        if (c.hud_collapsed && hook_state > 0 && c.hud_last_ms && (now_ms - c.hud_last_ms) < kHudPollIntervalMs)
            return;
    } else {
        if (c.hud_last_ms && (now_ms - c.hud_last_ms) < kHudPollIntervalMs)
            return;
    }
    std::uint8_t vis = 0xFF;
    if (c.hud_vis_off) {
        if (Read(c, widget + c.hud_vis_off, vis) && vis == 1) {
            c.hud_collapsed = true;
            c.hud_last_ms = now_ms;
            return;
        }
        c.hud_collapsed = false;
    }
    if (!c.hud_set_vis.id) {
        if (c.hud_lookup_failed && now_ms < c.hud_lookup_retry_ms) return;
        const auto lookup = c.objects->find_exact(c.objects->user,
            StringView("/Script/UMG.Widget.SetVisibility"), &c.hud_set_vis);
        if (!Succeeded(lookup)) {
            if (!c.hud_lookup_failed) {
                c.core->log(c.core->user, ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
                    StringView("HUD hide unavailable: /Script/UMG.Widget.SetVisibility not found"));
            }
            c.hud_lookup_failed = true;
            c.hud_lookup_retry_ms = now_ms + kHudLookupRetryMs;
            c.hud_set_vis = {};
            return;
        }
        c.hud_lookup_failed = false;
        c.hud_lookup_retry_ms = 0;
    }
    const Handle widget_handle = ObjectHandle(c, widget);
    if (!widget_handle.id) return;
    SetVisibilityParams params{};
    params.visibility = 1; // Collapsed
    c.hud_last_ms = now_ms;
    if (!Succeeded(c.events->invoke(c.events->user, widget_handle, c.hud_set_vis, &params, sizeof(params)))) {
        c.hud_set_vis = {};
        c.hud_collapsed = false;
        return;
    }
    ++c.hud_hides;
    if (c.hud_vis_off) c.hud_collapsed = true;
    if (!c.hud_ok_logged) {
        c.hud_ok_logged = true;
        char b[200]{};
        std::snprintf(b, sizeof(b), "HUD stamina bar hidden: widget=0x%llX vis_off=0x%X prev_vis=%d",
            static_cast<unsigned long long>(widget), static_cast<unsigned>(c.hud_vis_off), static_cast<int>(vis));
        c.core->log(c.core->user, ANOMALY_CORE_LOG_LEVEL_V1_INFO, StringView(b));
    }
}

void Refill(Context& c) {
    Handle controller{};
    const auto player_status = c.player->get_object_handles(c.player->user, nullptr, &controller);
    if (!Succeeded(player_status) || !controller.id) {
        c.pawn_fields = {};
        c.strength_fields = {};
        c.eff_count = 0; c.eff_pawn = 0; c.eff_state = 0;
        c.hud_last_widget = 0; c.hud_collapsed = false;
        hud_hook::SetWidget(0);
        Report(c, "status.player", "Waiting for the local player (status {0})", player_status.code);
        return;
    }
    if (!c.get_pawn.id) {
        const auto lookup = c.objects->find_exact(c.objects->user,
            StringView("/Script/Engine.Controller.K2_GetPawn"), &c.get_pawn);
        if (!Succeeded(lookup)) {
            Report(c, "status.lookup", "Could not find the stamina player getter (status {0})", lookup.code);
            return;
        }
    }
    GetPawnParams params{};
    const auto invoked = c.events->invoke(c.events->user, controller, c.get_pawn, &params, sizeof(params));
    if (!Succeeded(invoked)) {
        c.get_pawn = {};
        Report(c, "status.invoke", "Could not query the controlled character (status {0})", invoked.code);
        return;
    }
    // The returned pointer is borrowed only for this synchronous Game callback.
    // Re-read both pawn and PlayerState every tick, including after respawns.
    if (!params.result) {
        c.pawn_fields = {};
        c.strength_fields = {};
        c.eff_count = 0; c.eff_pawn = 0; c.eff_state = 0;
        c.hud_last_widget = 0; c.hud_collapsed = false;
        hud_hook::SetWidget(0);
        Report(c, "status.no_pawn", "Waiting for a controlled character");
        return;
    }
    const Address pawn_class = Pointer(c, params.result + c.layout.object_class);
    if (!pawn_class) { Report(c, "status.pawn_class", "Could not read the controlled character class"); return; }
    if (c.pawn_fields.object_class != pawn_class) {
        c.pawn_fields = {pawn_class};
        const Address owner = FindClass(c, pawn_class, "Pawn");
        c.pawn_fields.first = Property(c, owner, "PlayerState", "ObjectProperty", sizeof(Address));
    }
    if (!c.pawn_fields.first) { Warn(c); return; }
    const Address state = Pointer(c, params.result + c.pawn_fields.first);
    if (!state) {
        c.eff_count = 0; c.eff_pawn = 0; c.eff_state = 0;
        c.hud_last_widget = 0; c.hud_collapsed = false;
        hud_hook::SetWidget(0);
        Report(c, "status.no_state", "Waiting for the character's player state");
        return;
    }
    const Address state_class = Pointer(c, state + c.layout.object_class);
    if (!state_class) { Report(c, "status.state_class", "Could not read the player state class"); return; }
    if (c.strength_fields.object_class != state_class) {
        c.strength_fields = {state_class};
        const Address owner = FindClass(c, state_class, "HTPlayerState");
        c.strength_fields.first = Property(c, owner, "StrengthCurrent", "FloatProperty", sizeof(float));
        c.strength_fields.second = Property(c, owner, "StrengthMax", "FloatProperty", sizeof(float));
    }
    const auto& fields = c.strength_fields;
    if (!fields.first || !fields.second || fields.first == fields.second) { Warn(c); return; }
    float current{}, maximum{};
    if (!Read(c, state + fields.first, current) || !Read(c, state + fields.second, maximum) ||
        !std::isfinite(current) || !std::isfinite(maximum) || current < 0 || maximum <= 0) {
        Warn(c);
        return;
    }
    CaptureSample(c, params.result, state, current, maximum);
    ApplyNoDrainPatch(c);
    LockEfficiency(c, params.result, state);
    HideStrengthBar(c, params.result);
    if (std::fabs(current - maximum) > 0.001f) {
        static_cast<void>(c.core->write_memory(c.core->user, state + fields.first,
            {reinterpret_cast<const std::uint8_t*>(&maximum), sizeof(maximum)}));
    }
    Report(c, "status.active", "Stamina refill is active", ANOMALY_STATUS_V1_OK);
    const std::uint64_t stat_now = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    if (stat_now - c.stat_ms > 15000) {
        c.stat_ms = stat_now;
        char sb[160]{};
        std::snprintf(sb, sizeof(sb), "STAM str=%.1f/%.1f hud_hides=%u hud_blocked=%u hud_chain=%d",
            current, maximum, c.hud_hides, hud_hook::BlockedCount(), c.hud_ok_logged ? 1 : 0);
        c.core->log(c.core->user, ANOMALY_CORE_LOG_LEVEL_V1_INFO, StringView(sb));
    }
}


// ---------------- 升腾之焰 exit virtual-method slot hook ----------------
// The 8.5s exit path is a virtual method of ShinkuLogicObj: its code is at
// RVA 0x79C2600 (zeroes +0x274, +0x248, +0x24c, calls 0x79AC550 with enable=0).
// The vtable slot holding that pointer is at RVA 0xEC1D058. We replace only
// that slot with a stub that suppresses the exit while the character is
// actually sprinting (state274==2 && VelocityLength>600); otherwise it calls
// the original function, so stop/walk exits behave as before.
extern "C" __declspec(dllimport) unsigned short __stdcall RtlCaptureStackBackTrace(
    unsigned long FramesToSkip, unsigned long FramesToCapture, void** BackTrace, unsigned long* BackTraceHash);

namespace exit_hook {
static std::atomic<bool> g_block{false};
static std::atomic<bool> g_always{true};
static Context* g_ctx = nullptr;
static Address g_base = 0;
static Address g_tagrem = 0;
static Address g_utag = 0;
static Address g_rage_asc = 0;
static Address g_saved_elem = 0, g_saved_ctx = 0;
static bool g_saved_valid = false;
static unsigned g_orphans = 0;
static bool g_preserved = false;
static std::atomic<bool> g_stop_exit_req{false};
static std::atomic<bool> g_stop_exit_done{false};
static Address g_logic_addr = 0;
static Address g_rage_elem = 0;
static Address g_handler{};
static std::uint8_t* g_setter = nullptr;
static std::uint8_t g_setter_orig[14]{};
static bool g_setter_patched = false;
static bool g_tried = false;
static Address g_logged_cls{};

static void Log(const char* text) {
    std::ofstream f("C:/godmode_pr/shinku_patch.log", std::ios::out | std::ios::app);
    if (f) f << text << '\n';
}

static void Flow(const char* text) {
    std::ofstream f("C:/godmode_pr/shinku_native_flow.log", std::ios::out | std::ios::app);
    if (f) f << text << '\n';
}

static std::atomic<unsigned> g_blocked{0}, g_passed{0};

static void LogStack(const char* tag, void* self, int arg) {
    void* bt[24]{};
    const unsigned short n = RtlCaptureStackBackTrace(0, 24, bt, nullptr);
    auto* base = reinterpret_cast<std::uint8_t*>(GetModuleHandleW(nullptr));
    const unsigned long long now = static_cast<unsigned long long>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    char buf[1200]{};
    int off = std::snprintf(buf, sizeof(buf), "%llu %s self=0x%llX arg=%d n=%u bt:",
        now, tag, static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(self)), arg, (unsigned)n);
    for (unsigned i = 0; i < n && off < static_cast<int>(sizeof(buf)) - 24; ++i) {
        const auto addr = reinterpret_cast<std::uintptr_t>(bt[i]);
        const auto b = reinterpret_cast<std::uintptr_t>(base);
        if (addr >= b && addr < b + 0x30000000)
            off += std::snprintf(buf + off, sizeof(buf) - off, " %llX", static_cast<unsigned long long>(addr - b));
        else
            off += std::snprintf(buf + off, sizeof(buf) - off, " ?%llX", static_cast<unsigned long long>(addr));
    }
    Log(buf);
}

static void ANOMALY_CALL HookSetter(void* self, void* /*a2*/, int arg) noexcept {
    if (!g_always.load(std::memory_order_relaxed)) {
        int before = -1;
        if (self) before = *reinterpret_cast<int*>(reinterpret_cast<std::uint8_t*>(self) + 0x274);
        char fb[192]{};
        std::snprintf(fb, sizeof(fb), "%llu OFF_SETTER arg=%d state_before=%d block=%d self=0x%llX",
            static_cast<unsigned long long>(GetTickCount64()), arg, before,
            g_block.load(std::memory_order_relaxed) ? 1 : 0,
            static_cast<unsigned long long>(reinterpret_cast<Address>(self)));
        Flow(fb);
    }
    // Q ultimate also enters/form-transitions through Shinku state; do not suppress
    // its state/remove while the Q key is physically held.
    const bool q_ultra = (GetAsyncKeyState('Q') & 0x8000) != 0;
    if (g_block.load(std::memory_order_relaxed) && arg <= 0 && !q_ultra &&
        reinterpret_cast<Address>(self) == g_logic_addr) {
        const unsigned n = g_blocked.fetch_add(1, std::memory_order_relaxed);
        if (n < 8) LogStack("BLOCK_SET0", self, arg);
        return; // state already 2: do not rewrite or replay the entry handler
    } else {
        const unsigned n = g_passed.fetch_add(1, std::memory_order_relaxed);
        if (n < 4) LogStack("PASS_SET", self, arg);
    }
    const int state = arg > 0 ? 2 : 0;
    if (self) *reinterpret_cast<std::int32_t*>(reinterpret_cast<std::uint8_t*>(self) + 0x274) = state;
    if (g_handler) {
        using HandlerFn = void (*)(void*, int);
        reinterpret_cast<HandlerFn>(g_handler)(self, arg > 0 ? 1 : 0);
    }
}

static Address FindSetterUFunction(Context& c, Address cls) {
    for (Address owner = cls; owner; owner = Pointer(c, owner + c.layout.super)) {
        for (Address f = Pointer(c, owner + c.layout.children); f; f = Pointer(c, f + c.layout.ufield_next)) {
            const Address fc = Pointer(c, f + c.layout.field_class);
            if (!fc) continue;
            if (Name(c, fc + c.layout.object_name) != "Function") continue;
            if (Name(c, f + c.layout.object_name) == "SetShinkuState") return f;
        }
    }
    return 0;
}

struct Detour {
    Address target = 0;
    void* tramp = nullptr;
    std::uint8_t orig[16]{};
    std::size_t n = 0;
    bool ok = false;
};
static Detour g_remove;
static std::atomic<unsigned> g_rem_logs{0}, g_rem_blocks{0};

struct PendingRemove { Address elem{}, def{}, ctx{}; bool valid{}; };
static PendingRemove g_pending;
static Address g_rage_def = 0;

static bool IsRageDef(Address def) {
    if (!def || !g_ctx) return false;
    if (def == g_rage_def) return true;
    const std::string n = Name(*g_ctx, def + g_ctx->layout.object_name);
    if (n.find("Buff_Shinku_RageMove") == std::string::npos) return false;
    g_rage_def = def;
    return true;
}

static bool CallOriginalRemove(void* elem, void* ctx) noexcept {
    if (!g_remove.tramp) return false;
    using RemoveFn = void (*)(void*, void*);
    __try {
        reinterpret_cast<RemoveFn>(g_remove.tramp)(elem, ctx);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static Address g_rage_ctx = 0;
static Address g_ctxs[12]{};
static unsigned g_ctxs_n = 0;
static void RememberCtx(Address ctx) {
    if (!ctx) return;
    for (unsigned i = 0; i < g_ctxs_n; ++i) if (g_ctxs[i] == ctx) return;
    if (g_ctxs_n < 12) g_ctxs[g_ctxs_n++] = ctx;
}

static Address FindLiveRageElem(Address ctx, Address def) noexcept {
    __try {
        const Address data = *reinterpret_cast<Address*>(ctx + 0x130);
        const int num = *reinterpret_cast<int*>(ctx + 0x138);
        if (data && num > 0 && num <= 4096) {
            for (int i = 0; i < num; ++i) {
                const Address e = data + static_cast<Address>(i) * 0x360;
                if (*reinterpret_cast<Address*>(e + 0x18) == def &&
                    *reinterpret_cast<std::uint8_t*>(e + 0x2DF) == 0) return e;
            }
            for (int i = 0; i < num; ++i) {
                const Address e = data + static_cast<Address>(i) * 0x360;
                if (*reinterpret_cast<Address*>(e + 0x18) == def) return e;
            }
        }
        Address p = *reinterpret_cast<Address*>(ctx + 0x2E8);
        for (int n = 0; p && n < 16; ++n, p = *reinterpret_cast<Address*>(p + 0x2F8)) {
            if (*reinterpret_cast<Address*>(p + 0x18) == def) return p;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return 0;
}

static Address FindRageElemByName(Address ctx) noexcept {
    if (!g_ctx) return 0;
    const Address data = *reinterpret_cast<Address*>(ctx + 0x130);
    const int num = *reinterpret_cast<int*>(ctx + 0x138);
    if (data && num > 0 && num <= 4096) {
        for (int i = 0; i < num; ++i) {
            const Address e = data + static_cast<Address>(i) * 0x360;
            const Address def = *reinterpret_cast<Address*>(e + 0x18);
            if (!def) continue;
            const std::string n = Name(*g_ctx, def + g_ctx->layout.object_name);
            if (n.find("Buff_Shinku_RageMove") != std::string::npos) { g_rage_def = def; return e; }
        }
    }
    Address p = *reinterpret_cast<Address*>(ctx + 0x2E8);
    for (int n = 0; p && n < 16; ++n, p = *reinterpret_cast<Address*>(p + 0x2F8)) {
        const Address def = *reinterpret_cast<Address*>(p + 0x18);
        if (!def) continue;
        const std::string nm = Name(*g_ctx, def + g_ctx->layout.object_name);
        if (nm.find("Buff_Shinku_RageMove") != std::string::npos) { g_rage_def = def; return p; }
    }
    return 0;
}

static bool CallTagRemove(Address ctx, Address elem, std::uint8_t flag) noexcept {
    if (!g_tagrem) return false;
    using TagFn = void (*)(void*, void*, std::uint8_t);
    __try {
        reinterpret_cast<TagFn>(g_tagrem)(reinterpret_cast<void*>(ctx), reinterpret_cast<void*>(elem), flag);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static int ReadState274() noexcept {
    if (!g_logic_addr) return -1;
    int st = -1;
    __try { st = *reinterpret_cast<int*>(g_logic_addr + 0x274); } __except (EXCEPTION_EXECUTE_HANDLER) { st = -2; }
    return st;
}

static bool CallUpdateTagMap(Address asc, Address tag_array) noexcept {
    if (!g_utag || !asc || !tag_array) return false;
    using Fn = void (*)(void*, void*, int);
    __try {
        reinterpret_cast<Fn>(g_utag)(reinterpret_cast<void*>(asc), reinterpret_cast<void*>(tag_array), -1);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool ForceState0() noexcept {
    if (!g_logic_addr) return false;
    __try { *reinterpret_cast<int*>(g_logic_addr + 0x274) = 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    if (g_handler) {
        using HandlerFn = void (*)(void*, int);
        reinterpret_cast<HandlerFn>(g_handler)(reinterpret_cast<void*>(g_logic_addr), 0);
    }
    Log("FORCE_STATE0 handler called");
    return ReadState274() == 0;
}

static bool ExitBySavedRemove() {
    if (!g_saved_valid || !g_remove.tramp || !g_saved_elem) return false;
    g_block.store(false, std::memory_order_relaxed);
    Log("OFF_REPLAY_REMOVE begin");
    using RemoveFn = void (*)(void*, void*);
    reinterpret_cast<RemoveFn>(g_remove.tramp)(reinterpret_cast<void*>(g_saved_elem), reinterpret_cast<void*>(g_saved_ctx));
    g_saved_valid = false;
    char b[180]{};
    std::snprintf(b, sizeof(b), "OFF_REPLAY_REMOVE after state274=%d", ReadState274());
    Log(b);
    if (ReadState274() == 0) { g_preserved = false; g_orphans = 0; return true; }
    return false;
}

static bool ExitByTags() {
    if (ReadState274() != 2) { g_preserved = false; g_orphans = 0; return true; }
    if (!g_utag || !g_rage_def || !g_rage_asc) {
        char b[200]{};
        std::snprintf(b, sizeof(b), "EXITBYTAG missing utag=%llX def=%llX asc=%llX orphans=%u",
            static_cast<unsigned long long>(g_utag), static_cast<unsigned long long>(g_rage_def),
            static_cast<unsigned long long>(g_rage_asc), g_orphans);
        Log(b);
        if (g_logic_addr && ForceState0()) { g_preserved = false; g_orphans = 0; return true; }
        return false;
    }
    int tagcount = 0;
    __try { tagcount = *reinterpret_cast<int*>(g_rage_def + 0xA20 + 8); } __except (EXCEPTION_EXECUTE_HANDLER) { tagcount = -1; }
    char b[240]{};
    std::snprintf(b, sizeof(b), "EXITBYTAG begin def=0x%llX asc=0x%llX tagcount=%d orphans=%u",
        static_cast<unsigned long long>(g_rage_def), static_cast<unsigned long long>(g_rage_asc),
        tagcount, g_orphans);
    Log(b);
    g_block.store(false, std::memory_order_relaxed);
    const int tries = (tagcount > 0 && tagcount < 8) ? tagcount : 2;
    for (int i = 0; i < tries && ReadState274() == 2; ++i) {
        if (!CallUpdateTagMap(g_rage_asc, g_rage_def + 0xA20)) { Log("EXITBYTAG UpdateTagMap faulted"); break; }
        std::snprintf(b, sizeof(b), "EXITBYTAG after UpdateTagMap[%d] state274=%d", i + 1, ReadState274());
        Log(b);
    }
    if (ReadState274() == 2) {
        Log("EXITBYTAG state still 2 -> ForceState0");
        static_cast<void>(ForceState0());
        std::snprintf(b, sizeof(b), "EXITBYTAG after ForceState0 state274=%d", ReadState274());
        Log(b);
    }
    const bool done = (ReadState274() == 0);
    if (done) { g_preserved = false; g_orphans = 0; }
    return done;
}

static void ReplayPending() {
    if (g_logic_addr) {
        int cur = -1;
        __try { cur = *reinterpret_cast<int*>(g_logic_addr + 0x274); } __except (EXCEPTION_EXECUTE_HANDLER) { cur = -1; }
        if (cur != 2) { g_pending = PendingRemove{}; return; }
    }
    const Address pending_ctx = g_pending.valid ? g_pending.ctx : 0;
    const Address pending_elem = g_pending.valid ? g_pending.elem : 0;
    Address def = g_pending.valid ? g_pending.def : g_rage_def;
    g_pending = PendingRemove{};
    Address ctx_cands[14]{};
    int nctx = 0;
    auto add_ctx = [&](Address cc) {
        if (!cc) return;
        for (int i = 0; i < nctx; ++i) if (ctx_cands[i] == cc) return;
        if (nctx < 14) ctx_cands[nctx++] = cc;
    };
    add_ctx(pending_ctx);
    add_ctx(g_rage_ctx);
    for (unsigned i = 0; i < g_ctxs_n; ++i) add_ctx(g_ctxs[i]);
    if (!nctx) { Log("REPLAY no ctx"); return; }
    Address ctx = 0, e = 0;
    if (pending_ctx && def) {
        Address pe = 0;
        if (pending_elem) {
            __try {
                if (*reinterpret_cast<Address*>(pending_elem + 0x18) == def) pe = pending_elem;
            } __except (EXCEPTION_EXECUTE_HANDLER) { pe = 0; }
        }
        if (!pe) {
            __try { pe = FindLiveRageElem(pending_ctx, def); } __except (EXCEPTION_EXECUTE_HANDLER) { pe = 0; }
        }
        if (pe) { ctx = pending_ctx; e = pe; }
    }
    for (int i = 0; i < nctx && !e; ++i) {
        const Address cc = ctx_cands[i];
        if (def) e = FindLiveRageElem(cc, def);
        if (!e) e = FindRageElemByName(cc);
        if (e) { ctx = cc; break; }
    }
    if (!e) {
        static unsigned long long last_gone = 0;
        const unsigned long long now = static_cast<unsigned long long>(GetTickCount64());
        if (now - last_gone > 2000) { last_gone = now; Log("REPLAY rage elem gone"); }
        return;
    }
    if (!def) def = *reinterpret_cast<Address*>(e + 0x18);
    std::uint8_t f2dc{}, f2dd{}, f2de{}, f2df{};
    __try {
        f2dc = *reinterpret_cast<std::uint8_t*>(e + 0x2DC);
        f2dd = *reinterpret_cast<std::uint8_t*>(e + 0x2DD);
        f2de = *reinterpret_cast<std::uint8_t*>(e + 0x2DE);
        f2df = *reinterpret_cast<std::uint8_t*>(e + 0x2DF);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    char b[200]{};
    std::snprintf(b, sizeof(b), "REPLAY elem=0x%llX def=0x%llX flags=%02X%02X%02X%02X",
        static_cast<unsigned long long>(e), static_cast<unsigned long long>(def),
        f2dc, f2dd, f2de, f2df);
    Log(b);
    g_block.store(false, std::memory_order_relaxed);
    Log("REPLAY original Remove (rescanned elem)");
    if (!CallOriginalRemove(reinterpret_cast<void*>(e), reinterpret_cast<void*>(ctx)))
        Log("REPLAY faulted");
    int st = -1;
    if (g_logic_addr) { __try { st = *reinterpret_cast<int*>(g_logic_addr + 0x274); } __except (EXCEPTION_EXECUTE_HANDLER) { st = -2; } }
    std::snprintf(b, sizeof(b), "REPLAY after Remove state274=%d", st); Log(b);
    if (st == 2) ExitByTags();
}

static int ReadTagCount(Address def) noexcept {
    int tc = -1;
    __try { tc = *reinterpret_cast<int*>(def + 0xA20 + 8); } __except (EXCEPTION_EXECUTE_HANDLER) { tc = -1; }
    return tc;
}

static void ANOMALY_CALL HookRemove(void* elem, void* ctx) noexcept {
    const bool block = g_block.load(std::memory_order_relaxed);
    const Address e = reinterpret_cast<Address>(elem);
    Address def = 0;
    float dur = 0.0f, rem = 0.0f;
    if (e) {
        def = *reinterpret_cast<Address*>(e + 0x18);
        dur = *reinterpret_cast<float*>(e + 0x68);
        rem = *reinterpret_cast<float*>(e + 0x2D8);
    }
    std::string dname;
    if (g_ctx && def) dname = Name(*g_ctx, def + g_ctx->layout.object_name);
    const bool is_rage = IsRageDef(def);
    if (ctx) {
        RememberCtx(reinterpret_cast<Address>(ctx));
        if (is_rage) {
            g_rage_ctx = reinterpret_cast<Address>(ctx);
            g_rage_elem = e;
            g_rage_def = def;
            g_rage_asc = *reinterpret_cast<Address*>(reinterpret_cast<std::uint8_t*>(ctx) + 0x108);
        }
    }
    // Allow the Q ultimate to remove/re-enter the RageMove buff while ON; normal
    // sprint-exit removals stay preserved/swallowed.
    const bool q_ultra = (GetAsyncKeyState('Q') & 0x8000) != 0;
    const bool preserve = block && is_rage && !q_ultra;
    const bool swallow = preserve; // keep the buff/GE/tag intact; replay full Remove on OFF
    if (preserve) {
        g_saved_elem = e;
        g_saved_ctx = reinterpret_cast<Address>(ctx);
        g_saved_valid = true;
        if (ctx) g_rage_asc = *reinterpret_cast<Address*>(reinterpret_cast<std::uint8_t*>(ctx) + 0x108);
        g_orphans = 1;
        g_preserved = true;
    }
    if (!g_always.load(std::memory_order_relaxed)) {
        std::uint8_t f2dc{}, f2dd{}, f2de{}, f2df{};
        if (e) {
            f2dc = *reinterpret_cast<std::uint8_t*>(e + 0x2DC);
            f2dd = *reinterpret_cast<std::uint8_t*>(e + 0x2DD);
            f2de = *reinterpret_cast<std::uint8_t*>(e + 0x2DE);
            f2df = *reinterpret_cast<std::uint8_t*>(e + 0x2DF);
        }
        char fb[320]{};
        std::snprintf(fb, sizeof(fb), "%llu OFF_REMOVE elem=0x%llX def=0x%llX name=%s dur=%.3f rem=%.3f flags=%02X%02X%02X%02X action=call",
            static_cast<unsigned long long>(GetTickCount64()), static_cast<unsigned long long>(e),
            static_cast<unsigned long long>(def), dname.c_str(), dur, rem,
            f2dc, f2dd, f2de, f2df);
        Flow(fb);
    }
    const unsigned n = (preserve ? g_rem_blocks : g_rem_logs).fetch_add(1, std::memory_order_relaxed);
    if (n < 24) {
        const unsigned long long now = static_cast<unsigned long long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
        char b[420]{};
        std::snprintf(b, sizeof(b), "%llu REMOVE elem=0x%llX block=%d def=0x%llX name=%s dur=%.3f rem=%.3f action=%s",
            now, static_cast<unsigned long long>(e), block ? 1 : 0,
            static_cast<unsigned long long>(def), dname.c_str(), dur, rem,
            preserve ? "PRESERVE_RAGE" : (is_rage ? "call_rage" : "call"));
        Log(b);
    }
    if (preserve) return; // swallow RageMove Remove while ON
    if (g_remove.tramp) {
        using RemoveFn = void (*)(void*, void*);
        reinterpret_cast<RemoveFn>(g_remove.tramp)(elem, ctx);
    }
}

static bool InstallDetour(Detour& d, Address target, const std::uint8_t* expect, std::size_t expect_n,
                          std::size_t stolen, void* hook, const char* tag) {
    const std::uint8_t* cur = reinterpret_cast<const std::uint8_t*>(target);
    if (std::memcmp(cur, expect, expect_n) != 0) {
        char b[128]{};
        std::snprintf(b, sizeof(b), "%s: prologue mismatch at %llX: %02X %02X %02X %02X %02X %02X", tag,
            static_cast<unsigned long long>(target), cur[0], cur[1], cur[2], cur[3], cur[4], cur[5]);
        Log(b);
        return false;
    }
    void* page = VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!page) { Log("detour alloc failed"); return false; }
    std::uint8_t* p = static_cast<std::uint8_t*>(page);
    std::memset(p, 0xCC, 0x100);
    std::memcpy(p, cur, stolen);
    p[stolen] = 0xFF; p[stolen + 1] = 0x25; p[stolen + 2] = p[stolen + 3] = p[stolen + 4] = p[stolen + 5] = 0;
    const std::uint64_t back = static_cast<std::uint64_t>(target + stolen);
    std::memcpy(p + stolen + 6, &back, 8);
    std::uint8_t patch[16]{};
    patch[0] = 0xFF; patch[1] = 0x25; patch[2] = patch[3] = patch[4] = patch[5] = 0;
    const std::uint64_t hook64 = reinterpret_cast<std::uintptr_t>(hook);
    std::memcpy(patch + 6, &hook64, 8);
    for (std::size_t i = 14; i < stolen; ++i) patch[i] = 0x90;
    DWORD op{};
    if (!VirtualProtect(const_cast<std::uint8_t*>(cur), stolen, PAGE_EXECUTE_READWRITE, &op)) {
        VirtualFree(page, 0, MEM_RELEASE); Log("detour protect failed"); return false;
    }
    std::memcpy(d.orig, cur, stolen);
    std::memcpy(const_cast<std::uint8_t*>(cur), patch, stolen);
    FlushInstructionCache(GetCurrentProcess(), cur, stolen);
    DWORD ig{};
    VirtualProtect(const_cast<std::uint8_t*>(cur), stolen, op, &ig);
    d.target = target; d.tramp = page; d.n = stolen; d.ok = true;
    char b[160]{};
    std::snprintf(b, sizeof(b), "%s installed at rva=%llX stolen=%zu", tag,
                  static_cast<unsigned long long>(target - reinterpret_cast<Address>(GetModuleHandleW(nullptr))), stolen);
    Log(b);
    return true;
}

static bool SafeBytesEqual(Address addr, const std::uint8_t* pat, std::size_t n) noexcept {
    __try { return std::memcmp(reinterpret_cast<const void*>(addr), pat, n) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static void InstallRemoveHook(Address base) {
    if (g_remove.ok) return;
    g_base = base;
    // UpdateTagMap old 50A37B0 +0xD0 = 50A3880
    const std::uint8_t utag_expect[24]{0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x74,0x24,0x10,
                                        0x55,0x57,0x41,0x54,0x41,0x56,0x41,0x57,0x48,0x8B,
                                        0xEC,0x48,0x83,0xEC};
    {
        if (SafeBytesEqual(base + 0x50A3880, utag_expect, sizeof(utag_expect))) {
            g_utag = base + 0x50A3880;
            Log("UpdateTagMap verified at 50A3880");
        } else {
            Log("UpdateTagMap mismatch at 50A3880");
        }
    }
    // tag-removal helper 5112A50 (old) +0xD0 = 5112B20 (new)
    const std::uint8_t tag_expect[20]{0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x6C,0x24,0x10,
                                       0x48,0x89,0x74,0x24,0x20,0x44,0x88,0x44,0x24,0x18};
    if (SafeBytesEqual(base + 0x5112B20, tag_expect, sizeof(tag_expect))) {
        g_tagrem = base + 0x5112B20;
        Log("tag-removal helper verified at 5112B20");
    } else {
        Log("tag-removal helper mismatch at 5112B20");
    }
    // old build 0x510E8E0 + stack-verified shift 0xD0 = 0x510E9B0
    // 40 55 57 48 81 EC B8 00 00 00 48 83 79 18 00 48 8B EA
    const std::uint8_t expect[18]{0x40,0x55,0x57,0x48,0x81,0xEC,0xB8,0x00,0x00,0x00,
                                  0x48,0x83,0x79,0x18,0x00,0x48,0x8B,0xEA};
    InstallDetour(g_remove, base + 0x510E9B0, expect, sizeof(expect), 15,
                  reinterpret_cast<void*>(&HookRemove), "buff remove hook");
}

static void Install(Address base, Address setter, Address handler) {
    const std::uint8_t patch[14]{0xFF,0x25,0x00,0x00,0x00,0x00};
    DWORD op{};
    if (!VirtualProtect(reinterpret_cast<void*>(setter), 14, PAGE_EXECUTE_READWRITE, &op)) {
        Log("setter protect failed"); return;
    }
    std::memcpy(g_setter_orig, reinterpret_cast<void*>(setter), 14);
    std::memcpy(reinterpret_cast<void*>(setter), patch, 6);
    const std::uint64_t hook = reinterpret_cast<std::uintptr_t>(&HookSetter);
    std::memcpy(reinterpret_cast<void*>(setter + 6), &hook, 8);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(setter), 14);
    DWORD ig{};
    VirtualProtect(reinterpret_cast<void*>(setter), 14, op, &ig);
    g_setter = reinterpret_cast<std::uint8_t*>(setter);
    g_handler = handler;
    g_setter_patched = true;
    g_tried = true;
    char b[160]{};
    std::snprintf(b, sizeof(b), "setter hook patched: setter_rva=%llX handler_rva=%llX",
                  static_cast<unsigned long long>(setter - base), static_cast<unsigned long long>(handler - base));
    Log(b);
    InstallRemoveHook(base);
}

// Locate the setter by AOB signature in the live HTGame image (survives restarts/build shifts):
//   33 C0 BA 02 00 00 00 45 85 C0 0F 4F C2 0F 9F C2 89 (81|87) 74 02 00 00 E9 rel32
// = xor eax,eax; mov edx,2; test r8d,r8d; cmovg eax,edx; setg dl; mov [rcx|rdi+0x274],eax; jmp handler
static void EnsureResolved(Context& c, Address /*logic*/) {
    if (g_setter_patched || g_tried) return;
    auto* base = reinterpret_cast<std::uint8_t*>(GetModuleHandleW(nullptr));
    if (!base) return;
    const Address base_addr = reinterpret_cast<Address>(base);
    std::uint32_t peoff{};
    if (!Read(c, base_addr + 0x3C, peoff) || peoff < 0x40 || peoff > 0x1000) return;
    std::uint32_t image_size{};
    if (!Read(c, base_addr + peoff + 0x50, image_size) || image_size < 0x1000 || image_size > 0x30000000) return;
    const size_t chunk = 1u << 20;
    std::vector<std::uint8_t> buf(chunk + 64);
    auto match_at = [](const std::uint8_t* p) -> bool {
        static const std::uint8_t pre[17]{0x33,0xC0,0xBA,0x02,0x00,0x00,0x00,0x45,0x85,0xC0,
                                          0x0F,0x4F,0xC2,0x0F,0x9F,0xC2,0x89};
        if (std::memcmp(p, pre, 17) != 0) return false;
        if (p[17] != 0x81 && p[17] != 0x87) return false;
        return p[18] == 0x74 && p[19] == 0x02 && p[20] == 0x00 && p[21] == 0x00 && p[22] == 0xE9;
    };
    for (Address off = 0x1000; off + 64 < image_size;) {
        const size_t want = static_cast<size_t>((image_size - off) < (chunk + 64) ? (image_size - off) : (chunk + 64));
        AnomalyMutableByteSpanV1 sp{buf.data(), want};
        if (!Succeeded(c.core->read_memory(c.core->user, base_addr + off, sp))) { off += chunk; continue; }
        for (size_t i = 0; i + 27 <= want; ++i) {
            if (!match_at(buf.data() + i)) continue;
            const Address site = base_addr + off + i;
            std::int32_t rel{};
            std::memcpy(&rel, buf.data() + i + 23, 4);
            const Address handler = site + 0x1B + static_cast<Address>(static_cast<std::intptr_t>(rel));
            if (handler <= base_addr || handler >= base_addr + image_size) continue;
            Install(base_addr, site, handler);
            return;
        }
        off += chunk;
    }
    g_tried = true;
    Log("resolver: setter AOB not found in image");
}

static void Restore() {
    if (g_remove.ok && g_remove.target) {
        DWORD op{};
        if (VirtualProtect(reinterpret_cast<void*>(g_remove.target), g_remove.n, PAGE_EXECUTE_READWRITE, &op)) {
            std::memcpy(reinterpret_cast<void*>(g_remove.target), g_remove.orig, g_remove.n);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(g_remove.target), g_remove.n);
            DWORD ig{};
            VirtualProtect(reinterpret_cast<void*>(g_remove.target), g_remove.n, op, &ig);
        }
        // Keep the trampoline page mapped: a thread may still be inside it.
        g_remove = Detour{};
    }
    if (g_setter_patched && g_setter) {
        DWORD op{};
        if (VirtualProtect(g_setter, 14, PAGE_EXECUTE_READWRITE, &op)) {
            std::memcpy(g_setter, g_setter_orig, 14);
            FlushInstructionCache(GetCurrentProcess(), g_setter, 14);
            DWORD ig{};
            VirtualProtect(g_setter, 14, op, &ig);
        }
    }
    g_setter_patched = false;
    g_setter = nullptr;
    g_handler = 0;
    g_tried = false;
}
} // namespace exit_hook

// ---------------- HUD ShowStrengthBar detour ----------------
// UHTUI_StrengthBar::ShowStrengthBar @ RVA 0x9DFC0B0, void(UHTUI_StrengthBar* this):
//   40 53 | 48 83 EC 50 | 80 B9 C8 0F 00 00 00 | 48 8B D9   (16 bytes, no rip-relative operands)
// Only the call whose `this` is the local player's bar widget is swallowed; any other caller
// (the second caller at 0x8CDB17A) and every other widget goes through the original code.
// Hide/Bind/NativeConstruct are untouched, so nothing the widget needs to be initialised is skipped.
namespace hud_hook {
static exit_hook::Detour g_show;
static std::atomic<Address> g_widget{0};
static std::atomic<unsigned> g_blocked{0};
static int g_state = 0; // 0 untried, 1 installed, -1 failed

static void ANOMALY_CALL HookShow(void* widget) noexcept {
    if (widget && reinterpret_cast<Address>(widget) == g_widget.load(std::memory_order_relaxed)) {
        g_blocked.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    using ShowFn = void (*)(void*);
    reinterpret_cast<ShowFn>(g_show.tramp)(widget);
}

void SetWidget(Address widget) noexcept { g_widget.store(widget, std::memory_order_relaxed); }
unsigned BlockedCount() noexcept { return g_blocked.load(std::memory_order_relaxed); }

int EnsureInstalled() {
    if (g_state) return g_state;
    const Address base = reinterpret_cast<Address>(GetModuleHandleW(nullptr));
    static const std::uint8_t expect[16]{0x40,0x53,0x48,0x83,0xEC,0x50,0x80,0xB9,
                                         0xC8,0x0F,0x00,0x00,0x00,0x48,0x8B,0xD9};
    g_state = exit_hook::InstallDetour(g_show, base + 0x9DFC0B0, expect, sizeof(expect), 16,
                                       reinterpret_cast<void*>(&HookShow), "hud show hook") ? 1 : -1;
    return g_state;
}

void Restore() {
    g_widget.store(0, std::memory_order_relaxed);
    if (g_show.ok && g_show.target) {
        DWORD op{};
        if (VirtualProtect(reinterpret_cast<void*>(g_show.target), g_show.n, PAGE_EXECUTE_READWRITE, &op)) {
            std::memcpy(reinterpret_cast<void*>(g_show.target), g_show.orig, g_show.n);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(g_show.target), g_show.n);
            DWORD ig{};
            VirtualProtect(reinterpret_cast<void*>(g_show.target), g_show.n, op, &ig);
        }
        // The trampoline page stays mapped: a thread may still be inside it.
        g_show = exit_hook::Detour{};
    }
    g_state = 0;
}
} // namespace hud_hook

// ---------------- passive capture (read-only) ----------------
namespace cap {
struct Flag { std::int32_t off{}; std::string name; };
static std::ofstream g_csv_file, g_flag_file;
static bool g_open = false;
static bool g_diag = false; // diagnostic csv/diff dumps; off by default (hundreds of MB of disk writes)
static std::uint64_t g_last_ms = 0;
static Address g_pawn_cls = 0, g_anim = 0, g_anim_cls = 0, g_logic = 0, g_cm = 0, g_cm_cls = 0, g_mesh_cls = 0;
static Address g_jump_cls = 0;
static std::int32_t g_jump_off = 0;
static std::int32_t g_mesh_off = 0, g_anim_off = 0, g_logic_arr_off = 0, g_cm_off = 0;
static std::vector<Flag> g_flags;
static std::vector<std::uint8_t> g_prev;
static std::vector<std::uint8_t> g_logic_prev;
static Address g_logic_prev_base = 0;
struct DiffState { std::vector<std::uint8_t> prev; Address base = 0; };
static DiffState g_d_logic, g_d_anim, g_d_cm, g_d_state, g_d_pawn_gait, g_d_pawn_sprint;

static void DoDiff(Context& c, const char* path, Address obj, std::size_t n, DiffState& d, std::uint64_t now) {
    if (!obj || n == 0) return;
    std::vector<std::uint8_t> buf(n);
    AnomalyMutableByteSpanV1 sp{buf.data(), n};
    if (!Succeeded(c.core->read_memory(c.core->user, obj, sp))) return;
    std::ofstream df(path, std::ios::out | std::ios::app);
    if (!df) return;
    if (d.base != obj) {
        if (d.base != 0) df << now << " OBJ_CHANGED 0x" << std::hex << d.base << " -> 0x" << obj << std::dec << "\n";
        d.prev.assign(buf.begin(), buf.end()); d.base = obj;
        return;
    }
    if (d.prev.size() != n) { d.prev.assign(buf.begin(), buf.end()); return; }
    for (std::size_t i = 0; i < n; ++i) {
        if (buf[i] == d.prev[i]) continue;
        char line[96]{};
        std::snprintf(line, sizeof(line), "%llu +0x%04llX %02X->%02X\n",
            static_cast<unsigned long long>(now), static_cast<unsigned long long>(i), d.prev[i], buf[i]);
        df << line;
    }
    d.prev.swap(buf);
}

static std::int32_t PropChain(const Context& c, Address cls, std::string_view name,
                              std::string_view ftype, std::int32_t size) {
    for (Address owner = cls; owner;) {
        Address field = Pointer(c, owner + c.layout.properties);
        for (unsigned n = 0; field && n < 4096; field = Pointer(c, field + c.layout.field_next), ++n) {
            if (Name(c, field + c.layout.field_name) != name) continue;
            const Address fc = Pointer(c, field + c.layout.field_class);
            std::int32_t dim{}, elem{}, off{};
            if (!fc || Name(c, fc + c.layout.field_class_name) != ftype) return 0;
            if (!Read(c, field + c.layout.array_dim, dim) || dim != 1) return 0;
            if (!Read(c, field + c.layout.element_size, elem) || elem != size) return 0;
            if (!Read(c, field + c.layout.property_offset, off) || off <= 0) return 0;
            return off;
        }
        owner = Pointer(c, owner + c.layout.super);
    }
    return 0;
}

static void BuildFlags(Context& c, Address cls) {
    g_flags.clear(); g_prev.clear();
    for (Address owner = cls; owner;) {
        const std::string on = Name(c, owner + c.layout.object_name);
        Address field = Pointer(c, owner + c.layout.properties);
        for (unsigned n = 0; field && n < 4096; field = Pointer(c, field + c.layout.field_next), ++n) {
            const Address fc = Pointer(c, field + c.layout.field_class);
            if (!fc) continue;
            const std::string tn = Name(c, fc + c.layout.field_class_name);
            if (tn != "BoolProperty" && tn != "ByteProperty" && tn != "EnumProperty") continue;
            std::int32_t off{}, dim{}, el{};
            Read(c, field + c.layout.property_offset, off);
            Read(c, field + c.layout.array_dim, dim);
            Read(c, field + c.layout.element_size, el);
            if (off <= 0 || dim != 1 || el != 1) continue;
            g_flags.push_back({off, on + "." + Name(c, field + c.layout.field_name)});
        }
        owner = Pointer(c, owner + c.layout.super);
    }
    g_prev.assign(g_flags.size(), 0);
}

static void Resolve(Context& c, Address pawn, Address pawn_class) {
    if (g_pawn_cls != pawn_class) {
        g_pawn_cls = pawn_class;
        g_mesh_off = PropChain(c, pawn_class, "Mesh", "ObjectProperty", sizeof(Address));
        g_cm_off = PropChain(c, pawn_class, "CharacterMovement", "ObjectProperty", sizeof(Address));
        g_logic_arr_off = PropChain(c, pawn_class, "CustomLogicObjList", "ArrayProperty", 16);
        g_logic = 0;
    }
    // Revalidate cached ShinkuLogicObj each resolve (respawn may free it).
    if (g_logic) {
        const Address lcls = Pointer(c, g_logic + c.layout.object_class);
        if (!lcls || Name(c, lcls + c.layout.object_name) != "ShinkuLogicObj") g_logic = 0;
    }
    // ShinkuLogicObj from CustomLogicObjList
    if (!g_logic && g_logic_arr_off > 0) {
        const Address data = Pointer(c, pawn + g_logic_arr_off);
        std::int32_t num{};
        if (data && Read(c, pawn + g_logic_arr_off + 8, num) && num > 0 && num <= 64) {
            for (int i = 0; i < num && i < 16; ++i) {
                const Address obj = Pointer(c, data + static_cast<Address>(i) * 8);
                const Address cls = obj ? Pointer(c, obj + c.layout.object_class) : 0;
                if (cls && Name(c, cls + c.layout.object_name) == "ShinkuLogicObj") { g_logic = obj; break; }
            }
        }
    }
    // CharacterMovement
    g_cm = g_cm_off > 0 ? Pointer(c, pawn + g_cm_off) : 0;
    if (g_cm) {
        const Address cm_cls = Pointer(c, g_cm + c.layout.object_class);
        if (cm_cls && cm_cls != g_jump_cls) {
            g_jump_cls = cm_cls;
            g_jump_off = PropChain(c, cm_cls, "JumpZVelocity", "FloatProperty", 4);
        }
    }
    // AnimInstance
    const Address mesh = g_mesh_off > 0 ? Pointer(c, pawn + g_mesh_off) : 0;
    const Address mesh_cls = mesh ? Pointer(c, mesh + c.layout.object_class) : 0;
    if (mesh_cls && g_mesh_cls != mesh_cls) {
        g_mesh_cls = mesh_cls;
        g_anim_off = PropChain(c, mesh_cls, "AnimScriptInstance", "ObjectProperty", sizeof(Address));
        g_anim = 0;
    }
    const Address anim = (g_anim_off > 0) ? Pointer(c, mesh + g_anim_off) : 0;
    if (anim && anim != g_anim) {
        g_anim = anim;
        g_anim_cls = Pointer(c, anim + c.layout.object_class);
        if (g_anim_cls) BuildFlags(c, g_anim_cls);
    }
}
} // namespace cap

namespace sprint {
static bool GameForeground() {
    static ULONGLONG last_tick = 0;
    static bool fg = false;
    const ULONGLONG n = GetTickCount64();
    if (n - last_tick > 100) {
        last_tick = n;
        DWORD pid = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        fg = (pid == GetCurrentProcessId());
    }
    return fg;
}
static bool ShiftDown() {
    if (!GameForeground()) return false;
    return ((GetAsyncKeyState(VK_LSHIFT) & 0x8000) != 0) || ((GetAsyncKeyState(VK_RSHIFT) & 0x8000) != 0);
}
struct Intent { bool active = false; std::uint64_t last_ms = 0; };
static bool Update(Intent& s, bool shift, bool press_move, std::uint64_t now) {
    if (shift && press_move) { s.active = true; s.last_ms = now; }
    else if (s.active && now - s.last_ms > 120) s.active = false;
    return s.active;
}
} // namespace sprint

namespace wp {
struct Hit { void* rip{}; float val{}; void* bt[8]{}; USHORT n{}; };
static Hit g_ring[64];
static std::atomic<unsigned> g_w{0};
static std::atomic<unsigned> g_ripped{0};
static volatile LONG g_installed = 0;
static void* g_veh = nullptr;
static DWORD g_game_tid = 0;
static Address g_base = 0;
static std::uint64_t g_seen[16]{};
static unsigned g_seen_n = 0;

static LONG CALLBACK Veh(PEXCEPTION_POINTERS ep) {
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
    if (!(ep->ContextRecord->Dr6 & 1)) return EXCEPTION_CONTINUE_SEARCH;
    const float val = *reinterpret_cast<float*>(ep->ContextRecord->Dr0);
    if (!(val > 1000.0f)) { ep->ContextRecord->Dr6 = 0; return EXCEPTION_CONTINUE_EXECUTION; }
    Hit& h = g_ring[g_w.fetch_add(1, std::memory_order_relaxed) & 63];
    h.rip = reinterpret_cast<void*>(ep->ContextRecord->Rip);
    h.val = val;
    h.n = RtlCaptureStackBackTrace(0, 8, h.bt, nullptr);
    ep->ContextRecord->Dr6 = 0;
    return EXCEPTION_CONTINUE_EXECUTION;
}

struct ArmArgs { DWORD tid; Address addr; };
static DWORD WINAPI Arm(LPVOID p) {
    auto* a = static_cast<ArmArgs*>(p);
    HANDLE th = OpenThread(THREAD_ALL_ACCESS, FALSE, a->tid);
    if (!th) return 1;
    SuspendThread(th);
    CONTEXT cx{}; cx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (GetThreadContext(th, &cx)) {
        cx.Dr0 = a->addr;
        cx.Dr7 = (cx.Dr7 & ~0xF0003ull) | 0x1ull | (1ull << 16) | (3ull << 18);
        SetThreadContext(th, &cx);
    }
    ResumeThread(th);
    CloseHandle(th);
    return 0;
}

static DWORD g_live_game_tid = 0;

struct ClearArgs { DWORD tid; };
static DWORD WINAPI ClearArm(LPVOID p) {
    auto* a = static_cast<ClearArgs*>(p);
    HANDLE th = OpenThread(THREAD_ALL_ACCESS, FALSE, a->tid);
    if (!th) return 1;
    SuspendThread(th);
    CONTEXT cx{}; cx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (GetThreadContext(th, &cx)) {
        cx.Dr0 = cx.Dr1 = cx.Dr2 = cx.Dr3 = cx.Dr6 = cx.Dr7 = 0;
        SetThreadContext(th, &cx);
    }
    ResumeThread(th);
    CloseHandle(th);
    return 0;
}

static void ClearDrAndVeh() {
    if (!g_veh && !g_installed) return;
    static ClearArgs args{};
    args.tid = g_live_game_tid ? g_live_game_tid : GetCurrentThreadId();
    HANDLE th = CreateThread(nullptr, 0, ClearArm, &args, 0, nullptr);
    if (th) { WaitForSingleObject(th, 1500); CloseHandle(th); }
    if (g_veh) { RemoveVectoredExceptionHandler(g_veh); g_veh = nullptr; }
    g_installed = 0;
    exit_hook::Log("WP cleared DR + VEH");
}

static void Install(Address cm_plus_648, Address base) {
    if (InterlockedExchange(&g_installed, 1)) return;
    g_base = base;
    g_game_tid = GetCurrentThreadId();
    g_veh = AddVectoredExceptionHandler(1, Veh);
    static ArmArgs args{};
    args.tid = g_game_tid; args.addr = cm_plus_648;
    HANDLE th = CreateThread(nullptr, 0, Arm, &args, 0, nullptr);
    if (th) CloseHandle(th);
    exit_hook::Log("WP install requested: DR0=cm+648 write len4");
}

static void Flush() {
    const unsigned w = g_w.load(std::memory_order_relaxed);
    while (g_ripped.load() < w) {
        const Hit& h = g_ring[g_ripped.fetch_add(1) & 63];
        const Address rip = reinterpret_cast<Address>(h.rip);
        bool seen = false;
        for (unsigned i = 0; i < g_seen_n; ++i) if (g_seen[i] == rip) { seen = true; break; }
        if (seen) continue;
        if (g_seen_n < 16) g_seen[g_seen_n++] = rip;
        char b[256]{};
        std::snprintf(b, sizeof(b), "WP rip=base+0x%llX val=%.1f depth=%u",
            static_cast<unsigned long long>(rip - g_base), h.val, (unsigned)h.n);
        exit_hook::Log(b);
        for (USHORT i = 0; i < h.n && i < 8; ++i) {
            std::snprintf(b, sizeof(b), "  WPbt[%u]=base+0x%llX", (unsigned)i,
                static_cast<unsigned long long>(reinterpret_cast<Address>(h.bt[i]) - g_base));
            exit_hook::Log(b);
        }
    }
}
} // namespace wp

namespace runclamp {
static std::atomic<bool> g_on{false};
static std::atomic<float> g_native{700.0f};
static std::atomic<float> g_last_in{0.0f};
static std::atomic<Address> g_active_cm{0};
static Address g_site = 0;
static bool g_installed = false;
static bool g_failed = false;

static void __fastcall Stub(char* cm, float v) noexcept {
    if (g_on.load(std::memory_order_relaxed) &&
        reinterpret_cast<Address>(cm) == g_active_cm.load(std::memory_order_relaxed)) {
        g_last_in.store(v, std::memory_order_relaxed);
        if (v > 900.0f) v = g_native.load(std::memory_order_relaxed);
    }
    *reinterpret_cast<float*>(cm + 0x288) = v;
}

static bool Install(Address base) {
    if (g_installed) return true;
    if (g_failed) return false;
    // new build = old 0x823CF9C (+0x10): F3 0F 11 89 88 02 00 00 C3 (store; ret)
    std::uint8_t* site = reinterpret_cast<std::uint8_t*>(base + 0x823CFAC);
    const std::uint8_t expect[9]{0xF3,0x0F,0x11,0x89,0x88,0x02,0x00,0x00,0xC3};
    const std::uint64_t h = reinterpret_cast<std::uintptr_t>(&Stub);
    // Hot reload: the previous instance already replaced the store with our jmp.
    // Repoint the qword slot (+9) to this instance's Stub instead of failing.
    if (site[0] == 0xFF && site[1] == 0x25 && site[2] == 0x03 && site[3] == 0 && site[4] == 0 && site[5] == 0 && site[8] == 0xC3) {
        DWORD op{};
        if (VirtualProtect(site + 9, 8, PAGE_EXECUTE_READWRITE, &op)) {
            std::memcpy(site + 9, &h, 8);
            FlushInstructionCache(GetCurrentProcess(), site + 9, 8);
            DWORD ig{};
            VirtualProtect(site + 9, 8, op, &ig);
            g_site = base + 0x823CFAC;
            g_installed = true;
            exit_hook::Log("runclamp: stub repointed after reload");
            return true;
        }
        exit_hook::Log("runclamp: repoint protect failed");
        return false;
    }
    if (std::memcmp(site, expect, 9) != 0) {
        char b[128]{};
        std::snprintf(b, sizeof(b), "runclamp: site bytes mismatch %02X %02X %02X %02X %02X %02X %02X %02X %02X",
            site[0],site[1],site[2],site[3],site[4],site[5],site[6],site[7],site[8]);
        exit_hook::Log(b);
        g_failed = true;
        return false;
    }
    std::uint8_t patch[17]{};
    // jmp qword ptr [rip+3] -> slot at +9 ; CC CC ; C3 (jbe target) ; stub qword
    patch[0]=0xFF; patch[1]=0x25; patch[2]=0x03; patch[3]=patch[4]=patch[5]=0;
    patch[6]=patch[7]=0xCC; patch[8]=0xC3;
    std::memcpy(patch + 9, &h, 8);
    DWORD op{};
    if (!VirtualProtect(site, 17, PAGE_EXECUTE_READWRITE, &op)) {
        exit_hook::Log("runclamp: protect failed"); return false;
    }
    std::memcpy(site, patch, 17);
    FlushInstructionCache(GetCurrentProcess(), site, 17);
    DWORD ig{};
    VirtualProtect(site, 17, op, &ig);
    g_site = base + 0x823CFAC;
    g_installed = true;
    exit_hook::Log("runclamp: store stub installed at 823CFAC");
    return true;
}

static void Restore() {
    const Address base = reinterpret_cast<Address>(GetModuleHandleW(nullptr));
    std::uint8_t* site = reinterpret_cast<std::uint8_t*>(base + 0x823CFAC);
    if (!site) return;
    if (!(site[0] == 0xFF && site[1] == 0x25 && site[2] == 0x03 && site[3] == 0 && site[4] == 0 && site[5] == 0 && site[8] == 0xC3)) {
        return; // not our patch
    }
    const std::uint8_t orig[17]{0xF3,0x0F,0x11,0x89,0x88,0x02,0x00,0x00,0xC3,
                                0xCC,0xCC,0xCC,0xCC,0xCC,0xCC,0xCC,0xCC};
    DWORD op{};
    if (VirtualProtect(site, 17, PAGE_EXECUTE_READWRITE, &op)) {
        std::memcpy(site, orig, 17);
        FlushInstructionCache(GetCurrentProcess(), site, 17);
        DWORD ig{};
        VirtualProtect(site, 17, op, &ig);
        exit_hook::Log("runclamp: restored original setter bytes");
    }
    g_installed = false;
    g_failed = false;
    g_site = 0;
}
} // namespace runclamp

void CaptureSample(Context& c, Address pawn, Address state, float current, float maximum) {
    wp::g_live_game_tid = GetCurrentThreadId();
    static bool s_prev_hold = false, s_prev_always = true, s_prev_intent = false;
    static float s_native_run = 700.0f;
    static std::uint64_t s_prev_ms = 0;
    static bool s_walk_mode = false;
    static bool s_ctrl_prev = false;
    static std::uint64_t s_off_clean_until = 0;
    static std::uint64_t s_off_exit_until = 0;

    exit_hook::g_ctx = &c;
    {
        // Strength proof line independent of the character's form (every 5 s).
        static std::uint64_t s_flow_ms = 0;
        const std::uint64_t t = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
        if (t - s_flow_ms > 5000) {
            s_flow_ms = t;
            char fb[160]{};
            std::snprintf(fb, sizeof(fb), "%llu FLOW str=%.1f/%.1f mode=%s hud_hides=%u hud_blocked=%u",
                static_cast<unsigned long long>(t), current, maximum,
                c.always_on.load(std::memory_order_relaxed) ? "ON" : "OFF", c.hud_hides, hud_hook::BlockedCount());
            exit_hook::Flow(fb);
        }
    }
    // Sprint guard for the exit hook: block only while in form 2 and actually
    // moving at sprint speed; stop/walk lets the original exit run.
    if (cap::g_anim && cap::g_logic) {
        float vl{};
        std::int32_t st{};
        if (Read(c, cap::g_anim + 15548, vl) && Read(c, cap::g_logic + 0x274, st)) {
            // MODE semantics (Antigravity design):
            //  OFF: only Shift-sprint is infinite. hold = intent || no-movement-input.
            //       Walking/normal-run (W pressed, no Shift) releases; the queued RageMove
            //       Remove is then replayed through the original function so native
            //       (Remove -> tag -> SetShinkuState(0)) exit executes.
            //  ON : Rage form is permanent (hold=true); when moving without Shift, clamp
            //       MaxWalkSpeed back to native run speed so normal W-run stays normal.
            const std::uint64_t now_guard = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count());
            const bool always = c.always_on.load(std::memory_order_relaxed);
            const bool in_form = (st == 2);
            std::uint8_t pm{};
            if (cap::g_anim) static_cast<void>(Read(c, cap::g_anim + 16704, pm));
            const bool press_move = pm != 0;
            const bool shift = sprint::ShiftDown();
            static sprint::Intent s_intent;
            const bool intent = sprint::Update(s_intent, shift, press_move, now_guard);
            const bool stopped_input = !press_move;
            bool hold = false;
            if (in_form) {
                if (always) hold = true;
                else hold = false; // OFF: fully native (no hooks/forces)
            }
            if (!in_form) exit_hook::g_pending.valid = false;
            if (cap::g_logic) exit_hook::g_logic_addr = cap::g_logic;
            const bool prev_hold = s_prev_hold;
            const bool prev_always = s_prev_always;
            const bool prev_intent = s_prev_intent;
            if (!in_form) exit_hook::g_preserved = false;
            if (prev_hold && !hold) s_off_clean_until = now_guard + 1500;
            if (prev_always && !always) s_off_exit_until = now_guard + 1500;
            s_prev_hold = hold; s_prev_always = always; s_prev_intent = intent;
            exit_hook::g_always.store(always, std::memory_order_relaxed);
            exit_hook::g_block.store(hold, std::memory_order_relaxed);
            // Q ultimate also enters 升腾之焰; when ON is permanently in-form, the game's
            // ultimate availability check fails. On a fresh Q press, leave the form for this
            // instant so the Q cast can run and re-enter the form; ON resumes permanently after.
            static bool s_q_prev = false;
            const bool q_now = (GetAsyncKeyState('Q') & 0x8000) != 0;
            if (always && in_form && q_now && !s_q_prev) {
                exit_hook::g_block.store(false, std::memory_order_relaxed);
                exit_hook::Log("Q_ULTRA_ESCAPE attempt");
                static_cast<void>(exit_hook::ExitByTags());
                // The first physical Q press was already rejected while state==2.
                // We are now state==0; synthesize a fresh Q key tap so the game sees
                // a new press with the ultimate condition available, entering 升腾之焰.
                keybd_event(static_cast<BYTE>('Q'), 0x10, KEYEVENTF_KEYUP, 0);
                keybd_event(static_cast<BYTE>('Q'), 0x10, 0, 0);
                exit_hook::Log("Q_ULTRA_REPRESS synthetic");
            }
            s_q_prev = q_now;
            // OFF: always remove tags/exit form when state274==2, even after reload or short ON cycle
            // where no RageMove Remove has been preserved yet.
            if (!always && in_form && exit_hook::ReadState274() == 2 &&
                (now_guard < s_off_exit_until || exit_hook::g_preserved || exit_hook::g_orphans)) {
                exit_hook::g_block.store(false, std::memory_order_relaxed);
                static unsigned s_off_attempts = 0;
                if (s_off_attempts++ < 8) exit_hook::Log("OFF_FORCE_EXIT attempt");
                static_cast<void>(exit_hook::ExitByTags());
            } else if (always) {
                // allow future OFF cycles to log again
            }
            if (!in_form && exit_hook::ReadState274() != 2) exit_hook::g_preserved = false;
            // OFF residual fix: state0 outside form must not keep RageMove sprint speed/gait.
            if (!always && !in_form && cap::g_cm && now_guard < s_off_clean_until) {
                float mw{};
                if (Read(c, cap::g_cm + 648, mw) && mw > 900.0f) {
                    static std::uint64_t s_last_fix_ms = 0;
                    const std::uint64_t fnow = static_cast<std::uint64_t>(
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count());
                    if (fnow - s_last_fix_ms > 200) {
                        s_last_fix_ms = fnow;
                        char ob[160]{};
                        std::snprintf(ob, sizeof(ob), "OFF_SPEED_RESET mw=%.1f->700", mw);
                        exit_hook::Log(ob);
                    }
                    static_cast<void>(Write(c, cap::g_cm + 648, 700.0f));
                    std::uint8_t b{};
                    if (Read(c, pawn + 8490, b) && b != 2) static_cast<void>(Write(c, pawn + 8490, static_cast<std::uint8_t>(2)));
                    if (Read(c, pawn + 8489, b) && b != 2) static_cast<void>(Write(c, pawn + 8489, static_cast<std::uint8_t>(2)));
                    if (cap::g_anim) {
                        if (Read(c, cap::g_anim + 16452, b) && b != 2) static_cast<void>(Write(c, cap::g_anim + 16452, static_cast<std::uint8_t>(2)));
                        if (Read(c, cap::g_anim + 16453, b) && b != 2) static_cast<void>(Write(c, cap::g_anim + 16453, static_cast<std::uint8_t>(2)));
                    }
                }
            }
            if (!always) {
                static int l_st = -99, l_gait = -99, l_al = -1, l_ag = -1, l_aal = -1, l_aev = -1;
                static std::uint64_t l_flow_ms = 0;
                std::uint8_t pg{}, pa{}, ag{}, aal{}, aev{};
                float mw = -1.0f, mws = -1.0f;
                if (cap::g_cm) static_cast<void>(Read(c, cap::g_cm + 648, mw));
                if (cap::g_anim) {
                    static_cast<void>(Read(c, cap::g_anim + 15556, mws));
                    static_cast<void>(Read(c, cap::g_anim + 16452, ag));
                    static_cast<void>(Read(c, cap::g_anim + 16453, aal));
                    static_cast<void>(Read(c, cap::g_anim + 15905, aev));
                }
                static_cast<void>(Read(c, pawn + 8490, pg));
                static_cast<void>(Read(c, pawn + 8489, pa));
                const bool changed = (st != l_st || pg != l_gait || pa != l_al || ag != l_ag || aal != l_aal || aev != l_aev);
                if (changed || now_guard - l_flow_ms > 500) {
                    l_st = st; l_gait = pg; l_al = pa; l_ag = ag; l_aal = aal; l_aev = aev; l_flow_ms = now_guard;
                    char fb[320]{};
                    std::snprintf(fb, sizeof(fb),
                        "%llu FLOW st=%d gait=%d allowed=%d aGait=%d aAllowed=%d aEvade=%d vl=%.1f mws=%.0f cm=%.0f pm=%d shift=%d intent=%d str=%.1f/%.1f",
                        now_guard, st, (int)pg, (int)pa, (int)ag, (int)aal, (int)aev,
                        vl, mws, mw, press_move ? 1 : 0, shift ? 1 : 0, intent ? 1 : 0, current, maximum);
                    exit_hook::Flow(fb);
                }
            }
            // Sample native run MaxWalkSpeed (no form, moving, not sprint).
            runclamp::g_native.store(s_native_run, std::memory_order_relaxed);
            // Ctrl toggles native walk/run mode; track it so ON normal movement preserves it.
            const bool ctrl_now = ((GetAsyncKeyState(VK_LCONTROL) | GetAsyncKeyState(VK_RCONTROL)) & 0x8000) != 0;
            if (ctrl_now && !s_ctrl_prev) {
                s_walk_mode = !s_walk_mode;
                exit_hook::Log(s_walk_mode ? "WALK_MODE -> slow walk (90)" : "WALK_MODE -> run (700)");
            }
            s_ctrl_prev = ctrl_now;
            const bool normal_run = always && in_form && press_move && !intent;
            runclamp::g_active_cm.store(cap::g_cm, std::memory_order_relaxed);
            // Re-sample walk/run mode only at OFF->ON or entering form (never during normal ticks).
            static bool s_prev_inform = false;
            if ((!s_prev_always && always) || (!s_prev_inform && in_form)) {
                if (cap::g_cm) {
                    float mw{};
                    if (Read(c, cap::g_cm + 648, mw)) {
                        if (mw > 40.0f && mw < 200.0f) s_walk_mode = true;
                        else if (mw >= 600.0f && mw < 900.0f) s_walk_mode = false;
                    }
                }
            }
            s_prev_inform = in_form;
            const float run_value = s_walk_mode ? 90.0f : s_native_run;
            runclamp::g_on.store(normal_run, std::memory_order_relaxed);
            runclamp::g_native.store(run_value, std::memory_order_relaxed);
            if (normal_run) {
                // ON + W without Shift: only clamp buff speeds >900; native 470/700 pass through.
                if (cap::g_cm) {
                    float mw{};
                    if (Read(c, cap::g_cm + 648, mw) && mw != run_value)
                        static_cast<void>(Write(c, cap::g_cm + 648, run_value));
                }
                std::uint8_t gt = s_walk_mode ? 1 : 2;
                std::uint8_t b{};
                if (Read(c, pawn + 8490, b) && b != gt) static_cast<void>(Write(c, pawn + 8490, gt));
                if (Read(c, pawn + 8489, b) && b != gt) static_cast<void>(Write(c, pawn + 8489, gt));
                if (cap::g_anim) {
                    if (Read(c, cap::g_anim + 16452, b) && b != gt)
                        static_cast<void>(Write(c, cap::g_anim + 16452, gt));
                    if (Read(c, cap::g_anim + 16453, b) && b != gt)
                        static_cast<void>(Write(c, cap::g_anim + 16453, gt));
                }
            }
            s_prev_ms = now_guard;
            static std::uint64_t last_log_ms = 0;
            if (hold != prev_hold || always != prev_always || intent != prev_intent) {
                if (now_guard - last_log_ms > 100) {
                    last_log_ms = now_guard;
                    char lb[240]{};
                    std::snprintf(lb, sizeof(lb),
                        "%llu MODE hold=%d always=%d inForm=%d vl=%.1f pm=%d shift=%d intent=%d pending=%d",
                        now_guard, hold ? 1 : 0, always ? 1 : 0, in_form ? 1 : 0, vl,
                        press_move ? 1 : 0, shift ? 1 : 0, intent ? 1 : 0,
                        exit_hook::g_pending.valid ? 1 : 0);
                    exit_hook::Log(lb);
                }
            }
        }
    } else {
        exit_hook::g_block.store(false, std::memory_order_relaxed);
        exit_hook::g_logic_addr = 0;
        runclamp::g_on.store(false, std::memory_order_relaxed);
        runclamp::g_active_cm.store(0, std::memory_order_relaxed);
    }
    if (cap::g_cm && cap::g_jump_off && cap::g_logic) {
        static float s_jz_base = 3698.0f;
        static bool s_jz_prev_form = false, s_jz_first = true;
        float jznow = 0.0f;
        if (Read(c, cap::g_cm + cap::g_jump_off, jznow)) {
            int st_r = -1;
            static_cast<void>(Read(c, cap::g_logic + 0x274, st_r));
            const bool form = (st_r == 2);
            bool restore_now = (s_jz_prev_form && !form);
            if (s_jz_first) { s_jz_first = false; if (!form) restore_now = true; }
            s_jz_prev_form = form;
            if (restore_now && (jznow > s_jz_base + 0.5f || jznow < s_jz_base - 0.5f))
                static_cast<void>(Write(c, cap::g_cm + cap::g_jump_off, s_jz_base));
            const bool always_now = c.always_on.load(std::memory_order_relaxed);
            if (always_now && form && jznow < 3000.0f)
                static_cast<void>(Write(c, cap::g_cm + cap::g_jump_off, 4300.0f));
            if (!always_now && !form && (jznow > s_jz_base + 0.5f || jznow < s_jz_base - 0.5f))
                static_cast<void>(Write(c, cap::g_cm + cap::g_jump_off, s_jz_base));
        }
    }
    if (cap::g_cm && cap::g_jump_off) {
        static std::uint64_t s_last_jump_ms = 0;
        const std::uint64_t jn = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
        if (jn - s_last_jump_ms > 500) {
            s_last_jump_ms = jn;
            float jz = -1.0f;
            if (Read(c, cap::g_cm + cap::g_jump_off, jz)) {
                int stj = -1;
                if (cap::g_logic) static_cast<void>(Read(c, cap::g_logic + 0x274, stj));
                char jb[200]{};
                std::snprintf(jb, sizeof(jb), "%llu JUMP st=%d inForm=%d always=%d jz=%.2f jumpOff=%d orphans=%u preserved=%d",
                    static_cast<unsigned long long>(jn), stj, stj == 2 ? 1 : 0,
                    exit_hook::g_always.load(std::memory_order_relaxed) ? 1 : 0, jz, cap::g_jump_off,
                    exit_hook::g_orphans, exit_hook::g_preserved ? 1 : 0);
                exit_hook::Flow(jb);
            }
        }
    }
    if (cap::g_cm && !runclamp::g_installed) {
        runclamp::Install(reinterpret_cast<Address>(GetModuleHandleW(nullptr)));
    }
    if (cap::g_logic) exit_hook::EnsureResolved(c, cap::g_logic);
    std::uint64_t now = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    if (cap::g_last_ms && now - cap::g_last_ms < 50) return;
    cap::g_last_ms = now;
    try {
        const Address pawn_class = Pointer(c, pawn + c.layout.object_class);
        cap::Resolve(c, pawn, pawn_class);
        if (cap::g_logic) exit_hook::EnsureResolved(c, cap::g_logic);
        if (!cap::g_diag) return;
        if (!cap::g_open) {
            cap::g_csv_file.open("C:/godmode_pr/shinku_trace.csv", std::ios::out | std::ios::trunc);
            cap::g_flag_file.open("C:/godmode_pr/shinku_flags.log", std::ios::out | std::ios::trunc);
            if (!cap::g_csv_file) return;
            cap::g_open = true;
            cap::g_csv_file << "t_ms,pawn_class,state274,str_cur,str_max,qrage,echarge,gait,allowed,animEvade,animGait,animAllowed,vl,v2,mws,mss,w2r,lms,cmMaxWalk,cmMode\n";
        }
        const std::string pname = Name(c, pawn_class + c.layout.object_name);
        std::int32_t st{};
        float qr{}, ec{};
        if (cap::g_logic) {
            Read(c, cap::g_logic + 0x274, st);
            Read(c, cap::g_logic + 0x240, qr);
            Read(c, cap::g_logic + 0x244, ec);
        }
        std::uint8_t gait{}, allowed{}, aev{}, ag{}, aga{};
        Read(c, pawn + 8490, gait);
        Read(c, pawn + 8489, allowed);
        if (cap::g_anim) {
            Read(c, cap::g_anim + 15905, aev);
            Read(c, cap::g_anim + 16452, ag);
            Read(c, cap::g_anim + 16453, aga);
        }
        float vl{}, v2{}, mws{}, mss{}, w2r{}, lms{};
        if (cap::g_anim) {
            Read(c, cap::g_anim + 15548, vl);
            Read(c, cap::g_anim + 15552, v2);
            Read(c, cap::g_anim + 15556, mws);
            Read(c, cap::g_anim + 15560, mss);
            Read(c, cap::g_anim + 15564, lms);
            Read(c, cap::g_anim + 15680, w2r);
        }
        float cm_max{};
        std::uint8_t cm_mode{};
        if (cap::g_cm) {
            Read(c, cap::g_cm + 648, cm_max);
            Read(c, cap::g_cm + 577, cm_mode);
        }
        std::ostringstream os;
        os << now << ',' << pname << ',' << st << ',' << current << ',' << maximum << ',' << qr << ',' << ec
           << ',' << (int)gait << ',' << (int)allowed << ',' << (int)aev << ',' << (int)ag << ',' << (int)aga
           << ',' << vl << ',' << v2 << ',' << mws << ',' << mss << ',' << w2r << ',' << lms
           << ',' << cm_max << ',' << (int)cm_mode << '\n';
        cap::g_csv_file << os.str();
        cap::g_csv_file.flush();
        if (cap::g_anim && !cap::g_flags.empty()) {
            for (std::size_t i = 0; i < cap::g_flags.size(); ++i) {
                std::uint8_t v{};
                if (!Read(c, cap::g_anim + cap::g_flags[i].off, v)) continue;
                if (cap::g_last_ms == 0 || v != cap::g_prev[i]) {
                    if (cap::g_prev[i] != v) {
                        cap::g_flag_file << now << ' ' << cap::g_flags[i].name << '=' << (int)v << '\n';
                    }
                    cap::g_prev[i] = v;
                }
            }
        }
        // Broad per-region byte diffs around the timed animation switch:
        // ShinkuLogicObj 0x800, AnimInstance 0x4E00, CharacterMovement 0x800.
        cap::DoDiff(c, "C:/godmode_pr/shinku_logic_diff.log", cap::g_logic, 0x800, cap::g_d_logic, now);
        if (cap::g_anim) cap::DoDiff(c, "C:/godmode_pr/shinku_anim_diff.log", cap::g_anim, 0x4E00, cap::g_d_anim, now);
        if (cap::g_cm) cap::DoDiff(c, "C:/godmode_pr/shinku_cm_diff.log", cap::g_cm, 0x800, cap::g_d_cm, now);
        cap::DoDiff(c, "C:/godmode_pr/shinku_state_diff.log", state, 0x6800, cap::g_d_state, now);
        cap::DoDiff(c, "C:/godmode_pr/shinku_paingait_diff.log", pawn + 0x63E0, 0x100, cap::g_d_pawn_gait, now);
        cap::DoDiff(c, "C:/godmode_pr/shinku_pawnsprint_diff.log", pawn + 0x8480, 0x80, cap::g_d_pawn_sprint, now);
    } catch (...) {
    }
}

void ANOMALY_CALL Update(void* raw, double) noexcept {
    if (!raw) return;
    auto& c = *static_cast<Context*>(raw);
    if (exit_hook::g_stop_exit_req.exchange(false, std::memory_order_acq_rel)) {
        exit_hook::g_block.store(false, std::memory_order_relaxed);
        if (exit_hook::g_orphans) exit_hook::ExitByTags();
        exit_hook::g_stop_exit_done.store(true, std::memory_order_release);
    }
    exit_hook::g_block.store(false, std::memory_order_relaxed);
    if (!c.running.load(std::memory_order_acquire)) return;
    try {
        if (!c.update_reported) {
            c.update_reported = true;
            Report(c, "status.updating", "Stamina Game updates started", ANOMALY_STATUS_V1_OK);
        }
        Refill(c);
    } catch (...) {
        try { Warn(c); } catch (...) {}
    }
}

AnomalyStatusV1 ANOMALY_CALL Load(const AnomalyHostApiV1* api, void** output) noexcept {
    if (!api || !output) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    *output = nullptr;
    try {
        auto c = std::make_unique<Context>(api);
        const Host host(api);
        c->core = Service<AnomalyCoreServiceV1>(host, ANOMALY_CORE_SERVICE_V1_ID);
        c->names = Service<AnomalyUe5NamesServiceV1>(host, ANOMALY_UE5_NAMES_SERVICE_V1_ID);
        c->objects = Service<AnomalyUe5ObjectsServiceV1>(host, ANOMALY_UE5_OBJECTS_SERVICE_V1_ID);
        c->events = Service<AnomalyUe5ProcessEventServiceV1>(host, ANOMALY_UE5_PROCESS_EVENT_SERVICE_V1_ID);
        c->player = Service<AnomalyNtePlayerServiceV1>(host, ANOMALY_NTE_PLAYER_SERVICE_V1_ID);
        if (!c->core || !c->core->read_memory || !c->core->write_memory || !c->core->log ||
            !c->names || !c->names->resolve_utf8 || !c->objects || !c->objects->find_exact || !c->objects->snapshot_at ||
            !c->events || !c->events->invoke || !c->player || !c->player->get_object_handles)
            return {ANOMALY_STATUS_V1_UNAVAILABLE};
        auto profile = LoadProfile(host, "compatibility.profile.json",
            {"nte", "HTGame.exe", ".text", "infinite-stamina-v1"});
        if (!profile) return {ANOMALY_STATUS_V1_UNAVAILABLE};
        c->layout = ParseLayout(profile.value());
        *output = c.release();
        return Ok();
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED}; }
}

AnomalyStatusV1 ANOMALY_CALL Start(void* raw) noexcept {
    if (!raw) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    auto& c = *static_cast<Context*>(raw);
    c.get_pawn = {};
    c.pawn_fields = {};
    c.strength_fields = {};
    c.last_status = {};
    c.update_reported = false;
    c.eff_count = 0; c.eff_pawn = 0; c.eff_state = 0;
    c.eff_found_logged = c.eff_missing_logged = false;
    c.hud_pawn_class = c.hud_ctrl_class = c.hud_comp_class = c.hud_widget_class = 0;
    c.hud_ctrl_off = c.hud_comp_off = c.hud_widget_off = c.hud_vis_off = 0;
    c.hud_set_vis = {};
    c.hud_last_widget = 0;
    c.hud_lookup_failed = c.hud_ok_logged = c.hud_hook_logged = c.hud_collapsed = false;
    c.hud_hides = 0; c.hud_last_ms = c.hud_lookup_retry_ms = c.stat_ms = 0;
    g_nd_applied = false; g_nd_site = nullptr; g_nd_failed = false;
    exit_hook::g_pending = exit_hook::PendingRemove{};
    exit_hook::g_preserved = false;
    exit_hook::g_orphans = 0;
    exit_hook::g_saved_valid = false;
    exit_hook::g_rage_asc = 0;
    exit_hook::g_stop_exit_req.store(false, std::memory_order_relaxed);
    exit_hook::g_stop_exit_done.store(false, std::memory_order_relaxed);
    exit_hook::g_always.store(c.always_on.load(std::memory_order_relaxed), std::memory_order_relaxed);
    exit_hook::g_block.store(false, std::memory_order_relaxed);
    c.running.store(true, std::memory_order_release);
    return Ok();
}

AnomalyStatusV1 ANOMALY_CALL Stop(void* raw, std::uint32_t) noexcept {
    if (!raw) return Ok();
    auto& c = *static_cast<Context*>(raw);
    c.running.store(false, std::memory_order_release);
    exit_hook::g_block.store(false, std::memory_order_relaxed);
    exit_hook::g_always.store(false, std::memory_order_relaxed);
    exit_hook::g_pending.valid = false;
    exit_hook::g_block.store(false, std::memory_order_relaxed);
    exit_hook::g_ctx = nullptr;
    exit_hook::g_logic_addr = 0;
    runclamp::g_on.store(false, std::memory_order_relaxed);
    if (cap::g_logic && cap::g_cm && cap::g_jump_off)
        static_cast<void>(Write(c, cap::g_cm + cap::g_jump_off, 3698.0f));
    if (exit_hook::g_orphans) {
        exit_hook::g_stop_exit_done.store(false, std::memory_order_release);
        exit_hook::g_stop_exit_req.store(true, std::memory_order_release);
        for (int i = 0; i < 100 && !exit_hook::g_stop_exit_done.load(std::memory_order_acquire); ++i) Sleep(5);
    }
    runclamp::Restore();
    wp::ClearDrAndVeh();
    hud_hook::Restore();
    exit_hook::Restore();
    RestoreEfficiency(c);
    RestoreNoDrainPatch(c);
    // Stopping ends the refill. Restoring an old stamina value would undo
    // legitimate regeneration; there are no persistent game changes to undo.
    return Ok();
}

void ANOMALY_CALL Unload(void* raw) noexcept {
    exit_hook::g_block.store(false, std::memory_order_relaxed);
    exit_hook::g_ctx = nullptr;
    exit_hook::g_logic_addr = 0;
    if (exit_hook::g_orphans) {
        exit_hook::g_stop_exit_done.store(false, std::memory_order_release);
        exit_hook::g_stop_exit_req.store(true, std::memory_order_release);
        for (int i = 0; i < 100 && !exit_hook::g_stop_exit_done.load(std::memory_order_acquire); ++i) Sleep(5);
    }
    runclamp::Restore();
    wp::ClearDrAndVeh();
    hud_hook::Restore();
    exit_hook::Restore();
    if (raw) {
        auto& c = *static_cast<Context*>(raw);
        RestoreEfficiency(c);
        RestoreNoDrainPatch(c);
    }
    delete static_cast<Context*>(raw);
}
void ANOMALY_CALL Draw(void* raw, const AnomalyUiServiceV1* ui) noexcept {
    auto* c = static_cast<Context*>(raw);
    if (!c || !ui) return;
    if (!c->running.load(std::memory_order_acquire)) return;
    if (!ui->begin_window || !ui->end_window) return;
    c->ui_check = c->always_on.load(std::memory_order_acquire) ? 1 : 0;
    const int visible = ui->begin_window(ui->user, StringView("无限耐力"), &c->ui_open, 0u);
    if (visible) {
        if (ui->checkbox) {
            if (ui->checkbox(ui->user, StringView("真红常驻升腾之焰和无限冲刺"), &c->ui_check))
                c->always_on.store(c->ui_check != 0, std::memory_order_release);
        }
    }
    ui->end_window(ui->user);
}

} // namespace infinite_stamina

ANOMALY_SDK_EXPORT AnomalyStatusV1 ANOMALY_CALL AnomalyPluginEntryV1(AnomalyPluginDescriptorV1* out) noexcept {
    using namespace infinite_stamina;
    if (!out || out->struct_size < sizeof(*out)) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    *out = {sizeof(*out), ANOMALY_PLUGIN_API_V1_MAJOR, ANOMALY_PLUGIN_API_V1_MINOR,
        StringView("nekoniko.infinite-stamina"), StringView("无限耐力"), StringView("NEKONIKO"),
        StringView("1.4.6"), Load, Start, Stop, Unload, Update, Draw, nullptr};
    return Ok();
}