#include "pose_hook.hpp"

#include "win/pose_hook.hpp"
#include "core/registry.hpp"
#include "core/resolver.hpp"
#include "core/xform.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace anomaly_uuepbs::hook_bridge {
namespace {
std::atomic<const AnomalyCoreServiceV1*> g_core{nullptr};
std::atomic<const AnomalyHookServiceV1*> g_hook{nullptr};
std::atomic<std::uint32_t> g_preferred_buffers{0x628u};
std::atomic<std::uint32_t> g_editable_index{0u};
std::atomic<std::uint32_t> g_force_update_offset{2042u};
std::atomic<std::uint8_t> g_force_update_bit{6u};
std::atomic<std::uint64_t> g_call_counter{0};
std::atomic<std::uint64_t> g_write_counter{0};

void safe_or_bit_u8(std::uintptr_t addr, std::uint8_t mask) noexcept {
    __try {
        auto* p = reinterpret_cast<volatile std::uint8_t*>(addr);
        *p = static_cast<std::uint8_t>(*p | mask);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
}  // namespace

void bind_services(const AnomalyCoreServiceV1* core, const AnomalyHookServiceV1* hook) noexcept {
    g_core.store(core, std::memory_order_release);
    g_hook.store(hook, std::memory_order_release);
}

void unbind_services() noexcept {
    g_hook.store(nullptr, std::memory_order_release);
    g_core.store(nullptr, std::memory_order_release);
}

std::uint64_t total_calls() noexcept {
    return g_call_counter.load(std::memory_order_relaxed);
}

std::uint32_t preferred_buffers_offset() noexcept {
    return g_preferred_buffers.load(std::memory_order_relaxed);
}

void set_preferred_buffers_offset(const std::uint32_t offset) noexcept {
    g_preferred_buffers.store(offset, std::memory_order_relaxed);
}

void set_force_update_field(const std::uint32_t offset, const std::uint8_t bit) noexcept {
    g_force_update_offset.store(offset, std::memory_order_relaxed);
    g_force_update_bit.store(bit, std::memory_order_relaxed);
}

std::uint32_t editable_index_offset() noexcept {
    return g_editable_index.load(std::memory_order_relaxed);
}

void mark_mesh_dirty(const std::uintptr_t component) noexcept {
    const std::uint32_t off = g_force_update_offset.load(std::memory_order_relaxed);
    const std::uint8_t bit = g_force_update_bit.load(std::memory_order_relaxed);
    if (component == 0 || off == 0 || bit >= 8) return;
    safe_or_bit_u8(component + off, static_cast<std::uint8_t>(1u << bit));
}

std::uint64_t total_writes() noexcept {
    return g_write_counter.load(std::memory_order_relaxed);
}

void note_write() noexcept {
    g_write_counter.fetch_add(1, std::memory_order_relaxed);
}
}  // namespace anomaly_uuepbs::hook_bridge

namespace uuepbs::hook {
namespace {

using FinalizeFn = void(__fastcall*)(void*);
using Clock = std::chrono::steady_clock;

struct RegionMemo {
    uintptr_t lo{};
    uintptr_t hi{};
    ULONGLONG stamp{};
};
thread_local RegionMemo t_region{};
constexpr ULONGLONG kRegionMemoMs = 200;

bool region_ok(const MEMORY_BASIC_INFORMATION& mbi) noexcept {
    const DWORD prot = mbi.Protect & 0xFF;
    return mbi.State == MEM_COMMIT && prot != PAGE_NOACCESS && !(mbi.Protect & PAGE_GUARD);
}

bool readable_win32(uintptr_t address, size_t size) noexcept {
    uintptr_t at = address;
    const uintptr_t stop = address + size;
    if (address == 0 || stop < address) return false;
    const ULONGLONG now = GetTickCount64();
    if (address >= t_region.lo && stop <= t_region.hi && now - t_region.stamp < kRegionMemoMs) {
        return true;
    }
    while (at < stop) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(reinterpret_cast<const void*>(at), &mbi, sizeof(mbi)) || !region_ok(mbi)) {
            return false;
        }
        const uintptr_t lo = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t hi = lo + mbi.RegionSize;
        if (at == address && stop <= hi) {
            t_region = {lo, hi, now};
        }
        at = hi;
    }
    return true;
}

bool guarded_copy(uintptr_t address, void* out, size_t size) noexcept {
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(address), size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct CodeRanges {
    HMODULE module{};
    uintptr_t base{};
    std::vector<std::pair<uintptr_t, uintptr_t>> ranges;

    bool contains(uintptr_t p) const noexcept {
        for (const auto& r : ranges) {
            if (p >= r.first && p < r.second) return true;
        }
        return false;
    }
};

CodeRanges code_of_module_at(uintptr_t address) {
    CodeRanges c;
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(address), &mod) ||
        !mod) {
        return c;
    }
    const auto base = reinterpret_cast<uintptr_t>(mod);
    IMAGE_DOS_HEADER dos{};
    if (!safe_read(base, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE) {
        return c;
    }
    IMAGE_NT_HEADERS64 nt{};
    if (!safe_read(base + static_cast<uintptr_t>(dos.e_lfanew), &nt, sizeof(nt)) ||
        nt.Signature != IMAGE_NT_SIGNATURE) {
        return c;
    }
    const uintptr_t sec_base = base + static_cast<uintptr_t>(dos.e_lfanew) +
                               offsetof(IMAGE_NT_HEADERS64, OptionalHeader) +
                               nt.FileHeader.SizeOfOptionalHeader;
    for (WORD i = 0; i < nt.FileHeader.NumberOfSections; ++i) {
        IMAGE_SECTION_HEADER sec{};
        if (!safe_read(sec_base + static_cast<uintptr_t>(i) * sizeof(sec), &sec, sizeof(sec))) {
            break;
        }
        if (sec.Characteristics & IMAGE_SCN_MEM_EXECUTE) {
            const uintptr_t start = base + sec.VirtualAddress;
            c.ranges.emplace_back(start, start + std::max<DWORD>(sec.Misc.VirtualSize, sec.SizeOfRawData));
        }
    }
    c.module = mod;
    c.base = base;
    return c;
}

class LiveMemory final : public MemoryView {
  public:
    explicit LiveMemory(CodeRanges code) : m_code(std::move(code)) {}
    bool read(uintptr_t address, void* out, size_t size) const override {
        return safe_read(address, out, size);
    }
    bool is_code(uintptr_t address) const override { return m_code.contains(address); }
    const CodeRanges& code() const { return m_code; }

  private:
    CodeRanges m_code;
};

struct Choice {
    int slot{-1};
    uintptr_t function{0};
    PoseLayout layout{};
    uint32_t editable_index{0};
    std::string how;
};

// Managed function hooks via AnomalyHookServiceV1 (ANOMALY_HOOK_V1_FUNCTION).
// Never modifies .rdata vtables and never touches RenderPose.Update (BetterPose coexistence).
constexpr size_t kMaxFnHooks = 8;

struct HookSlot {
    std::atomic<uintptr_t> target{0};
    std::atomic<uintptr_t> original{0};
    std::atomic<bool> active{false};
    AnomalyGenerationHandleV1 handle{};
};

std::array<HookSlot, kMaxFnHooks> g_slots{};
std::mutex g_lock;
Choice g_choice{};
std::vector<Choice> g_spares;
std::set<int> g_rejected;
std::set<uintptr_t> g_hooked_vtables;
uintptr_t g_module_base{0};
Clock::time_point g_installed_at{};
bool g_confirmed{false};
bool g_warned_idle{false};

struct Override {
    int slot{-1};
    uint32_t buffers{};
    uint32_t read{};
} g_override;

std::mutex g_cache_lock;
std::map<uintptr_t, std::vector<FinalizeCandidate>> g_candidate_cache;

template <size_t Index>
void __fastcall finalize_detour_slot(void* self) noexcept {
    const auto* api = anomaly_uuepbs::hook_bridge::g_hook.load(std::memory_order_acquire);
    const uintptr_t orig_addr = g_slots[Index].original.load(std::memory_order_acquire);
    const auto orig = reinterpret_cast<FinalizeFn>(orig_addr);

    AnomalyGenerationHandleV1 lease{};
    bool leased = false;
    if (api != nullptr && api->begin_callback != nullptr &&
        g_slots[Index].active.load(std::memory_order_acquire)) {
        const AnomalyGenerationHandleV1 src = g_slots[Index].handle;
        if (src.id != 0) {
            leased = api->begin_callback(api->user, src, &lease).code == ANOMALY_STATUS_V1_OK;
        }
    }

    if (leased && self != nullptr) {
        try {
            // Pre-finalize pass: apply to Editable buffer before FinalizeBoneTransform flips it,
            // so any synchronous follower copy or render dynamic data submission inside orig() sees it.
            Registry::instance().on_pose_finalized(
                reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(self) | 1ull));
        } catch (...) {
        }
    }

    if (orig != nullptr) {
        orig(self);
    }

    if (leased) {
        anomaly_uuepbs::hook_bridge::g_call_counter.fetch_add(1, std::memory_order_relaxed);
        try {
            Registry::instance().on_pose_finalized(self);
        } catch (...) {
        }
        if (api != nullptr && api->end_callback != nullptr) {
            static_cast<void>(api->end_callback(api->user, lease));
        }
    }
}

const std::array<void*, kMaxFnHooks> kDetours = {
    reinterpret_cast<void*>(&finalize_detour_slot<0>),
    reinterpret_cast<void*>(&finalize_detour_slot<1>),
    reinterpret_cast<void*>(&finalize_detour_slot<2>),
    reinterpret_cast<void*>(&finalize_detour_slot<3>),
    reinterpret_cast<void*>(&finalize_detour_slot<4>),
    reinterpret_cast<void*>(&finalize_detour_slot<5>),
    reinterpret_cast<void*>(&finalize_detour_slot<6>),
    reinterpret_cast<void*>(&finalize_detour_slot<7>),
};

std::string hex(uintptr_t v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%llX", static_cast<unsigned long long>(v));
    return buf;
}

bool install_fn_hook_locked(uintptr_t fn_addr, std::string& why) {
    if (fn_addr == 0) {
        why = "empty target function address";
        return false;
    }
    for (size_t i = 0; i < kMaxFnHooks; ++i) {
        if (g_slots[i].active.load(std::memory_order_acquire) &&
            g_slots[i].target.load(std::memory_order_relaxed) == fn_addr) {
            return true;
        }
    }
    const auto* api = anomaly_uuepbs::hook_bridge::g_hook.load(std::memory_order_acquire);
    if (api == nullptr || api->create == nullptr || api->release == nullptr ||
        api->begin_callback == nullptr || api->end_callback == nullptr) {
        why = "Anomaly hook service is unavailable";
        return false;
    }
    size_t slot_idx = kMaxFnHooks;
    for (size_t i = 0; i < kMaxFnHooks; ++i) {
        if (!g_slots[i].active.load(std::memory_order_acquire)) {
            slot_idx = i;
            break;
        }
    }
    if (slot_idx == kMaxFnHooks) {
        why = "too many distinct FinalizeBoneTransform implementations hooked";
        return false;
    }

    const std::string label = "uuepbs-finalize-" + std::to_string(slot_idx);
    AnomalyHookRequestV1 req{};
    req.struct_size = sizeof(req);
    req.kind = ANOMALY_HOOK_V1_FUNCTION;
    req.target = fn_addr;
    req.detour = kDetours[slot_idx];
    req.label = {label.data(), label.size()};

    uintptr_t original = 0;
    AnomalyGenerationHandleV1 handle{};
    const AnomalyStatusV1 st = api->create(api->user, &req, &original, &handle);
    if (st.code != ANOMALY_STATUS_V1_OK || original == 0 || handle.id == 0) {
        why = "anomaly.interop.hook create failed (code=" + std::to_string(st.code) + ")";
        return false;
    }

    g_slots[slot_idx].target.store(fn_addr, std::memory_order_relaxed);
    g_slots[slot_idx].original.store(original, std::memory_order_release);
    g_slots[slot_idx].handle = handle;
    g_slots[slot_idx].active.store(true, std::memory_order_release);
    return true;
}

void release_all_hooks_locked() {
    const auto* api = anomaly_uuepbs::hook_bridge::g_hook.load(std::memory_order_acquire);
    for (size_t i = 0; i < kMaxFnHooks; ++i) {
        if (!g_slots[i].active.load(std::memory_order_acquire)) {
            continue;
        }
        g_slots[i].active.store(false, std::memory_order_release);
        const AnomalyGenerationHandleV1 handle = g_slots[i].handle;
        g_slots[i].handle = {};
        if (api != nullptr && api->release != nullptr && handle.id != 0) {
            for (int attempt = 0; attempt < 25; ++attempt) {
                if (api->release(api->user, handle).code == ANOMALY_STATUS_V1_OK) {
                    break;
                }
                Sleep(2);
            }
        }
        g_slots[i].target.store(0, std::memory_order_relaxed);
        g_slots[i].original.store(0, std::memory_order_release);
    }
    g_hooked_vtables.clear();
}

bool active_locked() {
    for (size_t i = 0; i < kMaxFnHooks; ++i) {
        if (g_slots[i].active.load(std::memory_order_acquire)) {
            return true;
        }
    }
    return false;
}

std::vector<FinalizeCandidate> candidates_for(const MemoryView& mem, uintptr_t vtable) {
    {
        std::lock_guard guard(g_cache_lock);
        const auto it = g_candidate_cache.find(vtable);
        if (it != g_candidate_cache.end()) {
            return it->second;
        }
    }
    std::vector<FinalizeCandidate> found = find_finalize_candidates(mem, vtable);
    if (found.empty()) {
        return found;
    }
    std::lock_guard guard(g_cache_lock);
    if (g_candidate_cache.size() > 16) {
        g_candidate_cache.clear();
    }
    g_candidate_cache[vtable] = found;
    return found;
}

bool not_ready(const LayoutProbe& p) { return p.empty_pose || p.unsettled; }

std::string describe_locked() {
    if (!active_locked() || g_choice.slot < 0) {
        return "pose hook not installed";
    }
    const uintptr_t fn_rva = g_choice.function > g_module_base ? (g_choice.function - g_module_base) : g_choice.function;
    return std::string(g_confirmed ? "Anomaly managed hook live" : "Anomaly managed hook installed") +
           " on FinalizeBoneTransform fn +" + hex(fn_rva) + " (slot " + std::to_string(g_choice.slot) +
           "), buffers +" + hex(g_choice.layout.buffers) + ", read index +" + hex(g_choice.layout.read_index) +
           (g_choice.layout.elem_size == 96 ? ", UE5 double transforms" : ", UE4 float transforms");
}

}  // namespace

bool safe_read(uintptr_t address, void* out, size_t size) {
    if (address == 0 || out == nullptr || size == 0) return false;
    if (const auto* core = anomaly_uuepbs::hook_bridge::g_core.load(std::memory_order_acquire);
        core != nullptr && core->read_memory != nullptr) {
        AnomalyMutableByteSpanV1 dst{static_cast<uint8_t*>(out), size};
        return core->read_memory(core->user, address, dst).code == ANOMALY_STATUS_V1_OK;
    }
    if (!readable_win32(address, size)) return false;
    return guarded_copy(address, out, size);
}

Report install_for(void* component, int32_t expected_bones) {
    std::lock_guard guard(g_lock);
    Report report;
    const auto comp = reinterpret_cast<uintptr_t>(component);
    uintptr_t vt_addr = 0;
    if (!comp || !safe_read(comp, &vt_addr, sizeof(vt_addr)) || vt_addr == 0) {
        report.message = "component address is not readable";
        return report;
    }
    if (g_hooked_vtables.count(vt_addr) && active_locked()) {
        report.outcome = Outcome::Installed;
        report.message = describe_locked();
        return report;
    }

    LiveMemory mem(code_of_module_at(vt_addr));
    if (mem.code().ranges.empty()) {
        report.message = "component vtable is not inside a loaded module";
        return report;
    }

    // Second subclass vtable: read its slot function and install a managed function hook if distinct.
    if (g_choice.slot >= 0 && active_locked()) {
        uintptr_t fn_addr = 0;
        if (!mem.read(vt_addr + static_cast<uintptr_t>(g_choice.slot) * 8, &fn_addr, sizeof(fn_addr)) ||
            !mem.is_code(fn_addr)) {
            report.message = "subclass vtable slot " + std::to_string(g_choice.slot) + " is not executable code";
            return report;
        }
        FlipOffsets known{g_choice.layout.read_index - 4, g_choice.layout.read_index, true};
        known.bases[0] = g_choice.layout.buffers;
        known.base_count = 1;
        const LayoutProbe probe = find_pose_layout(mem, comp, expected_bones, &known);
        if (!probe.layout) {
            report.outcome = not_ready(probe) ? Outcome::NotReadyYet : Outcome::Unsupported;
            report.message = probe.empty_pose ? "component has no pose yet" : "subclass layout mismatch: " + probe.note;
            return report;
        }
        std::string why;
        if (!install_fn_hook_locked(fn_addr, why)) {
            report.message = why;
            return report;
        }
        g_hooked_vtables.insert(vt_addr);
        report.outcome = Outcome::Installed;
        report.message = describe_locked();
        return report;
    }

    // Profile pinned override
    if (g_override.slot >= 0) {
        FlipOffsets pinned{g_override.read - 4, g_override.read, true};
        pinned.bases[0] = g_override.buffers;
        pinned.base_count = 1;
        const LayoutProbe p = find_pose_layout(mem, comp, expected_bones, &pinned);
        uintptr_t fn = 0;
        if (!p.layout) {
            report.outcome = not_ready(p) ? Outcome::NotReadyYet : Outcome::Unsupported;
            report.message = not_ready(p) ? "waiting for component (" + p.note + ")"
                                          : "profile Hook values do not fit component: " + p.note;
            return report;
        }
        if (!mem.read(vt_addr + static_cast<uintptr_t>(g_override.slot) * 8, &fn, sizeof(fn)) || !mem.is_code(fn)) {
            report.message = "profile Hook slot " + std::to_string(g_override.slot) + " is not a function";
            return report;
        }
        std::string why;
        if (!install_fn_hook_locked(fn, why)) {
            report.message = why;
            return report;
        }
        g_choice = {g_override.slot, fn, *p.layout, g_override.read - 4,
                    "slot " + std::to_string(g_override.slot) + " (pinned), " + p.note};
        g_spares.clear();
        g_hooked_vtables.insert(vt_addr);
        g_module_base = mem.code().base;
        g_installed_at = Clock::now();
        g_confirmed = false;
        g_warned_idle = false;
        anomaly_uuepbs::hook_bridge::g_call_counter.store(0, std::memory_order_relaxed);
        anomaly_uuepbs::hook_bridge::g_editable_index.store(g_choice.editable_index, std::memory_order_relaxed);
        Registry::instance().set_layout(g_choice.layout);
        report.outcome = Outcome::Installed;
        report.message = describe_locked();
        return report;
    }

    const std::vector<FinalizeCandidate> candidates = candidates_for(mem, vt_addr);
    std::vector<Choice> valid;
    bool waiting = false;
    std::string last_note;

    const uint32_t pref_buf = anomaly_uuepbs::hook_bridge::preferred_buffers_offset();

    for (const FinalizeCandidate& c : candidates) {
        if (g_rejected.count(c.slot)) continue;
        FlipOffsets hint = c.offsets;
        if (pref_buf >= 0x100 && hint.base_count < 4) {
            bool present = false;
            for (int i = 0; i < hint.base_count; ++i) {
                if (hint.bases[i] == pref_buf) present = true;
            }
            if (!present) {
                hint.bases[hint.base_count++] = pref_buf;
            }
        }
        const LayoutProbe probe = find_pose_layout(mem, comp, expected_bones, &hint);
        if (probe.layout) {
            bool dup = false;
            for (const Choice& v : valid) dup = dup || v.slot == c.slot;
            if (!dup) {
                const uint32_t ed = (c.offsets.editable != 0 && c.offsets.editable != probe.layout->read_index)
                                        ? c.offsets.editable
                                        : (probe.layout->read_index >= 4 ? probe.layout->read_index - 4 : 0);
                valid.push_back({c.slot, c.function, *probe.layout, ed,
                                 "slot " + std::to_string(c.slot) + " (score " + std::to_string(c.score) + "), " +
                                     probe.note});
            }
        } else {
            waiting = waiting || (not_ready(probe) && c.offsets.certain);
            if (last_note.empty()) last_note = probe.note;
        }
    }

    if (valid.empty()) {
        // Fallback: blind memory search for the double-buffered pose arrays + index pair,
        // then locate the vtable function writing those exact index members.
        const LayoutProbe blind = find_pose_layout(mem, comp, expected_bones, nullptr);
        if (blind.layout) {
            for (const FinalizeCandidate& c : candidates) {
                if (!g_rejected.count(c.slot) &&
                    (c.offsets.read == blind.layout->read_index || c.offsets.editable == blind.layout->read_index)) {
                    const uint32_t ed = (c.offsets.editable != 0 && c.offsets.editable != blind.layout->read_index)
                                            ? c.offsets.editable
                                            : (blind.layout->read_index >= 4 ? blind.layout->read_index - 4 : 0);
                    valid.push_back({c.slot, c.function, *blind.layout, ed,
                                     "slot " + std::to_string(c.slot) + ", " + blind.note});
                    break;
                }
            }
            if (valid.empty()) {
                const uint32_t b = blind.layout->buffers;
                const std::vector<uint32_t> pairs = index_pair_candidates(mem, comp, b + 0x20, b + 0x100);
                for (const FinalizeCandidate& c : find_finalize_by_members(mem, vt_addr, pairs)) {
                    if (g_rejected.count(c.slot)) continue;
                    const LayoutProbe p = find_pose_layout(mem, comp, expected_bones, &c.offsets);
                    if (p.layout && p.layout->buffers == b) {
                        const uint32_t ed = (c.offsets.editable != 0 && c.offsets.editable != p.layout->read_index)
                                                ? c.offsets.editable
                                                : (p.layout->read_index >= 4 ? p.layout->read_index - 4 : 0);
                        valid.push_back({c.slot, c.function, *p.layout, ed,
                                         "slot " + std::to_string(c.slot) + " (by index members, score " +
                                             std::to_string(c.score) + "), " + p.note});
                    }
                }
            }
        } else if (blind.empty_pose) {
            waiting = true;
        }
    }

    if (valid.empty()) {
        if (waiting) {
            report.outcome = Outcome::NotReadyYet;
            report.message = last_note.empty() ? "component has no pose yet"
                                               : "waiting for component (" + last_note + ")";
            return report;
        }
        report.message = "could not confirm pose hook: " + (last_note.empty() ? std::string("no match") : last_note) +
                         " (" + std::to_string(candidates.size()) + " candidates)";
        return report;
    }

    // Prefer candidates matching the known NTE buffer offset (0x628) when multiple exist.
    std::stable_sort(valid.begin(), valid.end(), [pref_buf](const Choice& a, const Choice& b) {
        const bool am = pref_buf != 0 && a.layout.buffers == pref_buf;
        const bool bm = pref_buf != 0 && b.layout.buffers == pref_buf;
        return am && !bm;
    });

    std::string why;
    if (!install_fn_hook_locked(valid.front().function, why)) {
        report.message = why;
        return report;
    }
    g_choice = valid.front();
    g_spares.assign(valid.begin() + 1, valid.end());
    g_hooked_vtables.insert(vt_addr);
    g_module_base = mem.code().base;
    g_installed_at = Clock::now();
    g_confirmed = false;
    g_warned_idle = false;
    anomaly_uuepbs::hook_bridge::g_call_counter.store(0, std::memory_order_relaxed);
    anomaly_uuepbs::hook_bridge::g_editable_index.store(g_choice.editable_index, std::memory_order_relaxed);
    Registry::instance().set_layout(g_choice.layout);

    report.outcome = Outcome::Installed;
    report.message = describe_locked();
    return report;
}

std::string watchdog() {
    std::lock_guard guard(g_lock);
    if (g_choice.slot < 0 || g_confirmed || !active_locked()) {
        return {};
    }
    if (anomaly_uuepbs::hook_bridge::g_call_counter.load(std::memory_order_relaxed) > 0) {
        g_confirmed = true;
        return "pose hook confirmed: " + g_choice.how;
    }
    if (Clock::now() - g_installed_at < std::chrono::seconds(15)) {
        return {};
    }
    if (g_spares.empty()) {
        if (!g_warned_idle) {
            g_warned_idle = true;
            return "pose hook has not fired yet (" + g_choice.how + "); keeping it";
        }
        return {};
    }
    release_all_hooks_locked();
    g_rejected.insert(g_choice.slot);
    const std::string old = g_choice.how;
    g_choice = g_spares.front();
    g_spares.erase(g_spares.begin());
    std::string why;
    if (!install_fn_hook_locked(g_choice.function, why)) {
        g_choice = {};
        return old + " never ran; fallback failed: " + why;
    }
    anomaly_uuepbs::hook_bridge::g_editable_index.store(g_choice.editable_index, std::memory_order_relaxed);
    Registry::instance().set_layout(g_choice.layout);
    g_installed_at = Clock::now();
    anomaly_uuepbs::hook_bridge::g_call_counter.store(0, std::memory_order_relaxed);
    return old + " never ran, trying " + g_choice.how;
}

bool active() {
    std::lock_guard guard(g_lock);
    return active_locked();
}

std::string describe() {
    std::lock_guard guard(g_lock);
    return describe_locked();
}

void remove() {
    std::lock_guard guard(g_lock);
    release_all_hooks_locked();
    g_choice = {};
    g_spares.clear();
    g_confirmed = false;
    g_warned_idle = false;
}

std::string diagnose(void* component, int32_t expected_bones) {
    std::string out;
    const auto comp = reinterpret_cast<uintptr_t>(component);
    uintptr_t vt = 0;
    if (!comp || !safe_read(comp, &vt, sizeof(vt))) {
        return "component not readable";
    }
    LiveMemory mem(code_of_module_at(vt));
    out += "component " + hex(comp) + ", vtable rva " + hex(vt - mem.code().base) +
           ", bones " + std::to_string(expected_bones) + "\n";
    const auto candidates = candidates_for(mem, vt);
    out += std::to_string(candidates.size()) + " code candidates:\n";
    for (size_t i = 0; i < candidates.size() && i < 12; ++i) {
        const auto& c = candidates[i];
        const LayoutProbe p = find_pose_layout(mem, comp, expected_bones, &c.offsets);
        out += "  slot " + std::to_string(c.slot) + " fn rva " + hex(c.function - mem.code().base) +
               " flip rva " + hex(c.flip - mem.code().base) + " idx +" + hex(c.offsets.editable) +
               "/+" + hex(c.offsets.read) + (c.offsets.certain ? " certain" : "") + " score " +
               std::to_string(c.score) + " depth " + std::to_string(c.depth) + " -> " +
               (p.layout ? "OK " : "no: ") + p.note + "\n";
    }
    const LayoutProbe blind = find_pose_layout(mem, comp, expected_bones, nullptr);
    out += "memory search: " + std::string(blind.layout ? "OK " : "no: ") + blind.note + "\n";
    out += "current: " + describe() + ", calls " +
           std::to_string(anomaly_uuepbs::hook_bridge::total_calls()) + "\n";
    return out;
}

void set_override(int slot, uint32_t buffers, uint32_t read_index) {
    std::lock_guard guard(g_lock);
    g_override = {slot, buffers, read_index};
}

std::string profile_snippet() {
    std::lock_guard guard(g_lock);
    if (g_choice.slot < 0 || !active_locked()) {
        return {};
    }
    return "\"Hook\": { \"Slot\": " + std::to_string(g_choice.slot) + ", \"Buffers\": \"" +
           hex(g_choice.layout.buffers) + "\", \"ReadIndex\": \"" + hex(g_choice.layout.read_index) + "\" }";
}

}  // namespace uuepbs::hook
