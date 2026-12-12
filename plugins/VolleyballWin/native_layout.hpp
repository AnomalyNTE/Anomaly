#pragma once

#include <anomaly/sdk/profile.hpp>
#include <array>
#include <cstdint>

namespace volleyball {

struct RawArray final {
    std::uintptr_t data{};
    std::int32_t count{};
    std::int32_t capacity{};
};

using Scores = std::array<std::int32_t, 4>;

struct NativeLayout final {
    std::uint32_t registry_items{};
    std::uint32_t registry_count{};
    std::uint32_t registry_chunk_size{};
    std::uint32_t registry_item_stride{};
    std::uint32_t registry_serial{};
    std::uint32_t object_index{};
    std::uint32_t object_class{};
    std::uint32_t object_name{};
    std::uint32_t struct_super{};
    std::uint32_t struct_property_link{};
    std::uint32_t field_class{};
    std::uint32_t field_class_name{};
    std::uint32_t field_name{};
    std::uint32_t property_size{};
    std::uint32_t property_offset{};
    std::uint32_t property_next{};
    std::uint32_t function_count{};
    std::uint32_t function_size{};
    std::uint32_t world_game_instance{};
    std::uint32_t game_instance_local_players{};
    std::uint32_t local_player_controller{};
    std::uint32_t controller_player_state{};
    std::uint32_t match_record_size{};
    std::uint32_t match_character_size{};
    std::uint32_t match_ball_ground{};
    std::uint32_t map_size{};
    std::uint32_t map_elements{};
    std::uint32_t map_inline_bits{};
    std::uint32_t map_secondary_bits{};
    std::uint32_t map_bit_count{};
    std::uint32_t map_bit_capacity{};
    std::uint32_t map_free_count{};
    std::uint32_t map_stride{};
    std::uint32_t map_value{};

    bool Load(const anomaly::sdk::Profile& profile) {
        registry_items = profile.Value("registry.items", 512, 8);
        registry_count = profile.Value("registry.count", 512, 4);
        registry_chunk_size = profile.Value("registry.chunkSize", 65536);
        registry_item_stride = profile.Value("registry.itemStride", 512, 8);
        registry_serial = profile.Value("registry.serial", 512, 4);
        object_index = profile.Value("object.index", 512, 4);
        object_class = profile.Value("object.class", 512, 8);
        object_name = profile.Value("object.name", 512, 4);
        struct_super = profile.Value("struct.super", 512, 8);
        struct_property_link = profile.Value("struct.propertyLink", 512, 8);
        field_class = profile.Value("field.class", 512, 8);
        field_class_name = profile.Value("field.className", 512, 4);
        field_name = profile.Value("field.name", 512, 4);
        property_size = profile.Value("property.size", 512, 4);
        property_offset = profile.Value("property.offset", 512, 4);
        property_next = profile.Value("property.next", 512, 8);
        function_count = profile.Value("function.count", 512);
        function_size = profile.Value("function.size", 512, 2);
        world_game_instance = profile.Value("world.gameInstance", 16384, 8);
        game_instance_local_players = profile.Value("gameInstance.localPlayers", 16384, 8);
        local_player_controller = profile.Value("localPlayer.controller", 16384, 8);
        controller_player_state = profile.Value("controller.playerState", 16384, 8);
        match_record_size = profile.Value("match.recordSize", 1024, 8);
        match_character_size = profile.Value("match.characterSize", 512, 4);
        match_ball_ground = profile.Value("match.ballGround", 255);
        map_size = profile.Value("map.size", 512, 8);
        map_elements = profile.Value("map.elements", 512, 8);
        map_inline_bits = profile.Value("map.inlineBits", 512, 4);
        map_secondary_bits = profile.Value("map.secondaryBits", 512, 8);
        map_bit_count = profile.Value("map.bitCount", 512, 4);
        map_bit_capacity = profile.Value("map.bitCapacity", 512, 4);
        map_free_count = profile.Value("map.freeCount", 512, 4);
        map_stride = profile.Value("map.stride", 512, 8);
        map_value = profile.Value("map.value", 512, 8);

        // The registry item starts with the object pointer. Map keys are character
        // pointers and each set element ends with two 32-bit hash indices.
        return registry_chunk_size && registry_items + sizeof(void*) <= registry_count &&
            registry_serial >= sizeof(void*) && registry_serial + sizeof(std::int32_t) <= registry_item_stride &&
            object_index >= sizeof(void*) && object_index + sizeof(std::int32_t) <= object_class &&
            object_class + sizeof(void*) <= object_name && struct_super + sizeof(void*) <= struct_property_link &&
            field_class + sizeof(void*) <= field_name && field_name + sizeof(std::uint64_t) <= property_size &&
            property_size + sizeof(std::int32_t) <= property_offset &&
            property_offset + sizeof(std::int32_t) <= property_next &&
            function_count >= struct_property_link + sizeof(void*) && function_count < function_size &&
            world_game_instance && game_instance_local_players && local_player_controller && controller_player_state &&
            match_record_size >= map_size && match_character_size == sizeof(Scores) &&
            map_elements + sizeof(RawArray) <= map_inline_bits &&
            map_inline_bits + 4 * sizeof(std::uint32_t) <= map_secondary_bits &&
            map_secondary_bits + sizeof(void*) <= map_bit_count &&
            map_bit_count + sizeof(std::int32_t) <= map_bit_capacity &&
            map_bit_capacity + sizeof(std::int32_t) <= map_free_count &&
            map_free_count + sizeof(std::int32_t) <= map_size &&
            map_value == sizeof(void*) && map_value + match_character_size + 2 * sizeof(std::int32_t) == map_stride;
    }
};

}  // namespace volleyball
