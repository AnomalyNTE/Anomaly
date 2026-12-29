#include "anomaly/ue5_engine_policy.hpp"
#include <abc/ue5/process_event.hpp>
#include <abc/ue5/object_lookup.hpp>
#include <abc/ue5/ftext.hpp>
#include <Windows.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <utility>
#include <vector>
namespace anomaly {
namespace {
using namespace abc::ue5;
namespace process {


template <std::size_t Size>
bool MatchesBytes(
    const SymbolMemory& memory,
    const std::uintptr_t address,
    const std::array<std::uint8_t, Size>& expected) noexcept {
    std::array<std::uint8_t, Size> observed{};
    return memory.Read(address, observed.data(), observed.size()) && observed == expected;
}

bool FeatureRequires(
    const BuildProfile& profile,
    const std::string_view feature,
    const std::string_view symbol) {
    const auto found = profile.features.find(std::string(feature));
    return found != profile.features.end() &&
        std::find(found->second.begin(), found->second.end(), std::string(symbol)) !=
            found->second.end();
}

bool HasMatchingUnwindEntry(
    const abc::mem::ModuleInfo& module,
    const ResolvedSymbol& symbol) noexcept {
    DWORD64 image_base{};
    const auto* const unwind = RtlLookupFunctionEntry(
        static_cast<DWORD64>(symbol.address), &image_base, nullptr);
    return unwind != nullptr && image_base == static_cast<DWORD64>(module.base) &&
        unwind->BeginAddress == symbol.rva;
}

FeatureValidationResult ValidateProcessEventAbi(
    const BuildProfile& profile,
    const std::string_view feature,
    const ProfileResolutionSnapshot& snapshot,
    const SymbolMemory& memory) {
    if (feature != kUe5ProcessEventFeature ||
        !FeatureRequires(profile, feature, kUe5ProcessEventSymbol)) {
        return {false, "profile does not declare the UE5 ProcessEvent capability"};
    }

    const auto* const process_event = snapshot.FindSymbol(kUe5ProcessEventSymbol);
    if (process_event == nullptr || !process_event->Available()) {
        return {false, "ProcessEvent symbol is unavailable"};
    }
    const auto module = memory.FindModule(process_event->module);
    if (!module) return {false, "profile module is unavailable"};
    if (!HasMatchingUnwindEntry(*module, *process_event)) {
        return {false, "ProcessEvent has no matching unwind entry"};
    }

    constexpr auto kPrologue = std::to_array<std::uint8_t>({
        0x40, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55,
        0x41, 0x56, 0x41, 0x57, 0x48, 0x81, 0xEC, 0x00,
        0x01, 0x00, 0x00, 0x48, 0x8D, 0x6C, 0x24, 0x30,
        0x48, 0x89, 0x9D, 0x28, 0x01, 0x00, 0x00});
    constexpr auto kArgumentSetup = std::to_array<std::uint8_t>({
        0x48, 0x33, 0xC5, 0x48, 0x89, 0x85, 0xC0, 0x00,
        0x00, 0x00, 0x8B, 0x41, 0x08, 0x4D, 0x8B, 0xF0,
        0xC1, 0xE8, 0x1E, 0x48, 0x8B, 0xFA, 0xF6, 0xD0,
        0x4C, 0x8B, 0xF9, 0xA8, 0x01});
    constexpr auto kOutParmSetup = std::to_array<std::uint8_t>({
        0x48, 0x8B, 0x4F, 0x50, 0x48, 0x8D, 0x95, 0x90,
        0x00, 0x00, 0x00, 0x48, 0x85, 0xC9, 0x74, 0x56,
        0x90, 0x48, 0x8B, 0x41, 0x38, 0x84, 0xC0, 0x79,
        0x4D, 0x48, 0x0F, 0xBA, 0xE0, 0x08, 0x73, 0x3D,
        0x8B, 0x04, 0x24, 0x48, 0x83, 0xEC, 0x30, 0x4C,
        0x8D, 0x44, 0x24, 0x30, 0x41, 0x8B, 0x00, 0x48,
        0x63, 0x41, 0x44, 0x49, 0x83, 0xC0, 0x0F, 0x49,
        0x83, 0xE0, 0xF0, 0x49, 0x03, 0xC6, 0x49, 0x89,
        0x40, 0x08, 0x49, 0x89, 0x08, 0x48, 0x8B, 0x02,
        0x48, 0x85, 0xC0, 0x74, 0x0D, 0x4C, 0x89, 0x40,
        0x10, 0x48, 0x8B, 0x12, 0x48, 0x83, 0xC2, 0x10,
        0xEB, 0x03, 0x4C, 0x89, 0x02, 0x48, 0x8B, 0x49,
        0x18, 0x48, 0x85, 0xC9, 0x75, 0xAB, 0x48, 0x8B,
        0x02, 0x48, 0x85, 0xC0, 0x74, 0x04, 0x48, 0x89,
        0x70, 0x10, 0x4D, 0x85, 0xE4, 0x75, 0x50});
    if (!MatchesBytes(memory, process_event->address, kPrologue) ||
        !MatchesBytes(memory, process_event->address + 0x26U, kArgumentSetup) ||
        !MatchesBytes(memory, process_event->address + 0x20FU, kOutParmSetup)) {
        return {false, "ProcessEvent ABI instruction contract changed"};
    }
    return {true, {}};
}

FeatureValidationResult ValidateActorProcessEventAbi(
    const BuildProfile& profile,
    const std::string_view feature,
    const ProfileResolutionSnapshot& snapshot,
    const SymbolMemory& memory) {
    if (feature != kUe5ActorProcessEventFeature ||
        !FeatureRequires(profile, feature, kUe5ActorProcessEventSymbol)) {
        return {false, "profile does not declare the UE5 AActor ProcessEvent capability"};
    }

    const auto* const actor_process_event =
        snapshot.FindSymbol(kUe5ActorProcessEventSymbol);
    if (actor_process_event == nullptr || !actor_process_event->Available()) {
        return {false, "AActor ProcessEvent symbol is unavailable"};
    }
    const auto* const process_event = snapshot.FindSymbol(kUe5ProcessEventSymbol);
    if (process_event == nullptr || !process_event->Available()) {
        return {false, "ProcessEvent symbol is unavailable"};
    }
    const auto module = memory.FindModule(actor_process_event->module);
    if (!module) return {false, "profile module is unavailable"};
    if (!HasMatchingUnwindEntry(*module, *actor_process_event)) {
        return {false, "AActor ProcessEvent has no matching unwind entry"};
    }

    constexpr auto kEntry = std::to_array<std::uint8_t>({
        0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C,
        0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x20, 0xF7,
        0x82, 0xB0, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00,
        0x00, 0x49, 0x8B, 0xE8, 0x48, 0x8B, 0xDA, 0x48,
        0x8B, 0xF9, 0x75, 0x06, 0x83, 0x7A, 0x68, 0x00,
        0x74, 0x4D});
    constexpr auto kBaseDispatch = std::to_array<std::uint8_t>({
        0x4C, 0x8B, 0xC5, 0x48, 0x8B, 0xD3, 0x48, 0x8B, 0xCF, 0xE8});
    constexpr std::uintptr_t kBaseDispatchOffset = 0x64U;
    constexpr std::uintptr_t kBaseCallOffset = 0x6DU;
    if (!MatchesBytes(memory, actor_process_event->address, kEntry) ||
        !MatchesBytes(
            memory, actor_process_event->address + kBaseDispatchOffset,
            kBaseDispatch)) {
        return {false, "AActor ProcessEvent ABI instruction contract changed"};
    }

    std::int32_t displacement{};
    if (!memory.Read(
            actor_process_event->address + kBaseCallOffset + 1U,
            &displacement, sizeof(displacement))) {
        return {false, "AActor ProcessEvent dispatch target is unreadable"};
    }
    const auto dispatch_target = static_cast<std::uintptr_t>(
        static_cast<std::intptr_t>(actor_process_event->address + kBaseCallOffset + 5U) +
        static_cast<std::intptr_t>(displacement));
    if (dispatch_target != process_event->address) {
        return {false, "AActor ProcessEvent no longer dispatches to ProcessEvent"};
    }
    return {true, {}};
}


}

namespace lookup {


template <std::size_t Size>
bool MatchesBytes(
    const SymbolMemory& memory,
    const std::uintptr_t address,
    const std::array<std::uint8_t, Size>& expected) noexcept {
    std::array<std::uint8_t, Size> observed{};
    return memory.Read(address, observed.data(), observed.size()) && observed == expected;
}

bool FeatureRequires(
    const BuildProfile& profile,
    const std::string_view feature,
    const std::string_view symbol) {
    const auto found = profile.features.find(std::string(feature));
    return found != profile.features.end() &&
        std::find(found->second.begin(), found->second.end(), std::string(symbol)) !=
            found->second.end();
}

bool Contains(
    const abc::mem::ModuleInfo& module,
    const std::uintptr_t address,
    const std::size_t size) noexcept {
    return address >= module.base && size <= module.size &&
        address - module.base <= module.size - size;
}

bool HasMatchingUnwindEntry(
    const abc::mem::ModuleInfo& module,
    const std::uintptr_t address) noexcept {
    if (!Contains(module, address, 1U)) return false;
    DWORD64 image_base{};
    const auto* const unwind = RtlLookupFunctionEntry(
        static_cast<DWORD64>(address), &image_base, nullptr);
    return unwind != nullptr && image_base == static_cast<DWORD64>(module.base) &&
        unwind->BeginAddress == address - module.base;
}

FeatureValidationResult ValidateStaticFindObjectAbi(
    const BuildProfile& profile,
    const std::string_view feature,
    const ProfileResolutionSnapshot& snapshot,
    const SymbolMemory& memory) {
    if (feature != kUe5ObjectFindFeature ||
        !FeatureRequires(profile, feature, kUe5StaticFindObjectSymbol)) {
        return {false, "profile does not declare the UE5 object-find capability"};
    }

    const auto* const wrapper = snapshot.FindSymbol(kUe5StaticFindObjectSymbol);
    if (wrapper == nullptr || !wrapper->Available()) {
        return {false, "StaticFindObject symbol is unavailable"};
    }
    const auto module = memory.FindModule(wrapper->module);
    if (!module) return {false, "profile module is unavailable"};
    if (!HasMatchingUnwindEntry(*module, wrapper->address)) {
        return {false, "StaticFindObject wrapper has no matching unwind entry"};
    }

    constexpr auto kWrapperEntry = std::to_array<std::uint8_t>({
        0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C,
        0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57,
        0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0xE9, 0x41,
        0x0F, 0xB6, 0xD9, 0x33, 0xC9, 0x49, 0x8B, 0xF8,
        0x48, 0x8B, 0xF2});
    constexpr std::uintptr_t kImplementationCallOffset = 0x4CU;
    if (!MatchesBytes(memory, wrapper->address, kWrapperEntry)) {
        return {false, "StaticFindObject wrapper instruction contract changed"};
    }

    std::uint8_t opcode{};
    std::int32_t displacement{};
    if (!memory.Read(
            wrapper->address + kImplementationCallOffset, &opcode, sizeof(opcode)) ||
        opcode != 0xE8U ||
        !memory.Read(
            wrapper->address + kImplementationCallOffset + 1U,
            &displacement,
            sizeof(displacement))) {
        return {false, "StaticFindObject implementation call is unreadable"};
    }
    const auto call_end = wrapper->address + kImplementationCallOffset + 5U;
    std::uintptr_t target{};
    if (displacement < 0) {
        const auto magnitude = static_cast<std::uint64_t>(-
            static_cast<std::int64_t>(displacement));
        if (magnitude >= call_end) {
            return {false, "StaticFindObject implementation target overflows"};
        }
        target = call_end - static_cast<std::uintptr_t>(magnitude);
    } else if (static_cast<std::uint64_t>(displacement) >
        (std::numeric_limits<std::uintptr_t>::max)() - call_end) {
        return {false, "StaticFindObject implementation target overflows"};
    } else {
        target = call_end + static_cast<std::uintptr_t>(displacement);
    }
    if (!Contains(*module, target, 45U) || !HasMatchingUnwindEntry(*module, target)) {
        return {false, "StaticFindObject implementation has no matching unwind entry"};
    }

    constexpr auto kImplementationEntry = std::to_array<std::uint8_t>({
        0x48, 0x89, 0x5C, 0x24, 0x18, 0x55, 0x56, 0x57,
        0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,
        0x48, 0x81, 0xEC, 0x80, 0x04, 0x00, 0x00, 0x48,
        0x8B, 0x05});
    constexpr auto kImplementationStackCookie = std::to_array<std::uint8_t>({
        0x48, 0x33, 0xC4, 0x48, 0x89, 0x84, 0x24, 0x70,
        0x04, 0x00, 0x00, 0x48, 0x83, 0xFA, 0xFF});
    if (!MatchesBytes(memory, target, kImplementationEntry) ||
        !MatchesBytes(memory, target + 0x1EU, kImplementationStackCookie)) {
        return {false, "StaticFindObject implementation contract changed"};
    }
    return {true, {}};
}


}

namespace text {


constexpr auto kDisplayGetterBytes = std::to_array<std::uint8_t>({
    0x48, 0x8B, 0x51, 0x30, 0x48, 0x83, 0xC1, 0x20, 0x48, 0x85,
    0xD2, 0x48, 0x8D, 0x42, 0x08, 0x48, 0x0F, 0x44, 0xC1, 0xC3});
constexpr auto kTableGetterBytes = std::to_array<std::uint8_t>({
    0x48, 0x89, 0x5C, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x20,
    0x48, 0x8B, 0x49, 0x18, 0x33, 0xDB, 0x48, 0x8B, 0xFA, 0x48,
    0x85, 0xC9, 0x74, 0x5F, 0x45, 0x33, 0xC0, 0x48, 0x8D, 0x54,
    0x24, 0x30, 0xE8});

// Offsets observed in the two ITextData implementations and string-table lookups.
constexpr std::pair<std::string_view, std::int64_t> kLayouts[]{
    {"ftext.textData", 0}, {"ftextData.textSource", 32},
    {"ftextData.displayStringGetter", 40}, {"ftextData.sharedDisplayStringGetter", 48},
    {"ftextData.sharedDisplayString", 48}, {"ftextData.stringTableReference", 24},
    {"ftextStringTableReference.tableId", 16}, {"ftextStringTableReference.keyId", 24},
    {"ftextStringTableReference.cachedDisplayString", 48}, {"sharedString.value", 8},
    {"stringTable.entries", 32}, {"stringTableEntry.sourceString", 16},
    {"stringTable.mapElementStride", 32}, {"stringTable.mapValue", 8},
    {"fstring.data", 0}, {"fstring.count", 8}, {"fstring.capacity", 12},
    {"dataTable.rowMapData", 0}, {"dataTable.rowMapNum", 8},
    {"dataTable.rowMapMax", 12}, {"dataTable.rowMapNumFree", 52},
    {"dataTable.rowMapInlineFlags", 16}, {"dataTable.rowMapFlagsData", 32},
    {"dataTable.rowMapFlagsNum", 40}, {"dataTable.rowMapFlagsMax", 44}};
constexpr std::int32_t kMaximumEntries = 4096;

std::int64_t Offset(const BuildProfile& profile, std::string_view key) {
    const auto found = profile.layout.find(std::string(key));
    return found == profile.layout.end() ? -1 : found->second;
}


template <typename T>
bool Read(const SymbolMemory& memory, std::uintptr_t address, T& result) {
    return address != 0 && memory.Read(address, &result, sizeof(result));
}


template <std::size_t N>
bool Matches(const SymbolMemory& memory, std::uintptr_t address,
             const std::array<std::uint8_t, N>& expected) {
    std::array<std::uint8_t, N> bytes{};
    return Read(memory, address, bytes) && bytes == expected;
}

FeatureValidationResult ValidateLayout(
    const BuildProfile& profile, std::string_view feature,
    const ProfileResolutionSnapshot& resolution, const SymbolMemory& memory) {
    if (feature != kUe5FTextFeature) return {false, "FText validator used by another feature"};
    for (const auto& [key, expected] : kLayouts) {
        if (Offset(profile, key) != expected) {
            return {false, "unsupported FText layout: " + std::string(key)};
        }
    }
    const auto declared = profile.features.find(std::string(feature));
    for (const auto id : {kUe5FTextDisplayGetter, kUe5FTextTableGetter, kUe5StringTableRegistry}) {
        const auto* symbol = resolution.FindSymbol(id);
        if (declared == profile.features.end() ||
            std::find(declared->second.begin(), declared->second.end(), id) == declared->second.end() ||
            symbol == nullptr || !symbol->Available()) {
            return {false, "FText symbol unavailable: " + std::string(id)};
        }
    }
    if (!Matches(memory, resolution.FindSymbol(kUe5FTextDisplayGetter)->address, kDisplayGetterBytes) ||
        !Matches(memory, resolution.FindSymbol(kUe5FTextTableGetter)->address, kTableGetterBytes)) {
        return {false, "ITextData getter instruction contract changed"};
    }
    return {true, {}};
}


}

}
abc::ue5::Ue5EnginePolicy CreateUe5EnginePolicy() {
 return {process::ValidateProcessEventAbi, process::ValidateActorProcessEventAbi, lookup::ValidateStaticFindObjectAbi, text::ValidateLayout};
}
}
