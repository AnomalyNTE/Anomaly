#pragma once

#include <anomaly/sdk/profile.hpp>

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace body_module_lab {

inline constexpr anomaly::sdk::ProfileContract kProfileContract{
    "nte", "HTGame.exe", ".text", "body-module-lab-v1"
};

struct SymbolSpec {
    std::string pattern;
    std::uint32_t disp_offset{};
    std::uint32_t insn_size{};
};

// All numeric offsets and symbol patterns are populated strictly from the
// host-validated compatibility.profile.json snapshot; no compiled fallback.
struct NativeLayout {
    std::string module_name;
    std::string section_name;

    // GObjects chunked array
    std::int32_t gobjects_addend{};
    std::uint32_t object_items_offset{};
    std::uint32_t object_max_count_offset{};
    std::uint32_t object_count_offset{};
    std::uint32_t object_max_chunks_offset{};
    std::uint32_t object_num_chunks_offset{};
    std::uint32_t object_chunk_size{};
    std::uint32_t object_item_stride{};

    // UObject
    std::uint32_t object_class_offset{};
    std::uint32_t object_name_offset{};
    std::uint32_t object_outer_offset{};
    std::uint32_t process_event_vtable_slot{};

    // World -> LocalPlayer -> Pawn -> Mesh
    std::uint32_t world_game_instance_offset{};
    std::uint32_t game_instance_local_players_offset{};
    std::uint32_t local_player_controller_offset{};
    std::uint32_t controller_pawn_offset{};
    std::uint32_t character_mesh_offset{};

    // USkinnedMeshComponent / USkeletalMeshComponent / USkeletalMesh
    std::uint32_t mesh_attach_parent_offset{};
    std::uint32_t mesh_skeletal_mesh_offset{};
    std::uint32_t mesh_component_space_buffer0_offset{};
    std::uint32_t mesh_component_space_buffer1_offset{};
    std::uint32_t mesh_force_update_offset{};
    std::uint8_t mesh_force_update_bit{};
    std::uint32_t mesh_morph_targets_offset{};
    std::uint32_t transform_size{};

    SymbolSpec gworld;
    SymbolSpec gobjects;
    bool loaded{false};
};

inline bool LoadNativeLayout(const anomaly::sdk::Host& host,
                             NativeLayout& out,
                             std::string& error) {
    out = {};
    const auto res = anomaly::sdk::LoadProfile(host, "compatibility.profile.json", kProfileContract);
    if (!res) {
        error = res.error();
        return false;
    }
    try {
        const auto& p = res.value();
        out.module_name = p.module;
        out.section_name = p.section;

        const std::uint32_t neg_add = p.Value("gobjectsNegativeAddend", 0x100u, 1);
        out.gobjects_addend = -static_cast<std::int32_t>(neg_add);
        out.object_items_offset = p.Value("objectItemsOffset", 0x200u, 8);
        out.object_max_count_offset = p.Value("objectMaxCountOffset", 0x200u, 4);
        out.object_count_offset = p.Value("objectCountOffset", 0x200u, 4);
        out.object_max_chunks_offset = p.Value("objectMaxChunksOffset", 0x200u, 4);
        out.object_num_chunks_offset = p.Value("objectNumChunksOffset", 0x200u, 4);
        out.object_chunk_size = p.Value("objectChunkSize", 0x100000u, 1024);
        out.object_item_stride = p.Value("objectItemStride", 0x100u, 8);

        out.object_class_offset = p.Value("objectClassOffset", 0x100u, 8);
        out.object_name_offset = p.Value("objectNameOffset", 0x100u, 4);
        out.object_outer_offset = p.Value("objectOuterOffset", 0x100u, 8);
        out.process_event_vtable_slot = p.Value("processEventVtableSlot", 512u, 1);

        out.world_game_instance_offset = p.Value("worldGameInstanceOffset", 0x4000u, 8);
        out.game_instance_local_players_offset = p.Value("gameInstanceLocalPlayersOffset", 0x1000u, 8);
        out.local_player_controller_offset = p.Value("localPlayerControllerOffset", 0x1000u, 8);
        out.controller_pawn_offset = p.Value("controllerPawnOffset", 0x4000u, 8);
        out.character_mesh_offset = p.Value("characterMeshOffset", 0x4000u, 8);

        out.mesh_attach_parent_offset = p.Value("meshAttachParentOffset", 0x1000u, 8);
        out.mesh_skeletal_mesh_offset = p.Value("meshSkeletalMeshOffset", 0x4000u, 8);
        out.mesh_component_space_buffer0_offset = p.Value("meshComponentSpaceBuffer0Offset", 0x4000u, 8);
        out.mesh_component_space_buffer1_offset = p.Value("meshComponentSpaceBuffer1Offset", 0x4000u, 8);
        out.mesh_force_update_offset = p.Value("meshForceUpdateOffset", 0x4000u, 1);
        const std::uint32_t bit = p.Value("meshForceUpdateBit", 7u, 1);
        out.mesh_force_update_bit = static_cast<std::uint8_t>(bit);
        out.mesh_morph_targets_offset = p.Value("meshMorphTargetsOffset", 0x4000u, 8);
        out.transform_size = p.Value("transformSize", 128u, 16);

        auto load_sym = [&](std::string_view name, SymbolSpec& dst) {
            const auto& sym = p.symbol(name);
            if (sym.candidates.empty()) {
                throw std::runtime_error("profile symbol has no candidates: " + std::string(name));
            }
            const auto& cand = sym.candidates.front();
            dst.pattern = cand.pattern;
            const auto d_it = cand.values.find("dispOffset");
            const auto i_it = cand.values.find("insnSize");
            if (d_it == cand.values.end() || i_it == cand.values.end() || i_it->second < d_it->second + 4u) {
                throw std::runtime_error("profile symbol missing dispOffset/insnSize: " + std::string(name));
            }
            dst.disp_offset = d_it->second;
            dst.insn_size = i_it->second;
        };

        load_sym("gworld-ref", out.gworld);
        load_sym("gobjects-ref", out.gobjects);

        if (out.object_chunk_size == 0 || (out.transform_size != 48u && out.transform_size != 96u)) {
            error = "invalid chunk size or transform size in profile";
            return false;
        }
        out.loaded = true;
        return true;
    } catch (const std::exception& ex) {
        error = ex.what();
        out = {};
        return false;
    }
}

}  // namespace body_module_lab
