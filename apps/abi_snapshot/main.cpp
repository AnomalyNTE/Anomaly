#include "anomaly/sdk/anomaly_sdk.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <io.h>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>

#if !defined(_WIN32) || !defined(_WIN64)
#error "The SDK ABI snapshot is defined for Windows x64"
#endif

namespace {

struct Field final {
    std::string_view name;
    std::size_t offset;
};

void AppendJsonString(std::string& output, const std::string_view value) {
    constexpr char hex[] = "0123456789abcdef";
    output.push_back('"');
    for (const char character : value) {
        switch (character) {
        case '"': output.append("\\\""); break;
        case '\\': output.append("\\\\"); break;
        case '\b': output.append("\\b"); break;
        case '\f': output.append("\\f"); break;
        case '\n': output.append("\\n"); break;
        case '\r': output.append("\\r"); break;
        case '\t': output.append("\\t"); break;
        default: {
            const auto byte = static_cast<unsigned char>(character);
            if (byte < 0x20u) {
                output.append("\\u00");
                output.push_back(hex[(byte >> 4u) & 0x0fu]);
                output.push_back(hex[byte & 0x0fu]);
            } else {
                output.push_back(character);
            }
            break;
        }
        }
    }
    output.push_back('"');
}

void AppendUnsigned(std::string& output, const std::uint64_t value) {
    output.append(std::to_string(value));
}

void AppendStruct(
    std::string& output,
    const std::string_view name,
    const std::size_t size,
    const std::size_t alignment,
    const std::initializer_list<Field> fields,
    const bool last) {
    output.append("    ");
    AppendJsonString(output, name);
    output.append(": {\n      \"size\": ");
    AppendUnsigned(output, size);
    output.append(",\n      \"alignment\": ");
    AppendUnsigned(output, alignment);
    output.append(",\n      \"offsets\": {\n");
    auto iterator = fields.begin();
    while (iterator != fields.end()) {
        output.append("        ");
        AppendJsonString(output, iterator->name);
        output.append(": ");
        AppendUnsigned(output, iterator->offset);
        ++iterator;
        output.append(iterator == fields.end() ? "\n" : ",\n");
    }
    output.append("      }\n    }");
    output.append(last ? "\n" : ",\n");
}

void AppendEnum(
    std::string& output,
    const std::string_view name,
    const std::size_t size,
    const std::size_t alignment,
    const std::initializer_list<std::pair<std::string_view, std::int64_t>> values,
    const bool last) {
    output.append("    ");
    AppendJsonString(output, name);
    output.append(": {\n      \"size\": ");
    AppendUnsigned(output, size);
    output.append(",\n      \"alignment\": ");
    AppendUnsigned(output, alignment);
    output.append(",\n      \"values\": {\n");
    auto iterator = values.begin();
    while (iterator != values.end()) {
        output.append("        ");
        AppendJsonString(output, iterator->first);
        output.append(": ");
        output.append(std::to_string(iterator->second));
        ++iterator;
        output.append(iterator == values.end() ? "\n" : ",\n");
    }
    output.append("      }\n    }");
    output.append(last ? "\n" : ",\n");
}

void AppendService(
    std::string& output,
    const std::string_view id,
    const std::uint32_t version,
    const std::string_view table,
    const bool last) {
    output.append("    { \"id\": ");
    AppendJsonString(output, id);
    output.append(", \"version\": ");
    AppendUnsigned(output, version);
    output.append(", \"table\": ");
    AppendJsonString(output, table);
    output.append(last ? " }\n" : " },\n");
}

std::string BuildSnapshot() {
    static_assert(sizeof(void*) == 8u);
    static_assert(sizeof(std::size_t) == 8u);
    static_assert(sizeof(std::uintptr_t) == 8u);

    std::string output;
    output.reserve(12'000u);
    output.append("{\n");
    output.append("  \"schema_version\": 1,\n");
    output.append("  \"target\": {\n");
    output.append("    \"os\": \"windows\",\n");
    output.append("    \"architecture\": \"x86_64\",\n");
    output.append("    \"calling_convention\": \"cdecl\",\n");
    output.append("    \"pointer_size\": 8,\n");
    output.append("    \"size_t_size\": 8\n");
    output.append("  },\n");
    output.append("  \"constants\": {\n");
    output.append("    \"ANOMALY_SDK_VERSION_MAJOR\": ");
    AppendUnsigned(output, ANOMALY_SDK_VERSION_MAJOR);
    output.append(",\n    \"ANOMALY_SDK_VERSION_MINOR\": ");
    AppendUnsigned(output, ANOMALY_SDK_VERSION_MINOR);
    output.append(",\n    \"ANOMALY_SDK_VERSION_PATCH\": ");
    AppendUnsigned(output, ANOMALY_SDK_VERSION_PATCH);
    output.append(",\n    \"ANOMALY_SDK_VERSION_STRING\": ");
    AppendJsonString(output, ANOMALY_SDK_VERSION_STRING);
    output.append(",\n    \"ANOMALY_PLUGIN_API_V1_MAJOR\": ");
    AppendUnsigned(output, ANOMALY_PLUGIN_API_V1_MAJOR);
    output.append(",\n    \"ANOMALY_PLUGIN_API_V1_MINOR\": ");
    AppendUnsigned(output, ANOMALY_PLUGIN_API_V1_MINOR);
    output.append(",\n    \"ANOMALY_PLUGIN_V1_ENTRY_NAME\": ");
    AppendJsonString(output, ANOMALY_PLUGIN_V1_ENTRY_NAME);
    output.append(",\n    \"ANOMALY_CORE_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_CORE_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_PLUGIN_STATE_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_PLUGIN_STATE_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_CONFIG_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_CONFIG_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_STORAGE_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_STORAGE_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_JSON_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_JSON_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_RUNTIME_INFO_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_RUNTIME_INFO_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_DIAGNOSTICS_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_DIAGNOSTICS_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_SCHEDULER_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_SCHEDULER_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_GAME_LIFECYCLE_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_GAME_LIFECYCLE_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_CAMERA_CONTROL_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_CAMERA_CONTROL_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_IPC_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_IPC_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_WEBSOCKET_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_WEBSOCKET_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_WEB_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_WEB_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_WEB_MAX_REQUEST_BYTES_V1\": ");
    AppendUnsigned(output, ANOMALY_WEB_MAX_REQUEST_BYTES_V1);
    output.append(",\n    \"ANOMALY_WEB_MAX_RESPONSE_BYTES_V1\": ");
    AppendUnsigned(output, ANOMALY_WEB_MAX_RESPONSE_BYTES_V1);
    output.append(",\n    \"ANOMALY_IPC_SCHEMA_HASH_V1_SIZE\": ");
    AppendUnsigned(output, ANOMALY_IPC_SCHEMA_HASH_V1_SIZE);
    output.append(",\n    \"ANOMALY_COMMANDS_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_COMMANDS_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_NOTIFICATIONS_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_NOTIFICATIONS_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_SIGNATURE_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_SIGNATURE_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_SIGNATURE_SERVICE_V2_VERSION\": ");
    AppendUnsigned(output, ANOMALY_SIGNATURE_SERVICE_V2_VERSION);
    output.append(",\n    \"ANOMALY_SIGNATURE_SERVICE_V3_VERSION\": ");
    AppendUnsigned(output, ANOMALY_SIGNATURE_SERVICE_V3_VERSION);
    output.append(",\n    \"ANOMALY_SIGNATURE_BATCH_MAX_PATTERNS_V3\": ");
    AppendUnsigned(output, ANOMALY_SIGNATURE_BATCH_MAX_PATTERNS_V3);
    output.append(",\n    \"ANOMALY_SIGNATURE_LAYOUT_MAX_FIELDS_V2\": ");
    AppendUnsigned(output, ANOMALY_SIGNATURE_LAYOUT_MAX_FIELDS_V2);
    output.append(",\n    \"ANOMALY_SIGNATURE_LAYOUT_MAX_WITNESSES_V2\": ");
    AppendUnsigned(output, ANOMALY_SIGNATURE_LAYOUT_MAX_WITNESSES_V2);
    output.append(",\n    \"ANOMALY_HOOK_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_HOOK_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_PATCH_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_PATCH_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_UI_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_UI_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_WINDOW_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_WINDOW_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_FONT_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_FONT_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_TEXTURE_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_TEXTURE_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_GPU_TEXTURE_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_GPU_TEXTURE_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_INPUT_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_INPUT_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_LOCALIZATION_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_LOCALIZATION_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_UE5_BUILD_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_UE5_BUILD_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_UE5_AHUD_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_UE5_AHUD_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_UE5_FRAMEWORK_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_UE5_FRAMEWORK_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_UE5_NAMES_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_UE5_NAMES_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_UE5_ASSETS_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_UE5_ASSETS_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_UE5_OBJECTS_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_UE5_OBJECTS_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_UE5_WORLD_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_UE5_WORLD_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_NTE_BUILD_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_NTE_BUILD_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_NTE_ACCOUNT_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_NTE_ACCOUNT_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_NTE_SESSION_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_NTE_SESSION_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_NTE_PLAYER_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_NTE_PLAYER_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_NTE_PLAYER_TELEPORT_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_NTE_PLAYER_TELEPORT_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_NTE_MAP_LANDMARKS_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_NTE_MAP_LANDMARKS_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_NTE_MAP_LANDMARK_V1_ID_MAX_BYTES\": ");
    AppendUnsigned(output, ANOMALY_NTE_MAP_LANDMARK_V1_ID_MAX_BYTES);
    output.append(",\n    \"ANOMALY_NTE_MAP_LANDMARK_V1_WORLD_MAX_UTF8_BYTES\": ");
    AppendUnsigned(output, ANOMALY_NTE_MAP_LANDMARK_V1_WORLD_MAX_UTF8_BYTES);
    output.append(",\n    \"ANOMALY_NTE_NAVIGATION_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_NTE_NAVIGATION_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_NTE_PICKUP_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_NTE_PICKUP_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTONS_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTONS_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTON_V1_NAME_MAX_BYTES\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTON_V1_NAME_MAX_BYTES);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTON_V1_TEXT_MAX_BYTES\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTON_V1_TEXT_MAX_BYTES);
    output.append(",\n    \"ANOMALY_NTE_ENTITIES_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_NTE_ENTITIES_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_NTE_COMBAT_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_NTE_COMBAT_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_NTE_SKILLS_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_NTE_SKILLS_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_NTE_SKILL_INVOCATION_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_NTE_SKILL_INVOCATION_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_NTE_METRICS_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_NTE_METRICS_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_NTE_ESC_MENU_BUTTON_SERVICE_V1_VERSION\": ");
    AppendUnsigned(output, ANOMALY_NTE_ESC_MENU_BUTTON_SERVICE_V1_VERSION);
    output.append(",\n    \"ANOMALY_NTE_ENTITY_PAGE_V1_MAX_CAPACITY\": ");
    AppendUnsigned(output, ANOMALY_NTE_ENTITY_PAGE_V1_MAX_CAPACITY);
    output.append(",\n    \"ANOMALY_NTE_SKILL_PAGE_V1_MAX_CAPACITY\": ");
    AppendUnsigned(output, ANOMALY_NTE_SKILL_PAGE_V1_MAX_CAPACITY);
    output.append(",\n    \"ANOMALY_NTE_COMBATANT_V1_DEAD\": ");
    AppendUnsigned(output, ANOMALY_NTE_COMBATANT_V1_DEAD);
    output.append(",\n    \"ANOMALY_NTE_DAMAGE_V1_CLIENT_PRESENTED\": ");
    AppendUnsigned(output, ANOMALY_NTE_DAMAGE_V1_CLIENT_PRESENTED);
    output.append(",\n    \"ANOMALY_NTE_DAMAGE_V1_CRITICAL\": ");
    AppendUnsigned(output, ANOMALY_NTE_DAMAGE_V1_CRITICAL);
    output.append(",\n    \"ANOMALY_NTE_DAMAGE_V1_HEAD_HIT\": ");
    AppendUnsigned(output, ANOMALY_NTE_DAMAGE_V1_HEAD_HIT);
    output.append(",\n    \"ANOMALY_NTE_DAMAGE_V1_WEAK_UNBALANCE\": ");
    AppendUnsigned(output, ANOMALY_NTE_DAMAGE_V1_WEAK_UNBALANCE);
    output.append(",\n    \"ANOMALY_NTE_DAMAGE_V1_CHARACTER_EVENT\": ");
    AppendUnsigned(output, ANOMALY_NTE_DAMAGE_V1_CHARACTER_EVENT);
    output.append(",\n    \"ANOMALY_NTE_DAMAGE_V1_CRITICAL_VALID\": ");
    AppendUnsigned(output, ANOMALY_NTE_DAMAGE_V1_CRITICAL_VALID);
    output.append(",\n    \"ANOMALY_NTE_COMBAT_EVENT_V1_CRITICAL\": ");
    AppendUnsigned(output, ANOMALY_NTE_COMBAT_EVENT_V1_CRITICAL);
    output.append(",\n    \"ANOMALY_NTE_COMBAT_EVENT_V1_HEAD_HIT\": ");
    AppendUnsigned(output, ANOMALY_NTE_COMBAT_EVENT_V1_HEAD_HIT);
    output.append(",\n    \"ANOMALY_NTE_COMBAT_EVENT_V1_WEAK_UNBALANCE\": ");
    AppendUnsigned(output, ANOMALY_NTE_COMBAT_EVENT_V1_WEAK_UNBALANCE);
    output.append(",\n    \"ANOMALY_NTE_COMBAT_EVENT_V1_DISPLAY_VALID\": ");
    AppendUnsigned(output, ANOMALY_NTE_COMBAT_EVENT_V1_DISPLAY_VALID);
    output.append(",\n    \"ANOMALY_NTE_COMBAT_EVENT_V1_NAME_VALID\": ");
    AppendUnsigned(output, ANOMALY_NTE_COMBAT_EVENT_V1_NAME_VALID);
    output.append(",\n    \"ANOMALY_NTE_COMBAT_EVENT_V1_CRITICAL_VALID\": ");
    AppendUnsigned(output, ANOMALY_NTE_COMBAT_EVENT_V1_CRITICAL_VALID);
    output.append(",\n    \"ANOMALY_NTE_COMBAT_STATISTICS_V1_PARTIAL\": ");
    AppendUnsigned(output, ANOMALY_NTE_COMBAT_STATISTICS_V1_PARTIAL);
    output.append(",\n    \"ANOMALY_NTE_COMBAT_STATISTICS_V1_OVERFLOW\": ");
    AppendUnsigned(output, ANOMALY_NTE_COMBAT_STATISTICS_V1_OVERFLOW);
    output.append(",\n    \"ANOMALY_NTE_SKILL_V1_ACTIVE\": ");
    AppendUnsigned(output, ANOMALY_NTE_SKILL_V1_ACTIVE);
    output.append(",\n    \"ANOMALY_NTE_SKILL_V1_INPUT_PRESSED\": ");
    AppendUnsigned(output, ANOMALY_NTE_SKILL_V1_INPUT_PRESSED);
    output.append(",\n    \"ANOMALY_NTE_SKILL_V1_PENDING_REMOVE\": ");
    AppendUnsigned(output, ANOMALY_NTE_SKILL_V1_PENDING_REMOVE);
    output.append(",\n    \"ANOMALY_NTE_SKILL_V1_REMOVE_AFTER_ACTIVATION\": ");
    AppendUnsigned(output, ANOMALY_NTE_SKILL_V1_REMOVE_AFTER_ACTIVATION);
    output.append(",\n    \"ANOMALY_NTE_SKILL_V1_COOLDOWN_VALID\": ");
    AppendUnsigned(output, ANOMALY_NTE_SKILL_V1_COOLDOWN_VALID);
    output.append(",\n    \"ANOMALY_NTE_METRICS_V1_VALID\": ");
    AppendUnsigned(output, ANOMALY_NTE_METRICS_V1_VALID);
    output.append(",\n    \"ANOMALY_NTE_PICKUP_V1_NONE\": ");
    AppendUnsigned(output, ANOMALY_NTE_PICKUP_V1_NONE);
    output.append(",\n    \"ANOMALY_NTE_PICKUP_V1_VALID\": ");
    AppendUnsigned(output, ANOMALY_NTE_PICKUP_V1_VALID);
    output.append(",\n    \"ANOMALY_NTE_PICKUP_V1_CHECKING_FLAG\": ");
    AppendUnsigned(output, ANOMALY_NTE_PICKUP_V1_CHECKING_FLAG);
    output.append(",\n    \"ANOMALY_NTE_PICKUP_V1_HAS_UNCONFIRMED\": ");
    AppendUnsigned(output, ANOMALY_NTE_PICKUP_V1_HAS_UNCONFIRMED);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTON_REASON_V1_NONE\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTON_REASON_V1_NONE);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTON_REASON_V1_COLLAPSED_SELF\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTON_REASON_V1_COLLAPSED_SELF);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTON_REASON_V1_COLLAPSED_ANCESTOR\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTON_REASON_V1_COLLAPSED_ANCESTOR);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTON_REASON_V1_NOT_IN_VIEWPORT\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTON_REASON_V1_NOT_IN_VIEWPORT);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTON_REASON_V1_DETACHED\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTON_REASON_V1_DETACHED);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTON_REASON_V1_DISABLED\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTON_REASON_V1_DISABLED);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTON_REASON_V1_NOT_INTERACTABLE\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTON_REASON_V1_NOT_INTERACTABLE);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTON_REASON_V1_LOCKED\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTON_REASON_V1_LOCKED);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTON_REASON_V1_QUERY_FAILED\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTON_REASON_V1_QUERY_FAILED);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTON_REASON_V1_INACTIVE_PAGE\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTON_REASON_V1_INACTIVE_PAGE);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTON_REASON_V1_TRANSPARENT\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTON_REASON_V1_TRANSPARENT);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTON_REASON_V1_NOT_HIT_TESTABLE\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTON_REASON_V1_NOT_HIT_TESTABLE);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTON_REASON_V1_CLOSING\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTON_REASON_V1_CLOSING);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTON_REASON_V1_OCCLUDED\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTON_REASON_V1_OCCLUDED);
    output.append(",\n    \"ANOMALY_NTE_UI_WINDOW_V1_ACTIVE\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_WINDOW_V1_ACTIVE);
    output.append(",\n    \"ANOMALY_NTE_UI_WINDOW_V1_VISIBLE\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_WINDOW_V1_VISIBLE);
    output.append(",\n    \"ANOMALY_NTE_UI_WINDOW_V1_CLOSING\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_WINDOW_V1_CLOSING);
    output.append(",\n    \"ANOMALY_NTE_UI_WINDOW_V1_MODAL\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_WINDOW_V1_MODAL);
    output.append(",\n    \"ANOMALY_NTE_UI_WINDOW_V1_HIDES_MAIN_FORM\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_WINDOW_V1_HIDES_MAIN_FORM);
    output.append(",\n    \"ANOMALY_NTE_UI_WINDOW_V1_PAUSES_GAME\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_WINDOW_V1_PAUSES_GAME);
    output.append(",\n    \"ANOMALY_NTE_UI_WINDOW_V1_MENU_INPUT\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_WINDOW_V1_MENU_INPUT);
    output.append(",\n    \"ANOMALY_NTE_UI_WINDOW_V1_BLOCKING\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_WINDOW_V1_BLOCKING);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTONS_STATUS_V1_READY\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTONS_STATUS_V1_READY);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTONS_STATUS_V1_CATALOG\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTONS_STATUS_V1_CATALOG);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTONS_STATUS_V1_SCANNING\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTONS_STATUS_V1_SCANNING);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTONS_STATUS_V1_TRUNCATED\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTONS_STATUS_V1_TRUNCATED);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTONS_STATUS_V1_PICK_AVAILABLE\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTONS_STATUS_V1_PICK_AVAILABLE);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTON_CLICK_V1_FORCE\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTON_CLICK_V1_FORCE);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTON_OUTCOME_V1_FORCED\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTON_OUTCOME_V1_FORCED);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTON_OUTCOME_V1_PRESS_ARMED\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTON_OUTCOME_V1_PRESS_ARMED);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTON_OUTCOME_V1_CLICK_ACCEPTED\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTON_OUTCOME_V1_CLICK_ACCEPTED);
    output.append(",\n    \"ANOMALY_NTE_UI_BUTTON_OUTCOME_V1_TRUNCATED\": ");
    AppendUnsigned(output, ANOMALY_NTE_UI_BUTTON_OUTCOME_V1_TRUNCATED);
    output.append("\n  },\n");

    output.append("  \"enums\": {\n");
    AppendEnum(output, "AnomalyWebContentTypeV1", sizeof(AnomalyWebContentTypeV1),
        alignof(AnomalyWebContentTypeV1),
        {{"ANOMALY_WEB_CONTENT_TYPE_V1_JSON", ANOMALY_WEB_CONTENT_TYPE_V1_JSON},
         {"ANOMALY_WEB_CONTENT_TYPE_V1_TEXT", ANOMALY_WEB_CONTENT_TYPE_V1_TEXT}}, false);
    AppendEnum(
        output,
        "AnomalyStatusCodeV1",
        sizeof(AnomalyStatusCodeV1),
        alignof(AnomalyStatusCodeV1),
        {{"ANOMALY_STATUS_V1_OK", ANOMALY_STATUS_V1_OK},
         {"ANOMALY_STATUS_V1_INVALID_ARGUMENT", ANOMALY_STATUS_V1_INVALID_ARGUMENT},
         {"ANOMALY_STATUS_V1_UNAVAILABLE", ANOMALY_STATUS_V1_UNAVAILABLE},
         {"ANOMALY_STATUS_V1_NOT_FOUND", ANOMALY_STATUS_V1_NOT_FOUND},
         {"ANOMALY_STATUS_V1_BUFFER_TOO_SMALL", ANOMALY_STATUS_V1_BUFFER_TOO_SMALL},
         {"ANOMALY_STATUS_V1_FAILED", ANOMALY_STATUS_V1_FAILED},
         {"ANOMALY_STATUS_V1_TIMEOUT", ANOMALY_STATUS_V1_TIMEOUT},
         {"ANOMALY_STATUS_V1_PERMISSION_DENIED", ANOMALY_STATUS_V1_PERMISSION_DENIED},
         {"ANOMALY_STATUS_V1_CONFLICT", ANOMALY_STATUS_V1_CONFLICT},
         {"ANOMALY_STATUS_V1_CANCELLED", ANOMALY_STATUS_V1_CANCELLED}},
        false);
    AppendEnum(output, "AnomalyModHotStateV1", sizeof(AnomalyModHotStateV1), alignof(AnomalyModHotStateV1),
        {{"ANOMALY_MOD_HOT_V1_UNKNOWN", ANOMALY_MOD_HOT_V1_UNKNOWN},
         {"ANOMALY_MOD_HOT_V1_APPLIED", ANOMALY_MOD_HOT_V1_APPLIED},
         {"ANOMALY_MOD_HOT_V1_RELOAD_REQUIRED", ANOMALY_MOD_HOT_V1_RELOAD_REQUIRED},
         {"ANOMALY_MOD_HOT_V1_FAILED", ANOMALY_MOD_HOT_V1_FAILED}}, false);
    AppendEnum(
        output,
        "AnomalyFeatureStateV1",
        sizeof(AnomalyFeatureStateV1),
        alignof(AnomalyFeatureStateV1),
        {{"ANOMALY_FEATURE_V1_UNAVAILABLE", ANOMALY_FEATURE_V1_UNAVAILABLE},
         {"ANOMALY_FEATURE_V1_AVAILABLE", ANOMALY_FEATURE_V1_AVAILABLE}},
        false);
    AppendEnum(
        output,
        "AnomalyJsonKindV1",
        sizeof(AnomalyJsonKindV1),
        alignof(AnomalyJsonKindV1),
        {{"ANOMALY_JSON_V1_NULL", ANOMALY_JSON_V1_NULL},
         {"ANOMALY_JSON_V1_BOOLEAN", ANOMALY_JSON_V1_BOOLEAN},
         {"ANOMALY_JSON_V1_NUMBER", ANOMALY_JSON_V1_NUMBER},
         {"ANOMALY_JSON_V1_STRING", ANOMALY_JSON_V1_STRING},
         {"ANOMALY_JSON_V1_ARRAY", ANOMALY_JSON_V1_ARRAY},
         {"ANOMALY_JSON_V1_OBJECT", ANOMALY_JSON_V1_OBJECT}},
        false);
    AppendEnum(
        output,
        "AnomalyUe5AhudFrameFlagsV1",
        sizeof(AnomalyUe5AhudFrameFlagsV1),
        alignof(AnomalyUe5AhudFrameFlagsV1),
        {{"ANOMALY_UE5_AHUD_FRAME_V1_NONE", ANOMALY_UE5_AHUD_FRAME_V1_NONE}},
        false);
    AppendEnum(
        output,
        "AnomalyNteSessionStateV1",
        sizeof(AnomalyNteSessionStateV1),
        alignof(AnomalyNteSessionStateV1),
        {{"ANOMALY_NTE_SESSION_V1_UNKNOWN", ANOMALY_NTE_SESSION_V1_UNKNOWN},
         {"ANOMALY_NTE_SESSION_V1_LOADING", ANOMALY_NTE_SESSION_V1_LOADING},
         {"ANOMALY_NTE_SESSION_V1_WORLD_READY", ANOMALY_NTE_SESSION_V1_WORLD_READY}},
        false);
    AppendEnum(
        output,
        "AnomalyNteSessionEventKindV1",
        sizeof(AnomalyNteSessionEventKindV1),
        alignof(AnomalyNteSessionEventKindV1),
        {{"ANOMALY_NTE_SESSION_EVENT_V1_NONE", ANOMALY_NTE_SESSION_EVENT_V1_NONE},
         {"ANOMALY_NTE_SESSION_EVENT_V1_WORLD_READY", ANOMALY_NTE_SESSION_EVENT_V1_WORLD_READY},
         {"ANOMALY_NTE_SESSION_EVENT_V1_WORLD_CHANGED", ANOMALY_NTE_SESSION_EVENT_V1_WORLD_CHANGED},
         {"ANOMALY_NTE_SESSION_EVENT_V1_WORLD_UNAVAILABLE", ANOMALY_NTE_SESSION_EVENT_V1_WORLD_UNAVAILABLE}},
        false);
    AppendEnum(
        output,
        "AnomalyNteMapLandmarkFlagsV1",
        sizeof(AnomalyNteMapLandmarkFlagsV1),
        alignof(AnomalyNteMapLandmarkFlagsV1),
        {{"ANOMALY_NTE_MAP_LANDMARK_V1_VALID", ANOMALY_NTE_MAP_LANDMARK_V1_VALID},
         {"ANOMALY_NTE_MAP_LANDMARK_V1_DESTINATION_OVERRIDDEN",
             ANOMALY_NTE_MAP_LANDMARK_V1_DESTINATION_OVERRIDDEN}},
        false);
    AppendEnum(
        output,
        "AnomalyNteMapLandmarkTransferModeV1",
        sizeof(AnomalyNteMapLandmarkTransferModeV1),
        alignof(AnomalyNteMapLandmarkTransferModeV1),
        {{"ANOMALY_NTE_MAP_LANDMARK_TRANSFER_V1_NORMAL",
             ANOMALY_NTE_MAP_LANDMARK_TRANSFER_V1_NORMAL},
         {"ANOMALY_NTE_MAP_LANDMARK_TRANSFER_V1_SELLING_INDULGENCES",
             ANOMALY_NTE_MAP_LANDMARK_TRANSFER_V1_SELLING_INDULGENCES}},
        false);
    AppendEnum(
        output,
        "AnomalyNteEscMenuButtonFlagsV1",
        sizeof(AnomalyNteEscMenuButtonFlagsV1),
        alignof(AnomalyNteEscMenuButtonFlagsV1),
        {{"ANOMALY_NTE_ESC_MENU_BUTTON_V1_NONE", ANOMALY_NTE_ESC_MENU_BUTTON_V1_NONE}},
        false);
    AppendEnum(
        output,
        "AnomalyNteEscMenuButtonResultV1",
        sizeof(AnomalyNteEscMenuButtonResultV1),
        alignof(AnomalyNteEscMenuButtonResultV1),
        {{"ANOMALY_NTE_ESC_MENU_BUTTON_RESULT_V1_NONE",
             ANOMALY_NTE_ESC_MENU_BUTTON_RESULT_V1_NONE},
         {"ANOMALY_NTE_ESC_MENU_BUTTON_RESULT_V1_EXPAND_ANOMALY",
             ANOMALY_NTE_ESC_MENU_BUTTON_RESULT_V1_EXPAND_ANOMALY}},
        false);
    AppendEnum(
        output,
        "AnomalyNteEscMenuButtonIconFormatV1",
        sizeof(AnomalyNteEscMenuButtonIconFormatV1),
        alignof(AnomalyNteEscMenuButtonIconFormatV1),
        {{"ANOMALY_NTE_ESC_MENU_BUTTON_ICON_V1_NONE",
             ANOMALY_NTE_ESC_MENU_BUTTON_ICON_V1_NONE},
         {"ANOMALY_NTE_ESC_MENU_BUTTON_ICON_V1_PNG",
             ANOMALY_NTE_ESC_MENU_BUTTON_ICON_V1_PNG}},
        false);
    AppendEnum(
        output,
        "AnomalyEspBoxFlagsV1",
        sizeof(AnomalyEspBoxFlagsV1),
        alignof(AnomalyEspBoxFlagsV1),
        {{"ANOMALY_ESP_BOX_V1_NONE", ANOMALY_ESP_BOX_V1_NONE},
         {"ANOMALY_ESP_BOX_V1_OUTLINE", ANOMALY_ESP_BOX_V1_OUTLINE}},
        false);
    AppendEnum(
        output,
        "AnomalyNtePickupStateV1",
        sizeof(AnomalyNtePickupStateV1),
        alignof(AnomalyNtePickupStateV1),
        {{"ANOMALY_NTE_PICKUP_V1_IDLE", ANOMALY_NTE_PICKUP_V1_IDLE},
         {"ANOMALY_NTE_PICKUP_V1_QUEUED", ANOMALY_NTE_PICKUP_V1_QUEUED},
         {"ANOMALY_NTE_PICKUP_V1_CHECKING", ANOMALY_NTE_PICKUP_V1_CHECKING},
         {"ANOMALY_NTE_PICKUP_V1_COMPLETE", ANOMALY_NTE_PICKUP_V1_COMPLETE}},
        false);
    AppendEnum(
        output,
        "AnomalyNteUiButtonKindV1",
        sizeof(AnomalyNteUiButtonKindV1),
        alignof(AnomalyNteUiButtonKindV1),
        {{"ANOMALY_NTE_UI_BUTTON_KIND_V1_UMG", ANOMALY_NTE_UI_BUTTON_KIND_V1_UMG},
         {"ANOMALY_NTE_UI_BUTTON_KIND_V1_COMMON", ANOMALY_NTE_UI_BUTTON_KIND_V1_COMMON},
         {"ANOMALY_NTE_UI_BUTTON_KIND_V1_HTUI", ANOMALY_NTE_UI_BUTTON_KIND_V1_HTUI},
         {"ANOMALY_NTE_UI_BUTTON_KIND_V1_RADIO", ANOMALY_NTE_UI_BUTTON_KIND_V1_RADIO},
         {"ANOMALY_NTE_UI_BUTTON_KIND_V1_LIST_ENTRY", ANOMALY_NTE_UI_BUTTON_KIND_V1_LIST_ENTRY}},
        false);
    AppendEnum(
        output,
        "AnomalyNteUiButtonCategoryV1",
        sizeof(AnomalyNteUiButtonCategoryV1),
        alignof(AnomalyNteUiButtonCategoryV1),
        {{"ANOMALY_NTE_UI_BUTTON_CATEGORY_V1_CLICKABLE", ANOMALY_NTE_UI_BUTTON_CATEGORY_V1_CLICKABLE},
         {"ANOMALY_NTE_UI_BUTTON_CATEGORY_V1_BLOCKED", ANOMALY_NTE_UI_BUTTON_CATEGORY_V1_BLOCKED},
         {"ANOMALY_NTE_UI_BUTTON_CATEGORY_V1_HIDDEN", ANOMALY_NTE_UI_BUTTON_CATEGORY_V1_HIDDEN}},
        false);
    AppendEnum(
        output,
        "AnomalyNteUiButtonRequestKindV1",
        sizeof(AnomalyNteUiButtonRequestKindV1),
        alignof(AnomalyNteUiButtonRequestKindV1),
        {{"ANOMALY_NTE_UI_BUTTON_REQUEST_V1_SCAN", ANOMALY_NTE_UI_BUTTON_REQUEST_V1_SCAN},
         {"ANOMALY_NTE_UI_BUTTON_REQUEST_V1_PICK", ANOMALY_NTE_UI_BUTTON_REQUEST_V1_PICK},
         {"ANOMALY_NTE_UI_BUTTON_REQUEST_V1_CLICK", ANOMALY_NTE_UI_BUTTON_REQUEST_V1_CLICK}},
        false);
    AppendEnum(
        output,
        "AnomalyNteUiButtonRequestStateV1",
        sizeof(AnomalyNteUiButtonRequestStateV1),
        alignof(AnomalyNteUiButtonRequestStateV1),
        {{"ANOMALY_NTE_UI_BUTTON_REQUEST_V1_QUEUED", ANOMALY_NTE_UI_BUTTON_REQUEST_V1_QUEUED},
         {"ANOMALY_NTE_UI_BUTTON_REQUEST_V1_RUNNING", ANOMALY_NTE_UI_BUTTON_REQUEST_V1_RUNNING},
         {"ANOMALY_NTE_UI_BUTTON_REQUEST_V1_COMPLETE", ANOMALY_NTE_UI_BUTTON_REQUEST_V1_COMPLETE}},
        false);
    AppendEnum(
        output,
        "AnomalyNteEntityFlagsV1",
        sizeof(AnomalyNteEntityFlagsV1),
        alignof(AnomalyNteEntityFlagsV1),
        {{"ANOMALY_NTE_ENTITY_V1_NONE", ANOMALY_NTE_ENTITY_V1_NONE},
         {"ANOMALY_NTE_ENTITY_V1_STATIC", ANOMALY_NTE_ENTITY_V1_STATIC},
         {"ANOMALY_NTE_ENTITY_V1_STATIONARY", ANOMALY_NTE_ENTITY_V1_STATIONARY},
         {"ANOMALY_NTE_ENTITY_V1_MOVABLE", ANOMALY_NTE_ENTITY_V1_MOVABLE},
         {"ANOMALY_NTE_ENTITY_V1_LOCAL_PLAYER", ANOMALY_NTE_ENTITY_V1_LOCAL_PLAYER}},
        false);
    AppendEnum(
        output,
        "AnomalyNteCombatDirectionV1",
        sizeof(AnomalyNteCombatDirectionV1),
        alignof(AnomalyNteCombatDirectionV1),
        {{"ANOMALY_NTE_COMBAT_DIRECTION_V1_ANY", ANOMALY_NTE_COMBAT_DIRECTION_V1_ANY},
         {"ANOMALY_NTE_COMBAT_DIRECTION_V1_AS_ATTACKER",
          ANOMALY_NTE_COMBAT_DIRECTION_V1_AS_ATTACKER},
         {"ANOMALY_NTE_COMBAT_DIRECTION_V1_AS_VICTIM",
          ANOMALY_NTE_COMBAT_DIRECTION_V1_AS_VICTIM}},
        false);
    AppendEnum(
        output,
        "AnomalyNotificationSeverityV1",
        sizeof(AnomalyNotificationSeverityV1),
        alignof(AnomalyNotificationSeverityV1),
        {{"ANOMALY_NOTIFICATION_V1_INFO", ANOMALY_NOTIFICATION_V1_INFO},
         {"ANOMALY_NOTIFICATION_V1_WARNING", ANOMALY_NOTIFICATION_V1_WARNING},
         {"ANOMALY_NOTIFICATION_V1_ERROR", ANOMALY_NOTIFICATION_V1_ERROR}},
        false);
    AppendEnum(
        output,
        "AnomalySignatureMemberAccessV2",
        sizeof(AnomalySignatureMemberAccessV2),
        alignof(AnomalySignatureMemberAccessV2),
        {{"ANOMALY_SIGNATURE_MEMBER_READ_V2", ANOMALY_SIGNATURE_MEMBER_READ_V2},
         {"ANOMALY_SIGNATURE_MEMBER_WRITE_V2", ANOMALY_SIGNATURE_MEMBER_WRITE_V2},
         {"ANOMALY_SIGNATURE_MEMBER_ADDRESS_V2", ANOMALY_SIGNATURE_MEMBER_ADDRESS_V2}},
        false);
    AppendEnum(
        output,
        "AnomalyHookKindV1",
        sizeof(AnomalyHookKindV1),
        alignof(AnomalyHookKindV1),
        {{"ANOMALY_HOOK_V1_FUNCTION", ANOMALY_HOOK_V1_FUNCTION},
         {"ANOMALY_HOOK_V1_IAT", ANOMALY_HOOK_V1_IAT},
         {"ANOMALY_HOOK_V1_EXPORT", ANOMALY_HOOK_V1_EXPORT},
         {"ANOMALY_HOOK_V1_VTABLE", ANOMALY_HOOK_V1_VTABLE}},
        false);
    AppendEnum(
        output,
        "AnomalyUiFrameStateV1",
        sizeof(AnomalyUiFrameStateV1),
        alignof(AnomalyUiFrameStateV1),
        {{"ANOMALY_UI_FRAME_V1_NONE", ANOMALY_UI_FRAME_V1_NONE},
         {"ANOMALY_UI_FRAME_V1_ITEM_HOVERED", ANOMALY_UI_FRAME_V1_ITEM_HOVERED},
         {"ANOMALY_UI_FRAME_V1_WINDOW_FOCUSED", ANOMALY_UI_FRAME_V1_WINDOW_FOCUSED},
         {"ANOMALY_UI_FRAME_V1_ITEM_ACTIVE", ANOMALY_UI_FRAME_V1_ITEM_ACTIVE},
         {"ANOMALY_UI_FRAME_V1_WANT_CAPTURE_MOUSE", ANOMALY_UI_FRAME_V1_WANT_CAPTURE_MOUSE},
         {"ANOMALY_UI_FRAME_V1_WANT_CAPTURE_KEYBOARD",
          ANOMALY_UI_FRAME_V1_WANT_CAPTURE_KEYBOARD},
         {"ANOMALY_UI_FRAME_V1_WANT_TEXT_INPUT", ANOMALY_UI_FRAME_V1_WANT_TEXT_INPUT}},
        false);
    AppendEnum(
        output,
        "AnomalyUiTextInputFlagsV1",
        sizeof(AnomalyUiTextInputFlagsV1),
        alignof(AnomalyUiTextInputFlagsV1),
        {{"ANOMALY_UI_TEXT_INPUT_V1_NONE", ANOMALY_UI_TEXT_INPUT_V1_NONE},
         {"ANOMALY_UI_TEXT_INPUT_V1_DIGITS", ANOMALY_UI_TEXT_INPUT_V1_DIGITS},
         {"ANOMALY_UI_TEXT_INPUT_V1_PASSWORD", ANOMALY_UI_TEXT_INPUT_V1_PASSWORD}},
        false);
    AppendEnum(
        output,
        "AnomalyUiTableFlagsV1",
        sizeof(AnomalyUiTableFlagsV1),
        alignof(AnomalyUiTableFlagsV1),
        {{"ANOMALY_UI_TABLE_V1_NONE", ANOMALY_UI_TABLE_V1_NONE},
         {"ANOMALY_UI_TABLE_V1_SIZING_FIXED_FIT",
          ANOMALY_UI_TABLE_V1_SIZING_FIXED_FIT},
         {"ANOMALY_UI_TABLE_V1_SIZING_STRETCH_PROP",
          ANOMALY_UI_TABLE_V1_SIZING_STRETCH_PROP}},
        false);
    AppendEnum(
        output,
        "AnomalyUiChildFlagsV1",
        sizeof(AnomalyUiChildFlagsV1),
        alignof(AnomalyUiChildFlagsV1),
        {{"ANOMALY_UI_CHILD_V1_NONE", ANOMALY_UI_CHILD_V1_NONE},
         {"ANOMALY_UI_CHILD_V1_AUTO_RESIZE_Y", ANOMALY_UI_CHILD_V1_AUTO_RESIZE_Y}},
        false);
    AppendEnum(
        output,
        "AnomalyUiTabBarFlagsV1",
        sizeof(AnomalyUiTabBarFlagsV1),
        alignof(AnomalyUiTabBarFlagsV1),
        {{"ANOMALY_UI_TAB_BAR_V1_NONE", ANOMALY_UI_TAB_BAR_V1_NONE},
         {"ANOMALY_UI_TAB_BAR_V1_REORDERABLE", ANOMALY_UI_TAB_BAR_V1_REORDERABLE},
         {"ANOMALY_UI_TAB_BAR_V1_AUTO_SELECT_NEW_TABS",
          ANOMALY_UI_TAB_BAR_V1_AUTO_SELECT_NEW_TABS},
         {"ANOMALY_UI_TAB_BAR_V1_NO_TAB_LIST_SCROLLING_BUTTONS",
          ANOMALY_UI_TAB_BAR_V1_NO_TAB_LIST_SCROLLING_BUTTONS},
         {"ANOMALY_UI_TAB_BAR_V1_NO_TOOLTIP", ANOMALY_UI_TAB_BAR_V1_NO_TOOLTIP},
         {"ANOMALY_UI_TAB_BAR_V1_FITTING_POLICY_RESIZE_DOWN",
          ANOMALY_UI_TAB_BAR_V1_FITTING_POLICY_RESIZE_DOWN},
         {"ANOMALY_UI_TAB_BAR_V1_FITTING_POLICY_SCROLL",
          ANOMALY_UI_TAB_BAR_V1_FITTING_POLICY_SCROLL}},
        false);
    AppendEnum(
        output,
        "AnomalyUiTabItemFlagsV1",
        sizeof(AnomalyUiTabItemFlagsV1),
        alignof(AnomalyUiTabItemFlagsV1),
        {{"ANOMALY_UI_TAB_ITEM_V1_NONE", ANOMALY_UI_TAB_ITEM_V1_NONE},
         {"ANOMALY_UI_TAB_ITEM_V1_UNSAVED_DOCUMENT",
          ANOMALY_UI_TAB_ITEM_V1_UNSAVED_DOCUMENT},
         {"ANOMALY_UI_TAB_ITEM_V1_SET_SELECTED", ANOMALY_UI_TAB_ITEM_V1_SET_SELECTED},
         {"ANOMALY_UI_TAB_ITEM_V1_NO_CLOSE_WITH_MIDDLE_MOUSE_BUTTON",
          ANOMALY_UI_TAB_ITEM_V1_NO_CLOSE_WITH_MIDDLE_MOUSE_BUTTON},
         {"ANOMALY_UI_TAB_ITEM_V1_NO_PUSH_ID", ANOMALY_UI_TAB_ITEM_V1_NO_PUSH_ID},
         {"ANOMALY_UI_TAB_ITEM_V1_NO_TOOLTIP", ANOMALY_UI_TAB_ITEM_V1_NO_TOOLTIP}},
        false);
    AppendEnum(
        output,
        "AnomalyUiGlassVariantV1",
        sizeof(AnomalyUiGlassVariantV1),
        alignof(AnomalyUiGlassVariantV1),
        {{"ANOMALY_UI_GLASS_V1_REGULAR", ANOMALY_UI_GLASS_V1_REGULAR},
         {"ANOMALY_UI_GLASS_V1_CLEAR", ANOMALY_UI_GLASS_V1_CLEAR},
         {"ANOMALY_UI_GLASS_V1_MATERIAL", ANOMALY_UI_GLASS_V1_MATERIAL},
         {"ANOMALY_UI_GLASS_V1_THUMB", ANOMALY_UI_GLASS_V1_THUMB}},
        false);
    AppendEnum(
        output,
        "AnomalyUiGlassFlagsV1",
        sizeof(AnomalyUiGlassFlagsV1),
        alignof(AnomalyUiGlassFlagsV1),
        {{"ANOMALY_UI_GLASS_V1_NONE", ANOMALY_UI_GLASS_V1_NONE},
         {"ANOMALY_UI_GLASS_V1_NO_SHADOW", ANOMALY_UI_GLASS_V1_NO_SHADOW},
         {"ANOMALY_UI_GLASS_V1_NO_RIM", ANOMALY_UI_GLASS_V1_NO_RIM}},
        false);
    AppendEnum(
        output,
        "AnomalyWindowFlagsV1",
        sizeof(AnomalyWindowFlagsV1),
        alignof(AnomalyWindowFlagsV1),
        {{"ANOMALY_WINDOW_V1_NONE", ANOMALY_WINDOW_V1_NONE},
         {"ANOMALY_WINDOW_V1_NO_SAVED_SETTINGS", ANOMALY_WINDOW_V1_NO_SAVED_SETTINGS},
         {"ANOMALY_WINDOW_V1_NO_COLLAPSE", ANOMALY_WINDOW_V1_NO_COLLAPSE}},
        false);
    AppendEnum(
        output,
        "AnomalyGlyphRangeV1",
        sizeof(AnomalyGlyphRangeV1),
        alignof(AnomalyGlyphRangeV1),
        {{"ANOMALY_GLYPH_RANGE_V1_DEFAULT", ANOMALY_GLYPH_RANGE_V1_DEFAULT},
         {"ANOMALY_GLYPH_RANGE_V1_LATIN", ANOMALY_GLYPH_RANGE_V1_LATIN},
         {"ANOMALY_GLYPH_RANGE_V1_CYRILLIC", ANOMALY_GLYPH_RANGE_V1_CYRILLIC},
         {"ANOMALY_GLYPH_RANGE_V1_JAPANESE", ANOMALY_GLYPH_RANGE_V1_JAPANESE},
         {"ANOMALY_GLYPH_RANGE_V1_CHINESE_FULL", ANOMALY_GLYPH_RANGE_V1_CHINESE_FULL},
         {"ANOMALY_GLYPH_RANGE_V1_PRIVATE_USE", ANOMALY_GLYPH_RANGE_V1_PRIVATE_USE}},
        false);
    AppendEnum(
        output,
        "AnomalyFontStateFlagsV1",
        sizeof(AnomalyFontStateFlagsV1),
        alignof(AnomalyFontStateFlagsV1),
        {{"ANOMALY_FONT_STATE_V1_NONE", ANOMALY_FONT_STATE_V1_NONE},
         {"ANOMALY_FONT_STATE_V1_QUEUED", ANOMALY_FONT_STATE_V1_QUEUED},
         {"ANOMALY_FONT_STATE_V1_READY", ANOMALY_FONT_STATE_V1_READY},
         {"ANOMALY_FONT_STATE_V1_FAILED", ANOMALY_FONT_STATE_V1_FAILED},
         {"ANOMALY_FONT_STATE_V1_STALE_DEVICE", ANOMALY_FONT_STATE_V1_STALE_DEVICE}},
        false);
    AppendEnum(
        output,
        "AnomalyTextureFormatV1",
        sizeof(AnomalyTextureFormatV1),
        alignof(AnomalyTextureFormatV1),
        {{"ANOMALY_TEXTURE_FORMAT_V1_AUTO", ANOMALY_TEXTURE_FORMAT_V1_AUTO},
         {"ANOMALY_TEXTURE_FORMAT_V1_RGBA8", ANOMALY_TEXTURE_FORMAT_V1_RGBA8}},
        false);
    AppendEnum(
        output,
        "AnomalyGpuTextureFlagsV1",
        sizeof(AnomalyGpuTextureFlagsV1),
        alignof(AnomalyGpuTextureFlagsV1),
        {{"ANOMALY_GPU_TEXTURE_V1_NONE", ANOMALY_GPU_TEXTURE_V1_NONE},
         {"ANOMALY_GPU_TEXTURE_V1_FORCE_OPAQUE", ANOMALY_GPU_TEXTURE_V1_FORCE_OPAQUE}},
        false);
    AppendEnum(
        output,
        "AnomalyTextureStateFlagsV1",
        sizeof(AnomalyTextureStateFlagsV1),
        alignof(AnomalyTextureStateFlagsV1),
        {{"ANOMALY_TEXTURE_STATE_V1_NONE", ANOMALY_TEXTURE_STATE_V1_NONE},
         {"ANOMALY_TEXTURE_STATE_V1_QUEUED", ANOMALY_TEXTURE_STATE_V1_QUEUED},
         {"ANOMALY_TEXTURE_STATE_V1_READY", ANOMALY_TEXTURE_STATE_V1_READY},
         {"ANOMALY_TEXTURE_STATE_V1_FAILED", ANOMALY_TEXTURE_STATE_V1_FAILED},
         {"ANOMALY_TEXTURE_STATE_V1_STALE_DEVICE", ANOMALY_TEXTURE_STATE_V1_STALE_DEVICE}},
        false);
    AppendEnum(
        output,
        "AnomalyInputModifiersV1",
        sizeof(AnomalyInputModifiersV1),
        alignof(AnomalyInputModifiersV1),
        {{"ANOMALY_INPUT_MODIFIER_V1_NONE", ANOMALY_INPUT_MODIFIER_V1_NONE},
         {"ANOMALY_INPUT_MODIFIER_V1_SHIFT", ANOMALY_INPUT_MODIFIER_V1_SHIFT},
         {"ANOMALY_INPUT_MODIFIER_V1_CONTROL", ANOMALY_INPUT_MODIFIER_V1_CONTROL},
         {"ANOMALY_INPUT_MODIFIER_V1_ALT", ANOMALY_INPUT_MODIFIER_V1_ALT},
         {"ANOMALY_INPUT_MODIFIER_V1_SUPER", ANOMALY_INPUT_MODIFIER_V1_SUPER}},
        false);
    AppendEnum(
        output,
        "AnomalyInputCaptureFlagsV1",
        sizeof(AnomalyInputCaptureFlagsV1),
        alignof(AnomalyInputCaptureFlagsV1),
        {{"ANOMALY_INPUT_CAPTURE_V1_NONE", ANOMALY_INPUT_CAPTURE_V1_NONE},
         {"ANOMALY_INPUT_CAPTURE_V1_MOUSE", ANOMALY_INPUT_CAPTURE_V1_MOUSE},
         {"ANOMALY_INPUT_CAPTURE_V1_KEYBOARD", ANOMALY_INPUT_CAPTURE_V1_KEYBOARD},
         {"ANOMALY_INPUT_CAPTURE_V1_TEXT", ANOMALY_INPUT_CAPTURE_V1_TEXT}},
        false);
    AppendEnum(
        output,
        "AnomalyHotkeyFlagsV1",
        sizeof(AnomalyHotkeyFlagsV1),
        alignof(AnomalyHotkeyFlagsV1),
        {{"ANOMALY_HOTKEY_V1_NONE", ANOMALY_HOTKEY_V1_NONE},
         {"ANOMALY_HOTKEY_V1_ALLOW_EXTRA_MODIFIERS",
          ANOMALY_HOTKEY_V1_ALLOW_EXTRA_MODIFIERS},
         {"ANOMALY_HOTKEY_V1_ALLOW_WHILE_UI_CAPTURED",
          ANOMALY_HOTKEY_V1_ALLOW_WHILE_UI_CAPTURED},
         {"ANOMALY_HOTKEY_V1_ONLY_WHILE_UI_CAPTURED",
          ANOMALY_HOTKEY_V1_ONLY_WHILE_UI_CAPTURED}},
        false);
    AppendEnum(
        output,
        "AnomalyCoreLogLevelV1",
        sizeof(AnomalyCoreLogLevelV1),
        alignof(AnomalyCoreLogLevelV1),
        {{"ANOMALY_CORE_LOG_LEVEL_V1_TRACE", ANOMALY_CORE_LOG_LEVEL_V1_TRACE},
         {"ANOMALY_CORE_LOG_LEVEL_V1_INFO", ANOMALY_CORE_LOG_LEVEL_V1_INFO},
         {"ANOMALY_CORE_LOG_LEVEL_V1_WARNING", ANOMALY_CORE_LOG_LEVEL_V1_WARNING},
         {"ANOMALY_CORE_LOG_LEVEL_V1_ERROR", ANOMALY_CORE_LOG_LEVEL_V1_ERROR}},
        false);
    AppendEnum(
        output,
        "AnomalyIpcModeV1",
        sizeof(AnomalyIpcModeV1),
        alignof(AnomalyIpcModeV1),
        {{"ANOMALY_IPC_MODE_V1_SYNC_REQUEST", ANOMALY_IPC_MODE_V1_SYNC_REQUEST},
         {"ANOMALY_IPC_MODE_V1_ASYNC_REQUEST", ANOMALY_IPC_MODE_V1_ASYNC_REQUEST},
         {"ANOMALY_IPC_MODE_V1_EVENT", ANOMALY_IPC_MODE_V1_EVENT}},
        false);
    AppendEnum(
        output,
        "AnomalyIpcAffinityV1",
        sizeof(AnomalyIpcAffinityV1),
        alignof(AnomalyIpcAffinityV1),
        {{"ANOMALY_IPC_AFFINITY_V1_CALLER", ANOMALY_IPC_AFFINITY_V1_CALLER},
         {"ANOMALY_IPC_AFFINITY_V1_WORKER", ANOMALY_IPC_AFFINITY_V1_WORKER},
         {"ANOMALY_IPC_AFFINITY_V1_LIFECYCLE", ANOMALY_IPC_AFFINITY_V1_LIFECYCLE},
         {"ANOMALY_IPC_AFFINITY_V1_GAME", ANOMALY_IPC_AFFINITY_V1_GAME},
         {"ANOMALY_IPC_AFFINITY_V1_RENDER", ANOMALY_IPC_AFFINITY_V1_RENDER}},
        false);
    AppendEnum(
        output,
        "AnomalyIpcReentrancyV1",
        sizeof(AnomalyIpcReentrancyV1),
        alignof(AnomalyIpcReentrancyV1),
        {{"ANOMALY_IPC_REENTRANCY_V1_REJECT", ANOMALY_IPC_REENTRANCY_V1_REJECT},
         {"ANOMALY_IPC_REENTRANCY_V1_ALLOW", ANOMALY_IPC_REENTRANCY_V1_ALLOW}},
        false);
    AppendEnum(
        output,
        "AnomalyIpcErrorV1",
        sizeof(AnomalyIpcErrorV1),
        alignof(AnomalyIpcErrorV1),
        {{"ANOMALY_IPC_ERROR_V1_NONE", ANOMALY_IPC_ERROR_V1_NONE},
         {"ANOMALY_IPC_ERROR_V1_PROVIDER_MISSING", ANOMALY_IPC_ERROR_V1_PROVIDER_MISSING},
         {"ANOMALY_IPC_ERROR_V1_VERSION_MISMATCH", ANOMALY_IPC_ERROR_V1_VERSION_MISMATCH},
         {"ANOMALY_IPC_ERROR_V1_SCHEMA_MISMATCH", ANOMALY_IPC_ERROR_V1_SCHEMA_MISMATCH},
         {"ANOMALY_IPC_ERROR_V1_MODE_UNAVAILABLE", ANOMALY_IPC_ERROR_V1_MODE_UNAVAILABLE},
         {"ANOMALY_IPC_ERROR_V1_TIMEOUT", ANOMALY_IPC_ERROR_V1_TIMEOUT},
         {"ANOMALY_IPC_ERROR_V1_REENTRANT_CYCLE", ANOMALY_IPC_ERROR_V1_REENTRANT_CYCLE},
         {"ANOMALY_IPC_ERROR_V1_QUEUE_FULL", ANOMALY_IPC_ERROR_V1_QUEUE_FULL},
         {"ANOMALY_IPC_ERROR_V1_STALE_GENERATION", ANOMALY_IPC_ERROR_V1_STALE_GENERATION},
         {"ANOMALY_IPC_ERROR_V1_DEPENDENCY_REQUIRED", ANOMALY_IPC_ERROR_V1_DEPENDENCY_REQUIRED}},
        true);
    output.append("  },\n");

    output.append("  \"structs\": {\n");
    AppendStruct(
        output,
        "AnomalyStringViewV1",
        sizeof(AnomalyStringViewV1),
        alignof(AnomalyStringViewV1),
        {{"data", offsetof(AnomalyStringViewV1, data)}, {"size", offsetof(AnomalyStringViewV1, size)}},
        false);
    AppendStruct(
        output,
        "AnomalyByteSpanV1",
        sizeof(AnomalyByteSpanV1),
        alignof(AnomalyByteSpanV1),
        {{"data", offsetof(AnomalyByteSpanV1, data)}, {"size", offsetof(AnomalyByteSpanV1, size)}},
        false);
    AppendStruct(
        output,
        "AnomalyMutableByteSpanV1",
        sizeof(AnomalyMutableByteSpanV1),
        alignof(AnomalyMutableByteSpanV1),
        {{"data", offsetof(AnomalyMutableByteSpanV1, data)},
         {"size", offsetof(AnomalyMutableByteSpanV1, size)}},
        false);
    AppendStruct(
        output,
        "AnomalyStatusV1",
        sizeof(AnomalyStatusV1),
        alignof(AnomalyStatusV1),
        {{"code", offsetof(AnomalyStatusV1, code)},
         {"reserved", offsetof(AnomalyStatusV1, reserved)},
         {"message", offsetof(AnomalyStatusV1, message)}},
        false);
    AppendStruct(
        output,
        "AnomalyAllocatorV1",
        sizeof(AnomalyAllocatorV1),
        alignof(AnomalyAllocatorV1),
        {{"struct_size", offsetof(AnomalyAllocatorV1, struct_size)},
         {"reserved", offsetof(AnomalyAllocatorV1, reserved)},
         {"user", offsetof(AnomalyAllocatorV1, user)},
         {"allocate", offsetof(AnomalyAllocatorV1, allocate)},
         {"reallocate", offsetof(AnomalyAllocatorV1, reallocate)},
         {"release", offsetof(AnomalyAllocatorV1, release)}},
        false);
    AppendStruct(
        output,
        "AnomalyGenerationHandleV1",
        sizeof(AnomalyGenerationHandleV1),
        alignof(AnomalyGenerationHandleV1),
        {{"id", offsetof(AnomalyGenerationHandleV1, id)},
         {"generation", offsetof(AnomalyGenerationHandleV1, generation)}},
        false);
    AppendStruct(
        output,
        "AnomalyHostApiV1",
        sizeof(AnomalyHostApiV1),
        alignof(AnomalyHostApiV1),
        {{"struct_size", offsetof(AnomalyHostApiV1, struct_size)},
         {"api_major", offsetof(AnomalyHostApiV1, api_major)},
         {"api_minor", offsetof(AnomalyHostApiV1, api_minor)},
         {"host_context", offsetof(AnomalyHostApiV1, host_context)},
         {"allocator", offsetof(AnomalyHostApiV1, allocator)},
         {"query_service", offsetof(AnomalyHostApiV1, query_service)}},
        false);
    AppendStruct(
        output,
        "AnomalyPluginDescriptorV1",
        sizeof(AnomalyPluginDescriptorV1),
        alignof(AnomalyPluginDescriptorV1),
        {{"struct_size", offsetof(AnomalyPluginDescriptorV1, struct_size)},
         {"api_major", offsetof(AnomalyPluginDescriptorV1, api_major)},
         {"api_minor", offsetof(AnomalyPluginDescriptorV1, api_minor)},
         {"id", offsetof(AnomalyPluginDescriptorV1, id)},
         {"name", offsetof(AnomalyPluginDescriptorV1, name)},
         {"author", offsetof(AnomalyPluginDescriptorV1, author)},
         {"version", offsetof(AnomalyPluginDescriptorV1, version)},
         {"on_load", offsetof(AnomalyPluginDescriptorV1, on_load)},
         {"on_start", offsetof(AnomalyPluginDescriptorV1, on_start)},
         {"on_stop", offsetof(AnomalyPluginDescriptorV1, on_stop)},
         {"on_unload", offsetof(AnomalyPluginDescriptorV1, on_unload)},
         {"on_update", offsetof(AnomalyPluginDescriptorV1, on_update)},
         {"on_draw", offsetof(AnomalyPluginDescriptorV1, on_draw)},
         {"on_overlay", offsetof(AnomalyPluginDescriptorV1, on_overlay)}},
        false);
    AppendStruct(
        output,
        "AnomalyCoreServiceV1",
        sizeof(AnomalyCoreServiceV1),
        alignof(AnomalyCoreServiceV1),
        {{"struct_size", offsetof(AnomalyCoreServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyCoreServiceV1, service_version)},
         {"user", offsetof(AnomalyCoreServiceV1, user)},
         {"log", offsetof(AnomalyCoreServiceV1, log)},
         {"read_memory", offsetof(AnomalyCoreServiceV1, read_memory)},
         {"write_memory", offsetof(AnomalyCoreServiceV1, write_memory)},
         {"plugin_directory", offsetof(AnomalyCoreServiceV1, plugin_directory)}},
        false);
    AppendStruct(
        output,
        "AnomalyPluginStateServiceV1",
        sizeof(AnomalyPluginStateServiceV1),
        alignof(AnomalyPluginStateServiceV1),
        {{"struct_size", offsetof(AnomalyPluginStateServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyPluginStateServiceV1, service_version)},
         {"user", offsetof(AnomalyPluginStateServiceV1, user)},
         {"directory", offsetof(AnomalyPluginStateServiceV1, directory)}},
        false);
    AppendStruct(
        output,
        "AnomalyRuntimeInfoV1",
        sizeof(AnomalyRuntimeInfoV1),
        alignof(AnomalyRuntimeInfoV1),
        {{"struct_size", offsetof(AnomalyRuntimeInfoV1, struct_size)},
         {"runtime_version_major", offsetof(AnomalyRuntimeInfoV1, runtime_version_major)},
         {"runtime_version_minor", offsetof(AnomalyRuntimeInfoV1, runtime_version_minor)},
         {"runtime_version_patch", offsetof(AnomalyRuntimeInfoV1, runtime_version_patch)},
         {"process_id", offsetof(AnomalyRuntimeInfoV1, process_id)},
         {"thread_id", offsetof(AnomalyRuntimeInfoV1, thread_id)},
         {"uptime_milliseconds", offsetof(AnomalyRuntimeInfoV1, uptime_milliseconds)},
         {"plugin_generation", offsetof(AnomalyRuntimeInfoV1, plugin_generation)}},
        false);
    AppendStruct(
        output,
        "AnomalyConfigServiceV1",
        sizeof(AnomalyConfigServiceV1),
        alignof(AnomalyConfigServiceV1),
        {{"struct_size", offsetof(AnomalyConfigServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyConfigServiceV1, service_version)},
         {"user", offsetof(AnomalyConfigServiceV1, user)},
         {"register_schema", offsetof(AnomalyConfigServiceV1, register_schema)},
         {"unregister_schema", offsetof(AnomalyConfigServiceV1, unregister_schema)},
         {"read", offsetof(AnomalyConfigServiceV1, read)},
         {"write_atomic", offsetof(AnomalyConfigServiceV1, write_atomic)},
         {"migrate", offsetof(AnomalyConfigServiceV1, migrate)}},
        false);
    AppendStruct(
        output,
        "AnomalyStorageServiceV1",
        sizeof(AnomalyStorageServiceV1),
        alignof(AnomalyStorageServiceV1),
        {{"struct_size", offsetof(AnomalyStorageServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyStorageServiceV1, service_version)},
         {"user", offsetof(AnomalyStorageServiceV1, user)},
         {"read", offsetof(AnomalyStorageServiceV1, read)},
         {"write_atomic", offsetof(AnomalyStorageServiceV1, write_atomic)},
         {"remove", offsetof(AnomalyStorageServiceV1, remove)}},
        false);
    AppendEnum(
        output,
        "AnomalyNteCombatEventKindV1",
        sizeof(AnomalyNteCombatEventKindV1),
        alignof(AnomalyNteCombatEventKindV1),
        {{"ANOMALY_NTE_COMBAT_EVENT_V1_DAMAGE", ANOMALY_NTE_COMBAT_EVENT_V1_DAMAGE},
         {"ANOMALY_NTE_COMBAT_EVENT_V1_HEAL", ANOMALY_NTE_COMBAT_EVENT_V1_HEAL},
         {"ANOMALY_NTE_COMBAT_EVENT_V1_BUFF_ADD", ANOMALY_NTE_COMBAT_EVENT_V1_BUFF_ADD},
         {"ANOMALY_NTE_COMBAT_EVENT_V1_BUFF_REMOVE", ANOMALY_NTE_COMBAT_EVENT_V1_BUFF_REMOVE}},
        false);
    AppendStruct(
        output,
        "AnomalyJsonServiceV1",
        sizeof(AnomalyJsonServiceV1),
        alignof(AnomalyJsonServiceV1),
        {{"struct_size", offsetof(AnomalyJsonServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyJsonServiceV1, service_version)},
         {"user", offsetof(AnomalyJsonServiceV1, user)},
         {"parse", offsetof(AnomalyJsonServiceV1, parse)},
         {"release", offsetof(AnomalyJsonServiceV1, release)},
         {"kind", offsetof(AnomalyJsonServiceV1, kind)},
         {"boolean_value", offsetof(AnomalyJsonServiceV1, boolean_value)},
         {"number_value", offsetof(AnomalyJsonServiceV1, number_value)},
         {"string_value", offsetof(AnomalyJsonServiceV1, string_value)},
         {"array_size", offsetof(AnomalyJsonServiceV1, array_size)},
         {"array_item", offsetof(AnomalyJsonServiceV1, array_item)},
         {"object_size", offsetof(AnomalyJsonServiceV1, object_size)},
         {"object_key_at", offsetof(AnomalyJsonServiceV1, object_key_at)},
         {"object_find", offsetof(AnomalyJsonServiceV1, object_find)},
         {"serialize", offsetof(AnomalyJsonServiceV1, serialize)}},
        false);
    AppendStruct(
        output,
        "AnomalyProfileServiceV1",
        sizeof(AnomalyProfileServiceV1),
        alignof(AnomalyProfileServiceV1),
        {{"struct_size", offsetof(AnomalyProfileServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyProfileServiceV1, service_version)},
         {"user", offsetof(AnomalyProfileServiceV1, user)},
         {"load", offsetof(AnomalyProfileServiceV1, load)}},
        false);
    AppendStruct(
        output,
        "AnomalyRuntimeInfoServiceV1",
        sizeof(AnomalyRuntimeInfoServiceV1),
        alignof(AnomalyRuntimeInfoServiceV1),
        {{"struct_size", offsetof(AnomalyRuntimeInfoServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyRuntimeInfoServiceV1, service_version)},
         {"user", offsetof(AnomalyRuntimeInfoServiceV1, user)},
         {"snapshot", offsetof(AnomalyRuntimeInfoServiceV1, snapshot)},
         {"runtime_version_utf8", offsetof(AnomalyRuntimeInfoServiceV1, runtime_version_utf8)}},
        false);
    AppendStruct(
        output,
        "AnomalyDiagnosticsServiceV1",
        sizeof(AnomalyDiagnosticsServiceV1),
        alignof(AnomalyDiagnosticsServiceV1),
        {{"struct_size", offsetof(AnomalyDiagnosticsServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyDiagnosticsServiceV1, service_version)},
         {"user", offsetof(AnomalyDiagnosticsServiceV1, user)},
         {"register_self_test", offsetof(AnomalyDiagnosticsServiceV1, register_self_test)},
         {"unregister_self_test", offsetof(AnomalyDiagnosticsServiceV1, unregister_self_test)},
         {"run_self_test", offsetof(AnomalyDiagnosticsServiceV1, run_self_test)},
         {"snapshot_json", offsetof(AnomalyDiagnosticsServiceV1, snapshot_json)}},
        false);
    AppendStruct(
        output,
        "AnomalyGameLifecycleServiceV1",
        sizeof(AnomalyGameLifecycleServiceV1),
        alignof(AnomalyGameLifecycleServiceV1),
        {{"struct_size", offsetof(AnomalyGameLifecycleServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyGameLifecycleServiceV1, service_version)},
         {"user", offsetof(AnomalyGameLifecycleServiceV1, user)},
         {"register_stop_cleanup", offsetof(AnomalyGameLifecycleServiceV1, register_stop_cleanup)},
         {"unregister_stop_cleanup", offsetof(AnomalyGameLifecycleServiceV1, unregister_stop_cleanup)}},
        false);
    AppendStruct(
        output,
        "AnomalyCameraControlServiceV1",
        sizeof(AnomalyCameraControlServiceV1),
        alignof(AnomalyCameraControlServiceV1),
        {{"struct_size", offsetof(AnomalyCameraControlServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyCameraControlServiceV1, service_version)},
         {"user", offsetof(AnomalyCameraControlServiceV1, user)},
         {"request", offsetof(AnomalyCameraControlServiceV1, request)}},
        false);
    AppendStruct(
        output,
        "AnomalySchedulerServiceV1",
        sizeof(AnomalySchedulerServiceV1),
        alignof(AnomalySchedulerServiceV1),
        {{"struct_size", offsetof(AnomalySchedulerServiceV1, struct_size)},
         {"service_version", offsetof(AnomalySchedulerServiceV1, service_version)},
         {"user", offsetof(AnomalySchedulerServiceV1, user)},
         {"schedule", offsetof(AnomalySchedulerServiceV1, schedule)},
         {"cancel", offsetof(AnomalySchedulerServiceV1, cancel)}},
        false);
    AppendStruct(
        output,
        "AnomalyWebSocketServerInfoV1",
        sizeof(AnomalyWebSocketServerInfoV1),
        alignof(AnomalyWebSocketServerInfoV1),
        {{"struct_size", offsetof(AnomalyWebSocketServerInfoV1, struct_size)},
         {"port", offsetof(AnomalyWebSocketServerInfoV1, port)},
         {"reserved", offsetof(AnomalyWebSocketServerInfoV1, reserved)},
         {"connected_clients", offsetof(AnomalyWebSocketServerInfoV1, connected_clients)},
         {"published_messages", offsetof(AnomalyWebSocketServerInfoV1, published_messages)},
         {"dropped_messages", offsetof(AnomalyWebSocketServerInfoV1, dropped_messages)}},
        false);
    AppendStruct(
        output,
        "AnomalyWebSocketServiceV1",
        sizeof(AnomalyWebSocketServiceV1),
        alignof(AnomalyWebSocketServiceV1),
        {{"struct_size", offsetof(AnomalyWebSocketServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyWebSocketServiceV1, service_version)},
         {"user", offsetof(AnomalyWebSocketServiceV1, user)},
         {"publish_text", offsetof(AnomalyWebSocketServiceV1, publish_text)},
         {"server_info", offsetof(AnomalyWebSocketServiceV1, server_info)},
         {"set_port", offsetof(AnomalyWebSocketServiceV1, set_port)}},
        false);
    AppendStruct(
        output,
        "AnomalyWebRequestV1",
        sizeof(AnomalyWebRequestV1), alignof(AnomalyWebRequestV1),
        {{"struct_size", offsetof(AnomalyWebRequestV1, struct_size)},
         {"reserved", offsetof(AnomalyWebRequestV1, reserved)},
         {"method", offsetof(AnomalyWebRequestV1, method)},
         {"path", offsetof(AnomalyWebRequestV1, path)},
         {"body", offsetof(AnomalyWebRequestV1, body)}}, false);
    AppendStruct(
        output, "AnomalyWebResponseV1",
        sizeof(AnomalyWebResponseV1), alignof(AnomalyWebResponseV1),
        {{"struct_size", offsetof(AnomalyWebResponseV1, struct_size)},
         {"http_status", offsetof(AnomalyWebResponseV1, http_status)},
         {"content_type", offsetof(AnomalyWebResponseV1, content_type)},
         {"reserved", offsetof(AnomalyWebResponseV1, reserved)},
         {"body", offsetof(AnomalyWebResponseV1, body)},
         {"body_size", offsetof(AnomalyWebResponseV1, body_size)}}, false);
    AppendStruct(
        output, "AnomalyWebServiceV1",
        sizeof(AnomalyWebServiceV1), alignof(AnomalyWebServiceV1),
        {{"struct_size", offsetof(AnomalyWebServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyWebServiceV1, service_version)},
         {"user", offsetof(AnomalyWebServiceV1, user)},
         {"register_application", offsetof(AnomalyWebServiceV1, register_application)},
         {"unregister_application", offsetof(AnomalyWebServiceV1, unregister_application)},
         {"application_url", offsetof(AnomalyWebServiceV1, application_url)}}, false);
    AppendStruct(
        output,
        "AnomalyIpcSchemaHashV1",
        sizeof(AnomalyIpcSchemaHashV1),
        alignof(AnomalyIpcSchemaHashV1),
        {{"bytes", offsetof(AnomalyIpcSchemaHashV1, bytes)}},
        false);
    AppendStruct(
        output,
        "AnomalyIpcEndpointDescriptorV1",
        sizeof(AnomalyIpcEndpointDescriptorV1),
        alignof(AnomalyIpcEndpointDescriptorV1),
        {{"struct_size", offsetof(AnomalyIpcEndpointDescriptorV1, struct_size)},
         {"endpoint_id", offsetof(AnomalyIpcEndpointDescriptorV1, endpoint_id)},
         {"major_version", offsetof(AnomalyIpcEndpointDescriptorV1, major_version)},
         {"minor_version", offsetof(AnomalyIpcEndpointDescriptorV1, minor_version)},
         {"request_schema", offsetof(AnomalyIpcEndpointDescriptorV1, request_schema)},
         {"response_schema", offsetof(AnomalyIpcEndpointDescriptorV1, response_schema)},
         {"event_schema", offsetof(AnomalyIpcEndpointDescriptorV1, event_schema)},
         {"modes", offsetof(AnomalyIpcEndpointDescriptorV1, modes)},
         {"affinity", offsetof(AnomalyIpcEndpointDescriptorV1, affinity)},
         {"timeout_milliseconds",
          offsetof(AnomalyIpcEndpointDescriptorV1, timeout_milliseconds)},
         {"reentrancy", offsetof(AnomalyIpcEndpointDescriptorV1, reentrancy)},
         {"maximum_request_bytes",
          offsetof(AnomalyIpcEndpointDescriptorV1, maximum_request_bytes)},
         {"maximum_response_bytes",
          offsetof(AnomalyIpcEndpointDescriptorV1, maximum_response_bytes)},
         {"maximum_event_bytes",
          offsetof(AnomalyIpcEndpointDescriptorV1, maximum_event_bytes)},
         {"maximum_queue_depth",
          offsetof(AnomalyIpcEndpointDescriptorV1, maximum_queue_depth)}},
        false);
    AppendStruct(
        output,
        "AnomalyIpcEndpointSelectorV1",
        sizeof(AnomalyIpcEndpointSelectorV1),
        alignof(AnomalyIpcEndpointSelectorV1),
        {{"struct_size", offsetof(AnomalyIpcEndpointSelectorV1, struct_size)},
         {"endpoint_id", offsetof(AnomalyIpcEndpointSelectorV1, endpoint_id)},
         {"major_version", offsetof(AnomalyIpcEndpointSelectorV1, major_version)},
         {"minimum_minor_version",
          offsetof(AnomalyIpcEndpointSelectorV1, minimum_minor_version)},
         {"request_schema", offsetof(AnomalyIpcEndpointSelectorV1, request_schema)},
         {"response_schema", offsetof(AnomalyIpcEndpointSelectorV1, response_schema)},
         {"event_schema", offsetof(AnomalyIpcEndpointSelectorV1, event_schema)}},
        false);
    AppendStruct(
        output,
        "AnomalyIpcRequestContextV1",
        sizeof(AnomalyIpcRequestContextV1),
        alignof(AnomalyIpcRequestContextV1),
        {{"struct_size", offsetof(AnomalyIpcRequestContextV1, struct_size)},
         {"reserved", offsetof(AnomalyIpcRequestContextV1, reserved)},
         {"request_id", offsetof(AnomalyIpcRequestContextV1, request_id)},
         {"caller_plugin_id", offsetof(AnomalyIpcRequestContextV1, caller_plugin_id)}},
        false);
    AppendStruct(
        output,
        "AnomalyIpcServiceV1",
        sizeof(AnomalyIpcServiceV1),
        alignof(AnomalyIpcServiceV1),
        {{"struct_size", offsetof(AnomalyIpcServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyIpcServiceV1, service_version)},
         {"user", offsetof(AnomalyIpcServiceV1, user)},
         {"register_endpoint", offsetof(AnomalyIpcServiceV1, register_endpoint)},
         {"unregister_endpoint", offsetof(AnomalyIpcServiceV1, unregister_endpoint)},
         {"invoke", offsetof(AnomalyIpcServiceV1, invoke)},
         {"invoke_async", offsetof(AnomalyIpcServiceV1, invoke_async)},
         {"cancel", offsetof(AnomalyIpcServiceV1, cancel)},
         {"subscribe", offsetof(AnomalyIpcServiceV1, subscribe)},
         {"unsubscribe", offsetof(AnomalyIpcServiceV1, unsubscribe)},
         {"publish", offsetof(AnomalyIpcServiceV1, publish)}},
        false);
    AppendStruct(
        output,
        "AnomalyCommandsServiceV1",
        sizeof(AnomalyCommandsServiceV1),
        alignof(AnomalyCommandsServiceV1),
        {{"struct_size", offsetof(AnomalyCommandsServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyCommandsServiceV1, service_version)},
         {"user", offsetof(AnomalyCommandsServiceV1, user)},
         {"register_command", offsetof(AnomalyCommandsServiceV1, register_command)},
         {"unregister_command", offsetof(AnomalyCommandsServiceV1, unregister_command)},
         {"invoke", offsetof(AnomalyCommandsServiceV1, invoke)}},
        false);
    AppendStruct(
        output,
        "AnomalyNotificationsServiceV1",
        sizeof(AnomalyNotificationsServiceV1),
        alignof(AnomalyNotificationsServiceV1),
        {{"struct_size", offsetof(AnomalyNotificationsServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyNotificationsServiceV1, service_version)},
         {"user", offsetof(AnomalyNotificationsServiceV1, user)},
         {"post", offsetof(AnomalyNotificationsServiceV1, post)},
         {"dismiss", offsetof(AnomalyNotificationsServiceV1, dismiss)}},
        false);
    AppendStruct(
        output,
        "AnomalyHookRequestV1",
        sizeof(AnomalyHookRequestV1),
        alignof(AnomalyHookRequestV1),
        {{"struct_size", offsetof(AnomalyHookRequestV1, struct_size)},
         {"kind", offsetof(AnomalyHookRequestV1, kind)},
         {"target", offsetof(AnomalyHookRequestV1, target)},
         {"detour", offsetof(AnomalyHookRequestV1, detour)},
         {"label", offsetof(AnomalyHookRequestV1, label)}},
        false);
    AppendStruct(
        output,
        "AnomalyHookSpecV2",
        sizeof(AnomalyHookSpecV2),
        alignof(AnomalyHookSpecV2),
        {{"struct_size", offsetof(AnomalyHookSpecV2, struct_size)},
         {"kind", offsetof(AnomalyHookSpecV2, kind)},
         {"flags", offsetof(AnomalyHookSpecV2, flags)},
         {"priority", offsetof(AnomalyHookSpecV2, priority)},
         {"target", offsetof(AnomalyHookSpecV2, target)},
         {"detour", offsetof(AnomalyHookSpecV2, detour)},
         {"label", offsetof(AnomalyHookSpecV2, label)},
         {"module_name", offsetof(AnomalyHookSpecV2, module_name)},
         {"secondary_name", offsetof(AnomalyHookSpecV2, secondary_name)},
         {"symbol_or_pattern", offsetof(AnomalyHookSpecV2, symbol_or_pattern)},
         {"ordinal_or_index", offsetof(AnomalyHookSpecV2, ordinal_or_index)},
         {"vtable_method_count", offsetof(AnomalyHookSpecV2, vtable_method_count)}},
        false);
    AppendStruct(
        output,
        "AnomalyHookInfoV2",
        sizeof(AnomalyHookInfoV2),
        alignof(AnomalyHookInfoV2),
        {{"struct_size", offsetof(AnomalyHookInfoV2, struct_size)},
         {"kind", offsetof(AnomalyHookInfoV2, kind)},
         {"flags", offsetof(AnomalyHookInfoV2, flags)},
         {"chain_index", offsetof(AnomalyHookInfoV2, chain_index)},
         {"resolved_target", offsetof(AnomalyHookInfoV2, resolved_target)},
         {"original", offsetof(AnomalyHookInfoV2, original)},
         {"handle", offsetof(AnomalyHookInfoV2, handle)}},
        false);
    AppendStruct(
        output,
        "AnomalyHookStateV2",
        sizeof(AnomalyHookStateV2),
        alignof(AnomalyHookStateV2),
        {{"struct_size", offsetof(AnomalyHookStateV2, struct_size)},
         {"enabled", offsetof(AnomalyHookStateV2, enabled)},
         {"chain_index", offsetof(AnomalyHookStateV2, chain_index)},
         {"chain_length", offsetof(AnomalyHookStateV2, chain_length)},
         {"priority", offsetof(AnomalyHookStateV2, priority)},
         {"reserved", offsetof(AnomalyHookStateV2, reserved)},
         {"in_flight", offsetof(AnomalyHookStateV2, in_flight)},
         {"resolved_target", offsetof(AnomalyHookStateV2, resolved_target)}},
        false);
    AppendStruct(
        output,
        "AnomalyHookServiceV2",
        sizeof(AnomalyHookServiceV2),
        alignof(AnomalyHookServiceV2),
        {{"struct_size", offsetof(AnomalyHookServiceV2, struct_size)},
         {"service_version", offsetof(AnomalyHookServiceV2, service_version)},
         {"user", offsetof(AnomalyHookServiceV2, user)},
         {"create", offsetof(AnomalyHookServiceV2, create)},
         {"release", offsetof(AnomalyHookServiceV2, release)},
         {"begin_callback", offsetof(AnomalyHookServiceV2, begin_callback)},
         {"end_callback", offsetof(AnomalyHookServiceV2, end_callback)},
         {"create_v2", offsetof(AnomalyHookServiceV2, create_v2)},
         {"enable", offsetof(AnomalyHookServiceV2, enable)},
         {"disable", offsetof(AnomalyHookServiceV2, disable)},
         {"state", offsetof(AnomalyHookServiceV2, state)},
         {"read_original_bytes", offsetof(AnomalyHookServiceV2, read_original_bytes)}},
        false);
    AppendStruct(
        output,
        "AnomalySignatureServiceV1",
        sizeof(AnomalySignatureServiceV1),
        alignof(AnomalySignatureServiceV1),
        {{"struct_size", offsetof(AnomalySignatureServiceV1, struct_size)},
         {"service_version", offsetof(AnomalySignatureServiceV1, service_version)},
         {"user", offsetof(AnomalySignatureServiceV1, user)},
         {"resolve", offsetof(AnomalySignatureServiceV1, resolve)}},
        false);
    AppendStruct(
        output,
        "AnomalySignatureFieldV2",
        sizeof(AnomalySignatureFieldV2),
        alignof(AnomalySignatureFieldV2),
        {{"struct_size", offsetof(AnomalySignatureFieldV2, struct_size)},
         {"id", offsetof(AnomalySignatureFieldV2, id)},
         {"seed_offset", offsetof(AnomalySignatureFieldV2, seed_offset)},
         {"alignment", offsetof(AnomalySignatureFieldV2, alignment)}},
        false);
    AppendStruct(
        output,
        "AnomalySignatureMemberV2",
        sizeof(AnomalySignatureMemberV2),
        alignof(AnomalySignatureMemberV2),
        {{"struct_size", offsetof(AnomalySignatureMemberV2, struct_size)},
         {"field_index", offsetof(AnomalySignatureMemberV2, field_index)},
         {"addend", offsetof(AnomalySignatureMemberV2, addend)},
         {"width", offsetof(AnomalySignatureMemberV2, width)},
         {"access", offsetof(AnomalySignatureMemberV2, access)}},
        false);
    AppendStruct(
        output,
        "AnomalySignatureWitnessV2",
        sizeof(AnomalySignatureWitnessV2),
        alignof(AnomalySignatureWitnessV2),
        {{"struct_size", offsetof(AnomalySignatureWitnessV2, struct_size)},
         {"id", offsetof(AnomalySignatureWitnessV2, id)},
         {"pattern", offsetof(AnomalySignatureWitnessV2, pattern)},
         {"members", offsetof(AnomalySignatureWitnessV2, members)},
         {"member_count", offsetof(AnomalySignatureWitnessV2, member_count)}},
        false);
    AppendStruct(
        output,
        "AnomalySignatureLayoutRequestV2",
        sizeof(AnomalySignatureLayoutRequestV2),
        alignof(AnomalySignatureLayoutRequestV2),
        {{"struct_size", offsetof(AnomalySignatureLayoutRequestV2, struct_size)},
         {"module_name", offsetof(AnomalySignatureLayoutRequestV2, module_name)},
         {"section_name", offsetof(AnomalySignatureLayoutRequestV2, section_name)},
         {"fields", offsetof(AnomalySignatureLayoutRequestV2, fields)},
         {"field_count", offsetof(AnomalySignatureLayoutRequestV2, field_count)},
         {"witnesses", offsetof(AnomalySignatureLayoutRequestV2, witnesses)},
         {"witness_count", offsetof(AnomalySignatureLayoutRequestV2, witness_count)}},
        false);
    AppendStruct(
        output,
        "AnomalySignatureServiceV2",
        sizeof(AnomalySignatureServiceV2),
        alignof(AnomalySignatureServiceV2),
        {{"struct_size", offsetof(AnomalySignatureServiceV2, struct_size)},
         {"service_version", offsetof(AnomalySignatureServiceV2, service_version)},
         {"user", offsetof(AnomalySignatureServiceV2, user)},
         {"resolve", offsetof(AnomalySignatureServiceV2, resolve)},
         {"resolve_layout", offsetof(AnomalySignatureServiceV2, resolve_layout)}},
        false);
    AppendStruct(
        output,
        "AnomalySignatureServiceV3",
        sizeof(AnomalySignatureServiceV3),
        alignof(AnomalySignatureServiceV3),
        {{"struct_size", offsetof(AnomalySignatureServiceV3, struct_size)},
         {"service_version", offsetof(AnomalySignatureServiceV3, service_version)},
         {"user", offsetof(AnomalySignatureServiceV3, user)},
         {"resolve", offsetof(AnomalySignatureServiceV3, resolve)},
         {"resolve_layout", offsetof(AnomalySignatureServiceV3, resolve_layout)},
         {"resolve_batch", offsetof(AnomalySignatureServiceV3, resolve_batch)}},
        false);
    AppendStruct(
        output,
        "AnomalyHookServiceV1",
        sizeof(AnomalyHookServiceV1),
        alignof(AnomalyHookServiceV1),
        {{"struct_size", offsetof(AnomalyHookServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyHookServiceV1, service_version)},
         {"user", offsetof(AnomalyHookServiceV1, user)},
         {"create", offsetof(AnomalyHookServiceV1, create)},
         {"release", offsetof(AnomalyHookServiceV1, release)},
         {"begin_callback", offsetof(AnomalyHookServiceV1, begin_callback)},
         {"end_callback", offsetof(AnomalyHookServiceV1, end_callback)}},
        false);
    AppendStruct(
        output,
        "AnomalyPatchServiceV1",
        sizeof(AnomalyPatchServiceV1),
        alignof(AnomalyPatchServiceV1),
        {{"struct_size", offsetof(AnomalyPatchServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyPatchServiceV1, service_version)},
         {"user", offsetof(AnomalyPatchServiceV1, user)},
         {"apply", offsetof(AnomalyPatchServiceV1, apply)},
         {"release", offsetof(AnomalyPatchServiceV1, release)}},
        false);
    AppendStruct(
        output,
        "AnomalyEspCameraV1",
        sizeof(AnomalyEspCameraV1),
        alignof(AnomalyEspCameraV1),
        {{"struct_size", offsetof(AnomalyEspCameraV1, struct_size)},
         {"flags", offsetof(AnomalyEspCameraV1, flags)},
         {"position", offsetof(AnomalyEspCameraV1, position)},
         {"rotation", offsetof(AnomalyEspCameraV1, rotation)},
         {"horizontal_fov_degrees", offsetof(AnomalyEspCameraV1, horizontal_fov_degrees)},
         {"reserved", offsetof(AnomalyEspCameraV1, reserved)}},
        false);
    AppendStruct(
        output,
        "AnomalyEspEntityBoundsV1",
        sizeof(AnomalyEspEntityBoundsV1),
        alignof(AnomalyEspEntityBoundsV1),
        {{"struct_size", offsetof(AnomalyEspEntityBoundsV1, struct_size)},
         {"flags", offsetof(AnomalyEspEntityBoundsV1, flags)},
         {"center", offsetof(AnomalyEspEntityBoundsV1, center)},
         {"extent", offsetof(AnomalyEspEntityBoundsV1, extent)}},
        false);
    AppendStruct(
        output,
        "AnomalyEspBoxStyleV1",
        sizeof(AnomalyEspBoxStyleV1),
        alignof(AnomalyEspBoxStyleV1),
        {{"struct_size", offsetof(AnomalyEspBoxStyleV1, struct_size)},
         {"flags", offsetof(AnomalyEspBoxStyleV1, flags)},
         {"color_rgba", offsetof(AnomalyEspBoxStyleV1, color_rgba)},
         {"outline_color_rgba", offsetof(AnomalyEspBoxStyleV1, outline_color_rgba)},
         {"thickness", offsetof(AnomalyEspBoxStyleV1, thickness)},
         {"outline_thickness", offsetof(AnomalyEspBoxStyleV1, outline_thickness)}},
        false);
    AppendStruct(
        output,
        "AnomalyUiGlassStyleV1",
        sizeof(AnomalyUiGlassStyleV1),
        alignof(AnomalyUiGlassStyleV1),
        {{"struct_size", offsetof(AnomalyUiGlassStyleV1, struct_size)},
         {"flags", offsetof(AnomalyUiGlassStyleV1, flags)},
         {"variant", offsetof(AnomalyUiGlassStyleV1, variant)},
         {"tint_rgba", offsetof(AnomalyUiGlassStyleV1, tint_rgba)},
         {"rounding", offsetof(AnomalyUiGlassStyleV1, rounding)},
         {"scale", offsetof(AnomalyUiGlassStyleV1, scale)},
         {"opacity", offsetof(AnomalyUiGlassStyleV1, opacity)},
         {"refraction_scale", offsetof(AnomalyUiGlassStyleV1, refraction_scale)}},
        false);
    AppendStruct(
        output,
        "AnomalyUiLayoutMetricsV1",
        sizeof(AnomalyUiLayoutMetricsV1),
        alignof(AnomalyUiLayoutMetricsV1),
        {{"struct_size", offsetof(AnomalyUiLayoutMetricsV1, struct_size)},
         {"reserved", offsetof(AnomalyUiLayoutMetricsV1, reserved)},
         {"available_width", offsetof(AnomalyUiLayoutMetricsV1, available_width)},
         {"available_height", offsetof(AnomalyUiLayoutMetricsV1, available_height)},
         {"cursor_x", offsetof(AnomalyUiLayoutMetricsV1, cursor_x)},
         {"font_size", offsetof(AnomalyUiLayoutMetricsV1, font_size)},
         {"frame_height", offsetof(AnomalyUiLayoutMetricsV1, frame_height)},
         {"item_spacing_x", offsetof(AnomalyUiLayoutMetricsV1, item_spacing_x)},
         {"item_spacing_y", offsetof(AnomalyUiLayoutMetricsV1, item_spacing_y)},
         {"frame_padding_x", offsetof(AnomalyUiLayoutMetricsV1, frame_padding_x)},
         {"cell_padding_x", offsetof(AnomalyUiLayoutMetricsV1, cell_padding_x)},
         {"cell_padding_y", offsetof(AnomalyUiLayoutMetricsV1, cell_padding_y)},
         {"tab_bar_trailing_height", offsetof(AnomalyUiLayoutMetricsV1, tab_bar_trailing_height)}},
        false);
    AppendStruct(
        output,
        "AnomalyUiServiceV1",
        sizeof(AnomalyUiServiceV1),
        alignof(AnomalyUiServiceV1),
        {{"struct_size", offsetof(AnomalyUiServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyUiServiceV1, service_version)},
         {"user", offsetof(AnomalyUiServiceV1, user)},
         {"set_next_window_size", offsetof(AnomalyUiServiceV1, set_next_window_size)},
         {"begin_window", offsetof(AnomalyUiServiceV1, begin_window)},
         {"end_window", offsetof(AnomalyUiServiceV1, end_window)},
         {"text", offsetof(AnomalyUiServiceV1, text)},
         {"button", offsetof(AnomalyUiServiceV1, button)},
         {"draw_entity_bbox", offsetof(AnomalyUiServiceV1, draw_entity_bbox)},
         {"checkbox", offsetof(AnomalyUiServiceV1, checkbox)},
         {"slider_float", offsetof(AnomalyUiServiceV1, slider_float)},
         {"color_edit4", offsetof(AnomalyUiServiceV1, color_edit4)},
         {"draw_entity_box3d", offsetof(AnomalyUiServiceV1, draw_entity_box3d)},
         {"draw_entity_label", offsetof(AnomalyUiServiceV1, draw_entity_label)},
         {"separator", offsetof(AnomalyUiServiceV1, separator)},
         {"begin_child", offsetof(AnomalyUiServiceV1, begin_child)},
         {"end_child", offsetof(AnomalyUiServiceV1, end_child)},
         {"begin_table", offsetof(AnomalyUiServiceV1, begin_table)},
         {"table_next_row", offsetof(AnomalyUiServiceV1, table_next_row)},
         {"table_next_column", offsetof(AnomalyUiServiceV1, table_next_column)},
         {"end_table", offsetof(AnomalyUiServiceV1, end_table)},
         {"begin_menu", offsetof(AnomalyUiServiceV1, begin_menu)},
         {"end_menu", offsetof(AnomalyUiServiceV1, end_menu)},
         {"open_popup", offsetof(AnomalyUiServiceV1, open_popup)},
         {"begin_popup_modal", offsetof(AnomalyUiServiceV1, begin_popup_modal)},
         {"end_popup", offsetof(AnomalyUiServiceV1, end_popup)},
         {"close_current_popup", offsetof(AnomalyUiServiceV1, close_current_popup)},
         {"filter_match", offsetof(AnomalyUiServiceV1, filter_match)},
         {"frame_state", offsetof(AnomalyUiServiceV1, frame_state)},
         {"set_next_window_size_constraints",
          offsetof(AnomalyUiServiceV1, set_next_window_size_constraints)},
         {"get_window_size", offsetof(AnomalyUiServiceV1, get_window_size)},
         {"input_uint32", offsetof(AnomalyUiServiceV1, input_uint32)},
         {"input_double", offsetof(AnomalyUiServiceV1, input_double)},
         {"developer_mode_enabled", offsetof(AnomalyUiServiceV1, developer_mode_enabled)},
         {"input_text", offsetof(AnomalyUiServiceV1, input_text)},
         {"button_enabled", offsetof(AnomalyUiServiceV1, button_enabled)},
         {"same_line", offsetof(AnomalyUiServiceV1, same_line)},
         {"set_cursor_pos_x", offsetof(AnomalyUiServiceV1, set_cursor_pos_x)},
         {"text_link", offsetof(AnomalyUiServiceV1, text_link)},
         {"begin_tab_bar", offsetof(AnomalyUiServiceV1, begin_tab_bar)},
         {"begin_tab_item", offsetof(AnomalyUiServiceV1, begin_tab_item)},
         {"end_tab_item", offsetof(AnomalyUiServiceV1, end_tab_item)},
         {"end_tab_bar", offsetof(AnomalyUiServiceV1, end_tab_bar)},
         {"text_wrapped", offsetof(AnomalyUiServiceV1, text_wrapped)},
         {"begin_child_auto_fit_y", offsetof(AnomalyUiServiceV1, begin_child_auto_fit_y)},
         {"slider_float_enabled", offsetof(AnomalyUiServiceV1, slider_float_enabled)},
         {"set_next_item_width", offsetof(AnomalyUiServiceV1, set_next_item_width)},
         {"overlay_viewport_size", offsetof(AnomalyUiServiceV1, overlay_viewport_size)},
         {"overlay_glass", offsetof(AnomalyUiServiceV1, overlay_glass)},
         {"overlay_rect_filled", offsetof(AnomalyUiServiceV1, overlay_rect_filled)},
         {"overlay_line", offsetof(AnomalyUiServiceV1, overlay_line)},
         {"overlay_circle", offsetof(AnomalyUiServiceV1, overlay_circle)},
         {"overlay_ring_sector", offsetof(AnomalyUiServiceV1, overlay_ring_sector)},
         {"overlay_measure_text", offsetof(AnomalyUiServiceV1, overlay_measure_text)},
         {"overlay_text", offsetof(AnomalyUiServiceV1, overlay_text)},
         {"overlay_glass_ring_sector", offsetof(AnomalyUiServiceV1, overlay_glass_ring_sector)},
         {"draw_screen_primitives", offsetof(AnomalyUiServiceV1, draw_screen_primitives)},
         {"checkbox_square", offsetof(AnomalyUiServiceV1, checkbox_square)},
         {"button_selected", offsetof(AnomalyUiServiceV1, button_selected)},
         {"get_layout_metrics", offsetof(AnomalyUiServiceV1, get_layout_metrics)},
         {"draw_screen_text", offsetof(AnomalyUiServiceV1, draw_screen_text)},
         {"button_over_last_item", offsetof(AnomalyUiServiceV1, button_over_last_item)}},
        false);
    AppendStruct(
        output,
        "AnomalyWindowSpecV1",
        sizeof(AnomalyWindowSpecV1),
        alignof(AnomalyWindowSpecV1),
        {{"struct_size", offsetof(AnomalyWindowSpecV1, struct_size)},
         {"flags", offsetof(AnomalyWindowSpecV1, flags)},
         {"id", offsetof(AnomalyWindowSpecV1, id)},
         {"title", offsetof(AnomalyWindowSpecV1, title)},
         {"initial_width", offsetof(AnomalyWindowSpecV1, initial_width)},
         {"initial_height", offsetof(AnomalyWindowSpecV1, initial_height)},
         {"minimum_width", offsetof(AnomalyWindowSpecV1, minimum_width)},
         {"minimum_height", offsetof(AnomalyWindowSpecV1, minimum_height)},
         {"maximum_width", offsetof(AnomalyWindowSpecV1, maximum_width)},
         {"maximum_height", offsetof(AnomalyWindowSpecV1, maximum_height)},
         {"default_open", offsetof(AnomalyWindowSpecV1, default_open)},
         {"reserved", offsetof(AnomalyWindowSpecV1, reserved)}},
        false);
    AppendStruct(
        output,
        "AnomalyWindowStateV1",
        sizeof(AnomalyWindowStateV1),
        alignof(AnomalyWindowStateV1),
        {{"struct_size", offsetof(AnomalyWindowStateV1, struct_size)},
         {"flags", offsetof(AnomalyWindowStateV1, flags)},
         {"width", offsetof(AnomalyWindowStateV1, width)},
         {"height", offsetof(AnomalyWindowStateV1, height)},
         {"ui_generation", offsetof(AnomalyWindowStateV1, ui_generation)},
         {"open", offsetof(AnomalyWindowStateV1, open)},
         {"reserved", offsetof(AnomalyWindowStateV1, reserved)}},
        false);
    AppendStruct(
        output,
        "AnomalyFontRequestV1",
        sizeof(AnomalyFontRequestV1),
        alignof(AnomalyFontRequestV1),
        {{"struct_size", offsetof(AnomalyFontRequestV1, struct_size)},
         {"flags", offsetof(AnomalyFontRequestV1, flags)},
         {"relative_path", offsetof(AnomalyFontRequestV1, relative_path)},
         {"size_pixels", offsetof(AnomalyFontRequestV1, size_pixels)},
         {"glyph_range", offsetof(AnomalyFontRequestV1, glyph_range)},
         {"reserved", offsetof(AnomalyFontRequestV1, reserved)}},
        false);
    AppendStruct(
        output,
        "AnomalyFontStateV1",
        sizeof(AnomalyFontStateV1),
        alignof(AnomalyFontStateV1),
        {{"struct_size", offsetof(AnomalyFontStateV1, struct_size)},
         {"flags", offsetof(AnomalyFontStateV1, flags)},
         {"effective_size_pixels", offsetof(AnomalyFontStateV1, effective_size_pixels)},
         {"scale", offsetof(AnomalyFontStateV1, scale)},
         {"device_generation", offsetof(AnomalyFontStateV1, device_generation)},
         {"ready", offsetof(AnomalyFontStateV1, ready)},
         {"reserved", offsetof(AnomalyFontStateV1, reserved)}},
        false);
    AppendStruct(
        output,
        "AnomalyTextureRequestV1",
        sizeof(AnomalyTextureRequestV1),
        alignof(AnomalyTextureRequestV1),
        {{"struct_size", offsetof(AnomalyTextureRequestV1, struct_size)},
         {"flags", offsetof(AnomalyTextureRequestV1, flags)},
         {"relative_path", offsetof(AnomalyTextureRequestV1, relative_path)},
         {"encoded_bytes", offsetof(AnomalyTextureRequestV1, encoded_bytes)},
         {"format", offsetof(AnomalyTextureRequestV1, format)},
         {"width", offsetof(AnomalyTextureRequestV1, width)},
         {"height", offsetof(AnomalyTextureRequestV1, height)},
         {"reserved", offsetof(AnomalyTextureRequestV1, reserved)}},
        false);
    AppendStruct(
        output,
        "AnomalyTextureStateV1",
        sizeof(AnomalyTextureStateV1),
        alignof(AnomalyTextureStateV1),
        {{"struct_size", offsetof(AnomalyTextureStateV1, struct_size)},
         {"flags", offsetof(AnomalyTextureStateV1, flags)},
         {"width", offsetof(AnomalyTextureStateV1, width)},
         {"height", offsetof(AnomalyTextureStateV1, height)},
         {"device_generation", offsetof(AnomalyTextureStateV1, device_generation)},
         {"byte_size", offsetof(AnomalyTextureStateV1, byte_size)}},
        false);
    AppendStruct(
        output,
        "AnomalyInputSnapshotV1",
        sizeof(AnomalyInputSnapshotV1),
        alignof(AnomalyInputSnapshotV1),
        {{"struct_size", offsetof(AnomalyInputSnapshotV1, struct_size)},
         {"modifiers", offsetof(AnomalyInputSnapshotV1, modifiers)},
         {"sequence", offsetof(AnomalyInputSnapshotV1, sequence)},
         {"timestamp_milliseconds", offsetof(AnomalyInputSnapshotV1, timestamp_milliseconds)},
         {"mouse_x", offsetof(AnomalyInputSnapshotV1, mouse_x)},
         {"mouse_y", offsetof(AnomalyInputSnapshotV1, mouse_y)},
         {"mouse_wheel", offsetof(AnomalyInputSnapshotV1, mouse_wheel)},
         {"capture_flags", offsetof(AnomalyInputSnapshotV1, capture_flags)},
         {"keys", offsetof(AnomalyInputSnapshotV1, keys)},
         {"mouse_buttons", offsetof(AnomalyInputSnapshotV1, mouse_buttons)},
         {"reserved", offsetof(AnomalyInputSnapshotV1, reserved)}},
        false);
    AppendStruct(
        output,
        "AnomalyHotkeySpecV1",
        sizeof(AnomalyHotkeySpecV1),
        alignof(AnomalyHotkeySpecV1),
        {{"struct_size", offsetof(AnomalyHotkeySpecV1, struct_size)},
         {"modifiers", offsetof(AnomalyHotkeySpecV1, modifiers)},
         {"virtual_key", offsetof(AnomalyHotkeySpecV1, virtual_key)},
         {"flags", offsetof(AnomalyHotkeySpecV1, flags)},
         {"id", offsetof(AnomalyHotkeySpecV1, id)}},
        false);
    AppendStruct(
        output,
        "AnomalyWindowServiceV1",
        sizeof(AnomalyWindowServiceV1),
        alignof(AnomalyWindowServiceV1),
        {{"struct_size", offsetof(AnomalyWindowServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyWindowServiceV1, service_version)},
         {"user", offsetof(AnomalyWindowServiceV1, user)},
         {"register_window", offsetof(AnomalyWindowServiceV1, register_window)},
         {"release_window", offsetof(AnomalyWindowServiceV1, release_window)},
         {"set_open", offsetof(AnomalyWindowServiceV1, set_open)},
         {"toggle", offsetof(AnomalyWindowServiceV1, toggle)},
         {"state", offsetof(AnomalyWindowServiceV1, state)},
         {"begin", offsetof(AnomalyWindowServiceV1, begin)},
         {"end", offsetof(AnomalyWindowServiceV1, end)}},
        false);
    AppendStruct(
        output,
        "AnomalyFontServiceV1",
        sizeof(AnomalyFontServiceV1),
        alignof(AnomalyFontServiceV1),
        {{"struct_size", offsetof(AnomalyFontServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyFontServiceV1, service_version)},
         {"user", offsetof(AnomalyFontServiceV1, user)},
         {"request", offsetof(AnomalyFontServiceV1, request)},
         {"release", offsetof(AnomalyFontServiceV1, release)},
         {"state", offsetof(AnomalyFontServiceV1, state)},
         {"push", offsetof(AnomalyFontServiceV1, push)},
         {"pop", offsetof(AnomalyFontServiceV1, pop)}},
        false);
    AppendStruct(
        output,
        "AnomalyTextureServiceV1",
        sizeof(AnomalyTextureServiceV1),
        alignof(AnomalyTextureServiceV1),
        {{"struct_size", offsetof(AnomalyTextureServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyTextureServiceV1, service_version)},
         {"user", offsetof(AnomalyTextureServiceV1, user)},
         {"request", offsetof(AnomalyTextureServiceV1, request)},
         {"release", offsetof(AnomalyTextureServiceV1, release)},
         {"state", offsetof(AnomalyTextureServiceV1, state)},
         {"draw", offsetof(AnomalyTextureServiceV1, draw)},
         {"draw_overlay", offsetof(AnomalyTextureServiceV1, draw_overlay)}},
        false);
    AppendStruct(
        output,
        "AnomalyGpuTextureServiceV1",
        sizeof(AnomalyGpuTextureServiceV1),
        alignof(AnomalyGpuTextureServiceV1),
        {{"struct_size", offsetof(AnomalyGpuTextureServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyGpuTextureServiceV1, service_version)},
         {"user", offsetof(AnomalyGpuTextureServiceV1, user)},
         {"request_shared_d3d12", offsetof(AnomalyGpuTextureServiceV1, request_shared_d3d12)},
         {"read_rgba8", offsetof(AnomalyGpuTextureServiceV1, read_rgba8)},
         {"maximum_readback_width", offsetof(AnomalyGpuTextureServiceV1, maximum_readback_width)},
         {"maximum_readback_height", offsetof(AnomalyGpuTextureServiceV1, maximum_readback_height)}},
        false);
    AppendStruct(
        output,
        "AnomalyInputServiceV1",
        sizeof(AnomalyInputServiceV1),
        alignof(AnomalyInputServiceV1),
        {{"struct_size", offsetof(AnomalyInputServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyInputServiceV1, service_version)},
         {"user", offsetof(AnomalyInputServiceV1, user)},
         {"snapshot", offsetof(AnomalyInputServiceV1, snapshot)},
         {"was_pressed", offsetof(AnomalyInputServiceV1, was_pressed)},
         {"register_hotkey", offsetof(AnomalyInputServiceV1, register_hotkey)},
         {"release_hotkey", offsetof(AnomalyInputServiceV1, release_hotkey)},
         {"capture_state", offsetof(AnomalyInputServiceV1, capture_state)}},
        false);
    AppendStruct(
        output,
        "AnomalyLocalizationServiceV1",
        sizeof(AnomalyLocalizationServiceV1),
        alignof(AnomalyLocalizationServiceV1),
        {{"struct_size", offsetof(AnomalyLocalizationServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyLocalizationServiceV1, service_version)},
         {"user", offsetof(AnomalyLocalizationServiceV1, user)},
         {"locale", offsetof(AnomalyLocalizationServiceV1, locale)},
         {"translate", offsetof(AnomalyLocalizationServiceV1, translate)}},
        false);
    AppendStruct(
        output,
        "AnomalyUe5BuildServiceV1",
        sizeof(AnomalyUe5BuildServiceV1),
        alignof(AnomalyUe5BuildServiceV1),
        {{"struct_size", offsetof(AnomalyUe5BuildServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyUe5BuildServiceV1, service_version)},
         {"user", offsetof(AnomalyUe5BuildServiceV1, user)},
         {"build_id", offsetof(AnomalyUe5BuildServiceV1, build_id)},
         {"profile_hash", offsetof(AnomalyUe5BuildServiceV1, profile_hash)},
         {"feature_state", offsetof(AnomalyUe5BuildServiceV1, feature_state)}},
        false);
    AppendStruct(
        output,
        "AnomalyUe5AhudFrameV1",
        sizeof(AnomalyUe5AhudFrameV1),
        alignof(AnomalyUe5AhudFrameV1),
        {{"struct_size", offsetof(AnomalyUe5AhudFrameV1, struct_size)},
         {"flags", offsetof(AnomalyUe5AhudFrameV1, flags)},
         {"user", offsetof(AnomalyUe5AhudFrameV1, user)},
         {"viewport_width", offsetof(AnomalyUe5AhudFrameV1, viewport_width)},
         {"viewport_height", offsetof(AnomalyUe5AhudFrameV1, viewport_height)},
         {"project", offsetof(AnomalyUe5AhudFrameV1, project)},
         {"measure_text", offsetof(AnomalyUe5AhudFrameV1, measure_text)},
         {"draw_text", offsetof(AnomalyUe5AhudFrameV1, draw_text)},
         {"draw_line", offsetof(AnomalyUe5AhudFrameV1, draw_line)},
         {"draw_rect", offsetof(AnomalyUe5AhudFrameV1, draw_rect)}},
        false);
    AppendStruct(
        output,
        "AnomalyUe5AhudServiceV1",
        sizeof(AnomalyUe5AhudServiceV1),
        alignof(AnomalyUe5AhudServiceV1),
        {{"struct_size", offsetof(AnomalyUe5AhudServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyUe5AhudServiceV1, service_version)},
         {"user", offsetof(AnomalyUe5AhudServiceV1, user)},
         {"subscribe", offsetof(AnomalyUe5AhudServiceV1, subscribe)},
         {"unsubscribe", offsetof(AnomalyUe5AhudServiceV1, unsubscribe)}},
        false);
    AppendStruct(
        output,
        "AnomalyUe5ProcessEventServiceV1",
        sizeof(AnomalyUe5ProcessEventServiceV1),
        alignof(AnomalyUe5ProcessEventServiceV1),
        {{"struct_size", offsetof(AnomalyUe5ProcessEventServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyUe5ProcessEventServiceV1, service_version)},
         {"user", offsetof(AnomalyUe5ProcessEventServiceV1, user)},
         {"subscribe", offsetof(AnomalyUe5ProcessEventServiceV1, subscribe)},
         {"unsubscribe", offsetof(AnomalyUe5ProcessEventServiceV1, unsubscribe)},
         {"invoke", offsetof(AnomalyUe5ProcessEventServiceV1, invoke)}},
        false);
    AppendStruct(
        output,
        "AnomalyUe5FrameworkServiceV1",
        sizeof(AnomalyUe5FrameworkServiceV1),
        alignof(AnomalyUe5FrameworkServiceV1),
        {{"struct_size", offsetof(AnomalyUe5FrameworkServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyUe5FrameworkServiceV1, service_version)},
         {"user", offsetof(AnomalyUe5FrameworkServiceV1, user)},
         {"game_thread_id", offsetof(AnomalyUe5FrameworkServiceV1, game_thread_id)},
         {"tick_sequence", offsetof(AnomalyUe5FrameworkServiceV1, tick_sequence)},
         {"is_game_thread", offsetof(AnomalyUe5FrameworkServiceV1, is_game_thread)}},
        false);
    AppendStruct(
        output,
        "AnomalyUe5NamesServiceV1",
        sizeof(AnomalyUe5NamesServiceV1),
        alignof(AnomalyUe5NamesServiceV1),
        {{"struct_size", offsetof(AnomalyUe5NamesServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyUe5NamesServiceV1, service_version)},
         {"user", offsetof(AnomalyUe5NamesServiceV1, user)},
         {"resolve_utf8", offsetof(AnomalyUe5NamesServiceV1, resolve_utf8)},
         {"resolve_ftext_utf8", offsetof(AnomalyUe5NamesServiceV1, resolve_ftext_utf8)}},
        false);
    AppendStruct(output, "AnomalyModEntryV1", sizeof(AnomalyModEntryV1), alignof(AnomalyModEntryV1),
        {{"struct_size", offsetof(AnomalyModEntryV1, struct_size)},
         {"enabled", offsetof(AnomalyModEntryV1, enabled)},
         {"disabled_files", offsetof(AnomalyModEntryV1, disabled_files)},
         {"index_complete", offsetof(AnomalyModEntryV1, index_complete)},
         {"key", offsetof(AnomalyModEntryV1, key)},
         {"name", offsetof(AnomalyModEntryV1, name)},
         {"vehicles", offsetof(AnomalyModEntryV1, vehicles)},
         {"analysis_error", offsetof(AnomalyModEntryV1, analysis_error)},
         {"resource_groups", offsetof(AnomalyModEntryV1, resource_groups)},
         {"parent_folder", offsetof(AnomalyModEntryV1, parent_folder)},
         {"catalog_revision", offsetof(AnomalyModEntryV1, catalog_revision)},
         {"hot_state", offsetof(AnomalyModEntryV1, hot_state)}}, false);
    AppendStruct(output, "AnomalyModsServiceV1", sizeof(AnomalyModsServiceV1), alignof(AnomalyModsServiceV1),
        {{"struct_size", offsetof(AnomalyModsServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyModsServiceV1, service_version)},
         {"user", offsetof(AnomalyModsServiceV1, user)},
         {"compatibility_mode", offsetof(AnomalyModsServiceV1, compatibility_mode)},
         {"enumerate", offsetof(AnomalyModsServiceV1, enumerate)},
         {"set_enabled", offsetof(AnomalyModsServiceV1, set_enabled)},
         {"assets", offsetof(AnomalyModsServiceV1, assets)},
         {"synchronize", offsetof(AnomalyModsServiceV1, synchronize)},
         {"prepare_world_reload", offsetof(AnomalyModsServiceV1, prepare_world_reload)},
         {"commit_world_reload", offsetof(AnomalyModsServiceV1, commit_world_reload)},
         {"finish_world_reload", offsetof(AnomalyModsServiceV1, finish_world_reload)}}, false);
    AppendStruct(output, "AnomalyUe5AssetsServiceV1", sizeof(AnomalyUe5AssetsServiceV1),
        alignof(AnomalyUe5AssetsServiceV1),
        {{"struct_size", offsetof(AnomalyUe5AssetsServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyUe5AssetsServiceV1, service_version)},
         {"user", offsetof(AnomalyUe5AssetsServiceV1, user)},
         {"prepare_class", offsetof(AnomalyUe5AssetsServiceV1, prepare_class)},
         {"enumerate_derived", offsetof(AnomalyUe5AssetsServiceV1, enumerate_derived)},
         {"prepare_string_table", offsetof(AnomalyUe5AssetsServiceV1, prepare_string_table)},
         {"enumerate_string_table", offsetof(AnomalyUe5AssetsServiceV1, enumerate_string_table)}}, false);
    AppendStruct(
        output,
        "AnomalyUe5ObjectSnapshotV1",
        sizeof(AnomalyUe5ObjectSnapshotV1),
        alignof(AnomalyUe5ObjectSnapshotV1),
        {{"struct_size", offsetof(AnomalyUe5ObjectSnapshotV1, struct_size)},
         {"reserved", offsetof(AnomalyUe5ObjectSnapshotV1, reserved)},
         {"handle", offsetof(AnomalyUe5ObjectSnapshotV1, handle)},
         {"name_id", offsetof(AnomalyUe5ObjectSnapshotV1, name_id)},
         {"flags", offsetof(AnomalyUe5ObjectSnapshotV1, flags)}},
        false);
    AppendStruct(
        output,
        "AnomalyUe5ObjectsServiceV1",
        sizeof(AnomalyUe5ObjectsServiceV1),
        alignof(AnomalyUe5ObjectsServiceV1),
        {{"struct_size", offsetof(AnomalyUe5ObjectsServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyUe5ObjectsServiceV1, service_version)},
         {"user", offsetof(AnomalyUe5ObjectsServiceV1, user)},
         {"generation", offsetof(AnomalyUe5ObjectsServiceV1, generation)},
         {"count", offsetof(AnomalyUe5ObjectsServiceV1, count)},
         {"snapshot_at", offsetof(AnomalyUe5ObjectsServiceV1, snapshot_at)},
         {"snapshot_by_handle",
          offsetof(AnomalyUe5ObjectsServiceV1, snapshot_by_handle)},
         {"find_exact", offsetof(AnomalyUe5ObjectsServiceV1, find_exact)}},
        false);
    AppendStruct(
        output,
        "AnomalyUe5WorldSnapshotV1",
        sizeof(AnomalyUe5WorldSnapshotV1),
        alignof(AnomalyUe5WorldSnapshotV1),
        {{"struct_size", offsetof(AnomalyUe5WorldSnapshotV1, struct_size)},
         {"reserved", offsetof(AnomalyUe5WorldSnapshotV1, reserved)},
         {"handle", offsetof(AnomalyUe5WorldSnapshotV1, handle)},
         {"change_sequence", offsetof(AnomalyUe5WorldSnapshotV1, change_sequence)},
         {"name_id", offsetof(AnomalyUe5WorldSnapshotV1, name_id)},
         {"flags", offsetof(AnomalyUe5WorldSnapshotV1, flags)}},
        false);
    AppendStruct(
        output,
        "AnomalyUe5WorldServiceV1",
        sizeof(AnomalyUe5WorldServiceV1),
        alignof(AnomalyUe5WorldServiceV1),
        {{"struct_size", offsetof(AnomalyUe5WorldServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyUe5WorldServiceV1, service_version)},
         {"user", offsetof(AnomalyUe5WorldServiceV1, user)},
         {"current", offsetof(AnomalyUe5WorldServiceV1, current)},
         {"snapshot", offsetof(AnomalyUe5WorldServiceV1, snapshot)}},
        false);
    AppendStruct(
        output,
        "AnomalyUe5StreamingSourceOverrideV1",
        sizeof(AnomalyUe5StreamingSourceOverrideV1),
        alignof(AnomalyUe5StreamingSourceOverrideV1),
        {{"struct_size", offsetof(AnomalyUe5StreamingSourceOverrideV1, struct_size)},
         {"flags", offsetof(AnomalyUe5StreamingSourceOverrideV1, flags)},
         {"position", offsetof(AnomalyUe5StreamingSourceOverrideV1, position)},
         {"rotation", offsetof(AnomalyUe5StreamingSourceOverrideV1, rotation)},
         {"duration_milliseconds",
          offsetof(AnomalyUe5StreamingSourceOverrideV1, duration_milliseconds)},
         {"reserved", offsetof(AnomalyUe5StreamingSourceOverrideV1, reserved)}},
        false);
    AppendStruct(
        output,
        "AnomalyUe5StreamingSourceServiceV1",
        sizeof(AnomalyUe5StreamingSourceServiceV1),
        alignof(AnomalyUe5StreamingSourceServiceV1),
        {{"struct_size", offsetof(AnomalyUe5StreamingSourceServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyUe5StreamingSourceServiceV1, service_version)},
         {"user", offsetof(AnomalyUe5StreamingSourceServiceV1, user)},
         {"set_override", offsetof(AnomalyUe5StreamingSourceServiceV1, set_override)},
         {"clear_override", offsetof(AnomalyUe5StreamingSourceServiceV1, clear_override)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteBuildServiceV1",
        sizeof(AnomalyNteBuildServiceV1),
        alignof(AnomalyNteBuildServiceV1),
        {{"struct_size", offsetof(AnomalyNteBuildServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyNteBuildServiceV1, service_version)},
         {"user", offsetof(AnomalyNteBuildServiceV1, user)},
         {"build_id", offsetof(AnomalyNteBuildServiceV1, build_id)},
         {"feature_state", offsetof(AnomalyNteBuildServiceV1, feature_state)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteSessionSnapshotV1",
        sizeof(AnomalyNteSessionSnapshotV1),
        alignof(AnomalyNteSessionSnapshotV1),
        {{"struct_size", offsetof(AnomalyNteSessionSnapshotV1, struct_size)},
         {"state", offsetof(AnomalyNteSessionSnapshotV1, state)},
         {"sequence", offsetof(AnomalyNteSessionSnapshotV1, sequence)},
         {"world", offsetof(AnomalyNteSessionSnapshotV1, world)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteSessionEventV1",
        sizeof(AnomalyNteSessionEventV1),
        alignof(AnomalyNteSessionEventV1),
        {{"struct_size", offsetof(AnomalyNteSessionEventV1, struct_size)},
         {"kind", offsetof(AnomalyNteSessionEventV1, kind)},
         {"sequence", offsetof(AnomalyNteSessionEventV1, sequence)},
         {"tick_sequence", offsetof(AnomalyNteSessionEventV1, tick_sequence)},
         {"previous_world", offsetof(AnomalyNteSessionEventV1, previous_world)},
         {"world", offsetof(AnomalyNteSessionEventV1, world)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteSessionServiceV1",
        sizeof(AnomalyNteSessionServiceV1),
        alignof(AnomalyNteSessionServiceV1),
        {{"struct_size", offsetof(AnomalyNteSessionServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyNteSessionServiceV1, service_version)},
         {"user", offsetof(AnomalyNteSessionServiceV1, user)},
         {"snapshot", offsetof(AnomalyNteSessionServiceV1, snapshot)},
         {"next_event", offsetof(AnomalyNteSessionServiceV1, next_event)},
         {"latest_event_sequence", offsetof(AnomalyNteSessionServiceV1, latest_event_sequence)}},
        false);
    AppendStruct(
        output,
        "AnomalyNtePlayerSnapshotV1",
        sizeof(AnomalyNtePlayerSnapshotV1),
        alignof(AnomalyNtePlayerSnapshotV1),
        {{"struct_size", offsetof(AnomalyNtePlayerSnapshotV1, struct_size)},
         {"flags", offsetof(AnomalyNtePlayerSnapshotV1, flags)},
         {"handle", offsetof(AnomalyNtePlayerSnapshotV1, handle)},
         {"sequence", offsetof(AnomalyNtePlayerSnapshotV1, sequence)},
         {"position", offsetof(AnomalyNtePlayerSnapshotV1, position)}},
        false);
    AppendStruct(
        output,
        "AnomalyNtePlayerEspSnapshotV1",
        sizeof(AnomalyNtePlayerEspSnapshotV1),
        alignof(AnomalyNtePlayerEspSnapshotV1),
        {{"struct_size", offsetof(AnomalyNtePlayerEspSnapshotV1, struct_size)},
         {"flags", offsetof(AnomalyNtePlayerEspSnapshotV1, flags)},
         {"handle", offsetof(AnomalyNtePlayerEspSnapshotV1, handle)},
         {"sequence", offsetof(AnomalyNtePlayerEspSnapshotV1, sequence)},
         {"bounds_center", offsetof(AnomalyNtePlayerEspSnapshotV1, bounds_center)},
         {"bounds_extent", offsetof(AnomalyNtePlayerEspSnapshotV1, bounds_extent)},
         {"camera_position", offsetof(AnomalyNtePlayerEspSnapshotV1, camera_position)},
         {"camera_rotation", offsetof(AnomalyNtePlayerEspSnapshotV1, camera_rotation)},
         {"horizontal_fov_degrees", offsetof(AnomalyNtePlayerEspSnapshotV1, horizontal_fov_degrees)},
         {"reserved", offsetof(AnomalyNtePlayerEspSnapshotV1, reserved)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteCameraSnapshotV1",
        sizeof(AnomalyNteCameraSnapshotV1),
        alignof(AnomalyNteCameraSnapshotV1),
        {{"struct_size", offsetof(AnomalyNteCameraSnapshotV1, struct_size)},
         {"flags", offsetof(AnomalyNteCameraSnapshotV1, flags)},
         {"world", offsetof(AnomalyNteCameraSnapshotV1, world)},
         {"player", offsetof(AnomalyNteCameraSnapshotV1, player)},
         {"sequence", offsetof(AnomalyNteCameraSnapshotV1, sequence)},
         {"position", offsetof(AnomalyNteCameraSnapshotV1, position)},
         {"rotation", offsetof(AnomalyNteCameraSnapshotV1, rotation)},
         {"horizontal_fov_degrees", offsetof(AnomalyNteCameraSnapshotV1, horizontal_fov_degrees)},
         {"reserved", offsetof(AnomalyNteCameraSnapshotV1, reserved)}},
        false);
    AppendStruct(
        output,
        "AnomalyNtePlayerHoldSnapshotV1",
        sizeof(AnomalyNtePlayerHoldSnapshotV1),
        alignof(AnomalyNtePlayerHoldSnapshotV1),
        {{"struct_size", offsetof(AnomalyNtePlayerHoldSnapshotV1, struct_size)},
         {"flags", offsetof(AnomalyNtePlayerHoldSnapshotV1, flags)},
         {"gravity_scale", offsetof(AnomalyNtePlayerHoldSnapshotV1, gravity_scale)},
         {"velocity", offsetof(AnomalyNtePlayerHoldSnapshotV1, velocity)},
         {"movement_mode", offsetof(AnomalyNtePlayerHoldSnapshotV1, movement_mode)},
         {"reserved", offsetof(AnomalyNtePlayerHoldSnapshotV1, reserved)}},
        false);
    AppendStruct(
        output,
        "AnomalyNtePlayerServiceV1",
        sizeof(AnomalyNtePlayerServiceV1),
        alignof(AnomalyNtePlayerServiceV1),
        {{"struct_size", offsetof(AnomalyNtePlayerServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyNtePlayerServiceV1, service_version)},
         {"user", offsetof(AnomalyNtePlayerServiceV1, user)},
         {"snapshot", offsetof(AnomalyNtePlayerServiceV1, snapshot)},
         {"esp_snapshot", offsetof(AnomalyNtePlayerServiceV1, esp_snapshot)},
         {"camera_snapshot", offsetof(AnomalyNtePlayerServiceV1, camera_snapshot)},
         {"hold_engage", offsetof(AnomalyNtePlayerServiceV1, hold_engage)},
         {"hold_release", offsetof(AnomalyNtePlayerServiceV1, hold_release)},
         {"hold_snapshot", offsetof(AnomalyNtePlayerServiceV1, hold_snapshot)},
         {"get_object_handles", offsetof(AnomalyNtePlayerServiceV1, get_object_handles)}},
        false);
    AppendStruct(
        output,
        "AnomalyNtePlayerTeleportRequestV1",
        sizeof(AnomalyNtePlayerTeleportRequestV1),
        alignof(AnomalyNtePlayerTeleportRequestV1),
        {{"struct_size", offsetof(AnomalyNtePlayerTeleportRequestV1, struct_size)},
         {"flags", offsetof(AnomalyNtePlayerTeleportRequestV1, flags)},
         {"world", offsetof(AnomalyNtePlayerTeleportRequestV1, world)},
         {"player", offsetof(AnomalyNtePlayerTeleportRequestV1, player)},
         {"position", offsetof(AnomalyNtePlayerTeleportRequestV1, position)}},
        false);
    AppendStruct(
        output,
        "AnomalyNtePlayerTeleportServiceV1",
        sizeof(AnomalyNtePlayerTeleportServiceV1),
        alignof(AnomalyNtePlayerTeleportServiceV1),
        {{"struct_size", offsetof(AnomalyNtePlayerTeleportServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyNtePlayerTeleportServiceV1, service_version)},
         {"user", offsetof(AnomalyNtePlayerTeleportServiceV1, user)},
         {"preload", offsetof(AnomalyNtePlayerTeleportServiceV1, preload)},
         {"cancel_preload", offsetof(AnomalyNtePlayerTeleportServiceV1, cancel_preload)},
         {"teleport",
          offsetof(AnomalyNtePlayerTeleportServiceV1, teleport)}},
        false);
    AppendStruct(
        output,
        "AnomalyNtePlayerTeleportPreloadRequestV1",
        sizeof(AnomalyNtePlayerTeleportPreloadRequestV1),
        alignof(AnomalyNtePlayerTeleportPreloadRequestV1),
        {{"struct_size", offsetof(AnomalyNtePlayerTeleportPreloadRequestV1, struct_size)},
         {"flags", offsetof(AnomalyNtePlayerTeleportPreloadRequestV1, flags)},
         {"position", offsetof(AnomalyNtePlayerTeleportPreloadRequestV1, position)},
         {"duration_milliseconds",
          offsetof(AnomalyNtePlayerTeleportPreloadRequestV1, duration_milliseconds)},
         {"reserved", offsetof(AnomalyNtePlayerTeleportPreloadRequestV1, reserved)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteMapLandmarkSnapshotV1",
        sizeof(AnomalyNteMapLandmarkSnapshotV1),
        alignof(AnomalyNteMapLandmarkSnapshotV1),
        {{"struct_size", offsetof(AnomalyNteMapLandmarkSnapshotV1, struct_size)},
         {"flags", offsetof(AnomalyNteMapLandmarkSnapshotV1, flags)},
         {"sequence", offsetof(AnomalyNteMapLandmarkSnapshotV1, sequence)},
         {"point_type", offsetof(AnomalyNteMapLandmarkSnapshotV1, point_type)},
         {"floor", offsetof(AnomalyNteMapLandmarkSnapshotV1, floor)},
         {"world_position", offsetof(AnomalyNteMapLandmarkSnapshotV1, world_position)},
         {"destination", offsetof(AnomalyNteMapLandmarkSnapshotV1, destination)},
         {"teleport_id", offsetof(AnomalyNteMapLandmarkSnapshotV1, teleport_id)},
         {"world", offsetof(AnomalyNteMapLandmarkSnapshotV1, world)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteMapLandmarkTeleportRequestV1",
        sizeof(AnomalyNteMapLandmarkTeleportRequestV1),
        alignof(AnomalyNteMapLandmarkTeleportRequestV1),
        {{"struct_size", offsetof(AnomalyNteMapLandmarkTeleportRequestV1, struct_size)},
         {"mode", offsetof(AnomalyNteMapLandmarkTeleportRequestV1, mode)},
         {"sequence", offsetof(AnomalyNteMapLandmarkTeleportRequestV1, sequence)},
         {"index", offsetof(AnomalyNteMapLandmarkTeleportRequestV1, index)},
         {"flags", offsetof(AnomalyNteMapLandmarkTeleportRequestV1, flags)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteMapLandmarksServiceV1",
        sizeof(AnomalyNteMapLandmarksServiceV1),
        alignof(AnomalyNteMapLandmarksServiceV1),
        {{"struct_size", offsetof(AnomalyNteMapLandmarksServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyNteMapLandmarksServiceV1, service_version)},
         {"user", offsetof(AnomalyNteMapLandmarksServiceV1, user)},
         {"sequence", offsetof(AnomalyNteMapLandmarksServiceV1, sequence)},
         {"count", offsetof(AnomalyNteMapLandmarksServiceV1, count)},
         {"snapshot_at", offsetof(AnomalyNteMapLandmarksServiceV1, snapshot_at)},
         {"teleport", offsetof(AnomalyNteMapLandmarksServiceV1, teleport)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteNavigationServiceV1",
        sizeof(AnomalyNteNavigationServiceV1),
        alignof(AnomalyNteNavigationServiceV1),
        {{"struct_size", offsetof(AnomalyNteNavigationServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyNteNavigationServiceV1, service_version)},
         {"user", offsetof(AnomalyNteNavigationServiceV1, user)},
         {"move_to_location",
          offsetof(AnomalyNteNavigationServiceV1, move_to_location)},
         {"stop_movement",
          offsetof(AnomalyNteNavigationServiceV1, stop_movement)}},
        false);
    AppendStruct(
        output,
        "AnomalyNtePickupRequestV1",
        sizeof(AnomalyNtePickupRequestV1),
        alignof(AnomalyNtePickupRequestV1),
        {{"struct_size", offsetof(AnomalyNtePickupRequestV1, struct_size)},
         {"flags", offsetof(AnomalyNtePickupRequestV1, flags)},
         {"radius", offsetof(AnomalyNtePickupRequestV1, radius)},
         {"maximum_items", offsetof(AnomalyNtePickupRequestV1, maximum_items)},
         {"reserved", offsetof(AnomalyNtePickupRequestV1, reserved)}},
        false);
    AppendStruct(
        output,
        "AnomalyNtePickupSnapshotV1",
        sizeof(AnomalyNtePickupSnapshotV1),
        alignof(AnomalyNtePickupSnapshotV1),
        {{"struct_size", offsetof(AnomalyNtePickupSnapshotV1, struct_size)},
         {"flags", offsetof(AnomalyNtePickupSnapshotV1, flags)},
         {"sequence", offsetof(AnomalyNtePickupSnapshotV1, sequence)},
         {"state", offsetof(AnomalyNtePickupSnapshotV1, state)},
         {"status", offsetof(AnomalyNtePickupSnapshotV1, status)},
         {"nearby", offsetof(AnomalyNtePickupSnapshotV1, nearby)},
         {"triggered", offsetof(AnomalyNtePickupSnapshotV1, triggered)},
         {"confirmed", offsetof(AnomalyNtePickupSnapshotV1, confirmed)},
         {"checking", offsetof(AnomalyNtePickupSnapshotV1, checking)},
         {"unconfirmed", offsetof(AnomalyNtePickupSnapshotV1, unconfirmed)},
         {"skipped", offsetof(AnomalyNtePickupSnapshotV1, skipped)}},
        false);
    AppendStruct(
        output,
        "AnomalyNtePickupServiceV1",
        sizeof(AnomalyNtePickupServiceV1),
        alignof(AnomalyNtePickupServiceV1),
        {{"struct_size", offsetof(AnomalyNtePickupServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyNtePickupServiceV1, service_version)},
         {"user", offsetof(AnomalyNtePickupServiceV1, user)},
         {"request_nearby", offsetof(AnomalyNtePickupServiceV1, request_nearby)},
         {"snapshot", offsetof(AnomalyNtePickupServiceV1, snapshot)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteUiButtonSnapshotV1",
        sizeof(AnomalyNteUiButtonSnapshotV1),
        alignof(AnomalyNteUiButtonSnapshotV1),
        {{"struct_size", offsetof(AnomalyNteUiButtonSnapshotV1, struct_size)},
         {"kind", offsetof(AnomalyNteUiButtonSnapshotV1, kind)},
         {"catalog_sequence", offsetof(AnomalyNteUiButtonSnapshotV1, catalog_sequence)},
         {"button", offsetof(AnomalyNteUiButtonSnapshotV1, button)},
         {"index", offsetof(AnomalyNteUiButtonSnapshotV1, index)},
         {"category", offsetof(AnomalyNteUiButtonSnapshotV1, category)},
         {"reasons", offsetof(AnomalyNteUiButtonSnapshotV1, reasons)},
         {"depth", offsetof(AnomalyNteUiButtonSnapshotV1, depth)},
         {"name", offsetof(AnomalyNteUiButtonSnapshotV1, name)},
         {"class_name", offsetof(AnomalyNteUiButtonSnapshotV1, class_name)},
         {"window", offsetof(AnomalyNteUiButtonSnapshotV1, window)},
         {"owner", offsetof(AnomalyNteUiButtonSnapshotV1, owner)},
         {"root", offsetof(AnomalyNteUiButtonSnapshotV1, root)},
         {"cause", offsetof(AnomalyNteUiButtonSnapshotV1, cause)},
         {"text", offsetof(AnomalyNteUiButtonSnapshotV1, text)},
         {"path", offsetof(AnomalyNteUiButtonSnapshotV1, path)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteUiWindowSnapshotV1",
        sizeof(AnomalyNteUiWindowSnapshotV1),
        alignof(AnomalyNteUiWindowSnapshotV1),
        {{"struct_size", offsetof(AnomalyNteUiWindowSnapshotV1, struct_size)},
         {"flags", offsetof(AnomalyNteUiWindowSnapshotV1, flags)},
         {"catalog_sequence", offsetof(AnomalyNteUiWindowSnapshotV1, catalog_sequence)},
         {"index", offsetof(AnomalyNteUiWindowSnapshotV1, index)},
         {"reserved", offsetof(AnomalyNteUiWindowSnapshotV1, reserved)},
         {"layer", offsetof(AnomalyNteUiWindowSnapshotV1, layer)},
         {"window", offsetof(AnomalyNteUiWindowSnapshotV1, window)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteUiButtonsStatusV1",
        sizeof(AnomalyNteUiButtonsStatusV1),
        alignof(AnomalyNteUiButtonsStatusV1),
        {{"struct_size", offsetof(AnomalyNteUiButtonsStatusV1, struct_size)},
         {"flags", offsetof(AnomalyNteUiButtonsStatusV1, flags)},
         {"catalog_sequence", offsetof(AnomalyNteUiButtonsStatusV1, catalog_sequence)},
         {"button_count", offsetof(AnomalyNteUiButtonsStatusV1, button_count)},
         {"window_count", offsetof(AnomalyNteUiButtonsStatusV1, window_count)},
         {"clickable_count", offsetof(AnomalyNteUiButtonsStatusV1, clickable_count)},
         {"blocked_count", offsetof(AnomalyNteUiButtonsStatusV1, blocked_count)},
         {"hidden_count", offsetof(AnomalyNteUiButtonsStatusV1, hidden_count)},
         {"open_requests", offsetof(AnomalyNteUiButtonsStatusV1, open_requests)},
         {"objects_scanned", offsetof(AnomalyNteUiButtonsStatusV1, objects_scanned)},
         {"process_event_calls", offsetof(AnomalyNteUiButtonsStatusV1, process_event_calls)},
         {"scan_ticks", offsetof(AnomalyNteUiButtonsStatusV1, scan_ticks)},
         {"scan_milliseconds", offsetof(AnomalyNteUiButtonsStatusV1, scan_milliseconds)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteUiButtonQueryV1",
        sizeof(AnomalyNteUiButtonQueryV1),
        alignof(AnomalyNteUiButtonQueryV1),
        {{"struct_size", offsetof(AnomalyNteUiButtonQueryV1, struct_size)},
         {"category_mask", offsetof(AnomalyNteUiButtonQueryV1, category_mask)},
         {"catalog_sequence", offsetof(AnomalyNteUiButtonQueryV1, catalog_sequence)},
         {"name", offsetof(AnomalyNteUiButtonQueryV1, name)},
         {"window", offsetof(AnomalyNteUiButtonQueryV1, window)},
         {"text", offsetof(AnomalyNteUiButtonQueryV1, text)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteUiButtonClickRequestV1",
        sizeof(AnomalyNteUiButtonClickRequestV1),
        alignof(AnomalyNteUiButtonClickRequestV1),
        {{"struct_size", offsetof(AnomalyNteUiButtonClickRequestV1, struct_size)},
         {"flags", offsetof(AnomalyNteUiButtonClickRequestV1, flags)},
         {"button", offsetof(AnomalyNteUiButtonClickRequestV1, button)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteUiButtonRequestSnapshotV1",
        sizeof(AnomalyNteUiButtonRequestSnapshotV1),
        alignof(AnomalyNteUiButtonRequestSnapshotV1),
        {{"struct_size", offsetof(AnomalyNteUiButtonRequestSnapshotV1, struct_size)},
         {"kind", offsetof(AnomalyNteUiButtonRequestSnapshotV1, kind)},
         {"request", offsetof(AnomalyNteUiButtonRequestSnapshotV1, request)},
         {"state", offsetof(AnomalyNteUiButtonRequestSnapshotV1, state)},
         {"status", offsetof(AnomalyNteUiButtonRequestSnapshotV1, status)},
         {"catalog_sequence", offsetof(AnomalyNteUiButtonRequestSnapshotV1, catalog_sequence)},
         {"reasons", offsetof(AnomalyNteUiButtonRequestSnapshotV1, reasons)},
         {"outcome", offsetof(AnomalyNteUiButtonRequestSnapshotV1, outcome)},
         {"invocations", offsetof(AnomalyNteUiButtonRequestSnapshotV1, invocations)},
         {"hit_count", offsetof(AnomalyNteUiButtonRequestSnapshotV1, hit_count)},
         {"checked", offsetof(AnomalyNteUiButtonRequestSnapshotV1, checked)},
         {"process_event_calls", offsetof(AnomalyNteUiButtonRequestSnapshotV1, process_event_calls)},
         {"detail", offsetof(AnomalyNteUiButtonRequestSnapshotV1, detail)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteUiButtonsServiceV1",
        sizeof(AnomalyNteUiButtonsServiceV1),
        alignof(AnomalyNteUiButtonsServiceV1),
        {{"struct_size", offsetof(AnomalyNteUiButtonsServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyNteUiButtonsServiceV1, service_version)},
         {"user", offsetof(AnomalyNteUiButtonsServiceV1, user)},
         {"status", offsetof(AnomalyNteUiButtonsServiceV1, status)},
         {"button_at", offsetof(AnomalyNteUiButtonsServiceV1, button_at)},
         {"window_at", offsetof(AnomalyNteUiButtonsServiceV1, window_at)},
         {"find", offsetof(AnomalyNteUiButtonsServiceV1, find)},
         {"request_scan", offsetof(AnomalyNteUiButtonsServiceV1, request_scan)},
         {"request_pick", offsetof(AnomalyNteUiButtonsServiceV1, request_pick)},
         {"request_click", offsetof(AnomalyNteUiButtonsServiceV1, request_click)},
         {"request_snapshot", offsetof(AnomalyNteUiButtonsServiceV1, request_snapshot)},
         {"pick_hit_at", offsetof(AnomalyNteUiButtonsServiceV1, pick_hit_at)},
         {"cancel", offsetof(AnomalyNteUiButtonsServiceV1, cancel)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteEntityFrameV1",
        sizeof(AnomalyNteEntityFrameV1),
        alignof(AnomalyNteEntityFrameV1),
        {{"struct_size", offsetof(AnomalyNteEntityFrameV1, struct_size)},
         {"flags", offsetof(AnomalyNteEntityFrameV1, flags)},
         {"generation", offsetof(AnomalyNteEntityFrameV1, generation)},
         {"sequence", offsetof(AnomalyNteEntityFrameV1, sequence)},
         {"entity_count", offsetof(AnomalyNteEntityFrameV1, entity_count)},
         {"reserved", offsetof(AnomalyNteEntityFrameV1, reserved)},
         {"camera_position", offsetof(AnomalyNteEntityFrameV1, camera_position)},
         {"camera_rotation", offsetof(AnomalyNteEntityFrameV1, camera_rotation)},
         {"horizontal_fov_degrees", offsetof(AnomalyNteEntityFrameV1, horizontal_fov_degrees)},
         {"reserved2", offsetof(AnomalyNteEntityFrameV1, reserved2)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteEntitySnapshotV1",
        sizeof(AnomalyNteEntitySnapshotV1),
        alignof(AnomalyNteEntitySnapshotV1),
        {{"struct_size", offsetof(AnomalyNteEntitySnapshotV1, struct_size)},
         {"flags", offsetof(AnomalyNteEntitySnapshotV1, flags)},
         {"handle", offsetof(AnomalyNteEntitySnapshotV1, handle)},
         {"entity_id", offsetof(AnomalyNteEntitySnapshotV1, entity_id)},
         {"class_id", offsetof(AnomalyNteEntitySnapshotV1, class_id)},
         {"entity_name_id", offsetof(AnomalyNteEntitySnapshotV1, entity_name_id)},
         {"class_name_id", offsetof(AnomalyNteEntitySnapshotV1, class_name_id)},
         {"bounds_center", offsetof(AnomalyNteEntitySnapshotV1, bounds_center)},
         {"bounds_extent", offsetof(AnomalyNteEntitySnapshotV1, bounds_extent)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteEntityPageRequestV1",
        sizeof(AnomalyNteEntityPageRequestV1),
        alignof(AnomalyNteEntityPageRequestV1),
        {{"struct_size", offsetof(AnomalyNteEntityPageRequestV1, struct_size)},
         {"flags", offsetof(AnomalyNteEntityPageRequestV1, flags)},
         {"generation", offsetof(AnomalyNteEntityPageRequestV1, generation)},
         {"offset", offsetof(AnomalyNteEntityPageRequestV1, offset)},
         {"capacity", offsetof(AnomalyNteEntityPageRequestV1, capacity)},
         {"class_id", offsetof(AnomalyNteEntityPageRequestV1, class_id)},
         {"class_name_id", offsetof(AnomalyNteEntityPageRequestV1, class_name_id)},
         {"entity_name_id", offsetof(AnomalyNteEntityPageRequestV1, entity_name_id)},
         {"required_flags", offsetof(AnomalyNteEntityPageRequestV1, required_flags)},
         {"excluded_flags", offsetof(AnomalyNteEntityPageRequestV1, excluded_flags)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteEntityPageResultV1",
        sizeof(AnomalyNteEntityPageResultV1),
        alignof(AnomalyNteEntityPageResultV1),
        {{"struct_size", offsetof(AnomalyNteEntityPageResultV1, struct_size)},
         {"flags", offsetof(AnomalyNteEntityPageResultV1, flags)},
         {"generation", offsetof(AnomalyNteEntityPageResultV1, generation)},
         {"sequence", offsetof(AnomalyNteEntityPageResultV1, sequence)},
         {"total_matches", offsetof(AnomalyNteEntityPageResultV1, total_matches)},
         {"returned", offsetof(AnomalyNteEntityPageResultV1, returned)},
         {"next_offset", offsetof(AnomalyNteEntityPageResultV1, next_offset)},
         {"reserved", offsetof(AnomalyNteEntityPageResultV1, reserved)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteEntityComponentBoundsV1",
        sizeof(AnomalyNteEntityComponentBoundsV1),
        alignof(AnomalyNteEntityComponentBoundsV1),
        {{"struct_size", offsetof(AnomalyNteEntityComponentBoundsV1, struct_size)},
         {"flags", offsetof(AnomalyNteEntityComponentBoundsV1, flags)},
         {"entity", offsetof(AnomalyNteEntityComponentBoundsV1, entity)},
         {"sequence", offsetof(AnomalyNteEntityComponentBoundsV1, sequence)},
         {"bounds_center", offsetof(AnomalyNteEntityComponentBoundsV1, bounds_center)},
         {"bounds_extent", offsetof(AnomalyNteEntityComponentBoundsV1, bounds_extent)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteEntityBoolPropertyV1",
        sizeof(AnomalyNteEntityBoolPropertyV1),
        alignof(AnomalyNteEntityBoolPropertyV1),
        {{"struct_size", offsetof(AnomalyNteEntityBoolPropertyV1, struct_size)},
         {"flags", offsetof(AnomalyNteEntityBoolPropertyV1, flags)},
         {"entity", offsetof(AnomalyNteEntityBoolPropertyV1, entity)},
         {"sequence", offsetof(AnomalyNteEntityBoolPropertyV1, sequence)},
         {"value", offsetof(AnomalyNteEntityBoolPropertyV1, value)},
         {"reserved", offsetof(AnomalyNteEntityBoolPropertyV1, reserved)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteEntitiesServiceV1",
        sizeof(AnomalyNteEntitiesServiceV1),
        alignof(AnomalyNteEntitiesServiceV1),
        {{"struct_size", offsetof(AnomalyNteEntitiesServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyNteEntitiesServiceV1, service_version)},
         {"user", offsetof(AnomalyNteEntitiesServiceV1, user)},
         {"frame", offsetof(AnomalyNteEntitiesServiceV1, frame)},
         {"snapshot_at", offsetof(AnomalyNteEntitiesServiceV1, snapshot_at)},
         {"class_name_utf8", offsetof(AnomalyNteEntitiesServiceV1, class_name_utf8)},
         {"entity_name_utf8", offsetof(AnomalyNteEntitiesServiceV1, entity_name_utf8)},
         {"page", offsetof(AnomalyNteEntitiesServiceV1, page)},
         {"component_bounds", offsetof(AnomalyNteEntitiesServiceV1, component_bounds)},
         {"bool_property", offsetof(AnomalyNteEntitiesServiceV1, bool_property)},
         {"fname_property_utf8", offsetof(AnomalyNteEntitiesServiceV1, fname_property_utf8)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteActorsServiceV1",
        sizeof(AnomalyNteActorsServiceV1),
        alignof(AnomalyNteActorsServiceV1),
        {{"struct_size", offsetof(AnomalyNteActorsServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyNteActorsServiceV1, service_version)},
         {"user", offsetof(AnomalyNteActorsServiceV1, user)},
         {"frame", offsetof(AnomalyNteActorsServiceV1, frame)},
         {"snapshot_at", offsetof(AnomalyNteActorsServiceV1, snapshot_at)},
         {"class_name_utf8", offsetof(AnomalyNteActorsServiceV1, class_name_utf8)},
         {"entity_name_utf8", offsetof(AnomalyNteActorsServiceV1, entity_name_utf8)},
         {"page", offsetof(AnomalyNteActorsServiceV1, page)},
         {"component_bounds", offsetof(AnomalyNteActorsServiceV1, component_bounds)},
         {"bool_property", offsetof(AnomalyNteActorsServiceV1, bool_property)},
         {"fname_property_utf8", offsetof(AnomalyNteActorsServiceV1, fname_property_utf8)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteCombatantSnapshotV1",
        sizeof(AnomalyNteCombatantSnapshotV1),
        alignof(AnomalyNteCombatantSnapshotV1),
        {{"struct_size", offsetof(AnomalyNteCombatantSnapshotV1, struct_size)},
         {"flags", offsetof(AnomalyNteCombatantSnapshotV1, flags)},
         {"sequence", offsetof(AnomalyNteCombatantSnapshotV1, sequence)},
         {"world", offsetof(AnomalyNteCombatantSnapshotV1, world)},
         {"character", offsetof(AnomalyNteCombatantSnapshotV1, character)},
         {"target", offsetof(AnomalyNteCombatantSnapshotV1, target)},
         {"hp", offsetof(AnomalyNteCombatantSnapshotV1, hp)},
         {"max_hp", offsetof(AnomalyNteCombatantSnapshotV1, max_hp)},
         {"shield", offsetof(AnomalyNteCombatantSnapshotV1, shield)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteDamageEventV1",
        sizeof(AnomalyNteDamageEventV1),
        alignof(AnomalyNteDamageEventV1),
        {{"struct_size", offsetof(AnomalyNteDamageEventV1, struct_size)},
         {"flags", offsetof(AnomalyNteDamageEventV1, flags)},
         {"sequence", offsetof(AnomalyNteDamageEventV1, sequence)},
         {"tick_sequence", offsetof(AnomalyNteDamageEventV1, tick_sequence)},
         {"world", offsetof(AnomalyNteDamageEventV1, world)},
         {"attacker", offsetof(AnomalyNteDamageEventV1, attacker)},
         {"victim", offsetof(AnomalyNteDamageEventV1, victim)},
         {"source_id", offsetof(AnomalyNteDamageEventV1, source_id)},
         {"display_damage", offsetof(AnomalyNteDamageEventV1, display_damage)},
         {"basic_damage", offsetof(AnomalyNteDamageEventV1, basic_damage)},
         {"final_damage", offsetof(AnomalyNteDamageEventV1, final_damage)},
         {"hit_location", offsetof(AnomalyNteDamageEventV1, hit_location)},
         {"damage_type", offsetof(AnomalyNteDamageEventV1, damage_type)},
         {"display_type", offsetof(AnomalyNteDamageEventV1, display_type)},
         {"reaction_type", offsetof(AnomalyNteDamageEventV1, reaction_type)},
         {"reaction_display_type", offsetof(AnomalyNteDamageEventV1, reaction_display_type)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteCombatEventV1",
        sizeof(AnomalyNteCombatEventV1),
        alignof(AnomalyNteCombatEventV1),
        {{"struct_size", offsetof(AnomalyNteCombatEventV1, struct_size)},
         {"kind", offsetof(AnomalyNteCombatEventV1, kind)},
         {"flags", offsetof(AnomalyNteCombatEventV1, flags)},
         {"sequence", offsetof(AnomalyNteCombatEventV1, sequence)},
         {"tick_sequence", offsetof(AnomalyNteCombatEventV1, tick_sequence)},
         {"world", offsetof(AnomalyNteCombatEventV1, world)},
         {"source", offsetof(AnomalyNteCombatEventV1, source)},
         {"target", offsetof(AnomalyNteCombatEventV1, target)},
         {"name_id", offsetof(AnomalyNteCombatEventV1, name_id)},
         {"value", offsetof(AnomalyNteCombatEventV1, value)},
         {"basic_value", offsetof(AnomalyNteCombatEventV1, basic_value)},
         {"final_value", offsetof(AnomalyNteCombatEventV1, final_value)},
         {"duration_seconds", offsetof(AnomalyNteCombatEventV1, duration_seconds)},
         {"stack_count", offsetof(AnomalyNteCombatEventV1, stack_count)},
         {"damage_type", offsetof(AnomalyNteCombatEventV1, damage_type)},
         {"display_type", offsetof(AnomalyNteCombatEventV1, display_type)},
         {"reaction_type", offsetof(AnomalyNteCombatEventV1, reaction_type)},
         {"reaction_display_type", offsetof(AnomalyNteCombatEventV1, reaction_display_type)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteCombatStatisticsRequestV1",
        sizeof(AnomalyNteCombatStatisticsRequestV1),
        alignof(AnomalyNteCombatStatisticsRequestV1),
        {{"struct_size", offsetof(AnomalyNteCombatStatisticsRequestV1, struct_size)},
         {"flags", offsetof(AnomalyNteCombatStatisticsRequestV1, flags)},
         {"world", offsetof(AnomalyNteCombatStatisticsRequestV1, world)},
         {"character", offsetof(AnomalyNteCombatStatisticsRequestV1, character)},
         {"source_id", offsetof(AnomalyNteCombatStatisticsRequestV1, source_id)},
         {"direction", offsetof(AnomalyNteCombatStatisticsRequestV1, direction)},
         {"reserved", offsetof(AnomalyNteCombatStatisticsRequestV1, reserved)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteCombatStatisticsV1",
        sizeof(AnomalyNteCombatStatisticsV1),
        alignof(AnomalyNteCombatStatisticsV1),
        {{"struct_size", offsetof(AnomalyNteCombatStatisticsV1, struct_size)},
         {"flags", offsetof(AnomalyNteCombatStatisticsV1, flags)},
         {"through_sequence", offsetof(AnomalyNteCombatStatisticsV1, through_sequence)},
         {"hit_count", offsetof(AnomalyNteCombatStatisticsV1, hit_count)},
         {"critical_count", offsetof(AnomalyNteCombatStatisticsV1, critical_count)},
         {"head_hit_count", offsetof(AnomalyNteCombatStatisticsV1, head_hit_count)},
         {"display_damage_total", offsetof(AnomalyNteCombatStatisticsV1, display_damage_total)},
         {"basic_damage_total", offsetof(AnomalyNteCombatStatisticsV1, basic_damage_total)},
         {"final_damage_total", offsetof(AnomalyNteCombatStatisticsV1, final_damage_total)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteCombatServiceV1",
        sizeof(AnomalyNteCombatServiceV1),
        alignof(AnomalyNteCombatServiceV1),
        {{"struct_size", offsetof(AnomalyNteCombatServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyNteCombatServiceV1, service_version)},
         {"user", offsetof(AnomalyNteCombatServiceV1, user)},
         {"current_combatant", offsetof(AnomalyNteCombatServiceV1, current_combatant)},
         {"latest_damage_sequence", offsetof(AnomalyNteCombatServiceV1, latest_damage_sequence)},
         {"next_damage_event", offsetof(AnomalyNteCombatServiceV1, next_damage_event)},
         {"statistics", offsetof(AnomalyNteCombatServiceV1, statistics)},
         {"source_name_utf8", offsetof(AnomalyNteCombatServiceV1, source_name_utf8)},
         {"participant_path_utf8", offsetof(AnomalyNteCombatServiceV1, participant_path_utf8)},
         {"latest_event_sequence", offsetof(AnomalyNteCombatServiceV1, latest_event_sequence)},
         {"next_event", offsetof(AnomalyNteCombatServiceV1, next_event)},
         {"event_name_utf8", offsetof(AnomalyNteCombatServiceV1, event_name_utf8)},
         {"participant_display_name_utf8", offsetof(AnomalyNteCombatServiceV1, participant_display_name_utf8)},
         {"latest_applied_damage_sequence", offsetof(AnomalyNteCombatServiceV1, latest_applied_damage_sequence)},
         {"next_applied_damage_event", offsetof(AnomalyNteCombatServiceV1, next_applied_damage_event)}},
        false);
    AppendStruct(output,
        "AnomalyNteAccountServiceV1",
        sizeof(AnomalyNteAccountServiceV1),
        alignof(AnomalyNteAccountServiceV1),
        {{"struct_size", offsetof(AnomalyNteAccountServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyNteAccountServiceV1, service_version)},
         {"user", offsetof(AnomalyNteAccountServiceV1, user)},
         {"uid_utf8", offsetof(AnomalyNteAccountServiceV1, uid_utf8)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteSkillFrameV1",
        sizeof(AnomalyNteSkillFrameV1),
        alignof(AnomalyNteSkillFrameV1),
        {{"struct_size", offsetof(AnomalyNteSkillFrameV1, struct_size)},
         {"flags", offsetof(AnomalyNteSkillFrameV1, flags)},
         {"generation", offsetof(AnomalyNteSkillFrameV1, generation)},
         {"sequence", offsetof(AnomalyNteSkillFrameV1, sequence)},
         {"character", offsetof(AnomalyNteSkillFrameV1, character)},
         {"skill_count", offsetof(AnomalyNteSkillFrameV1, skill_count)},
         {"reserved", offsetof(AnomalyNteSkillFrameV1, reserved)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteSkillSnapshotV1",
        sizeof(AnomalyNteSkillSnapshotV1),
        alignof(AnomalyNteSkillSnapshotV1),
        {{"struct_size", offsetof(AnomalyNteSkillSnapshotV1, struct_size)},
         {"flags", offsetof(AnomalyNteSkillSnapshotV1, flags)},
         {"handle", offsetof(AnomalyNteSkillSnapshotV1, handle)},
         {"character", offsetof(AnomalyNteSkillSnapshotV1, character)},
         {"ability_class", offsetof(AnomalyNteSkillSnapshotV1, ability_class)},
         {"sequence", offsetof(AnomalyNteSkillSnapshotV1, sequence)},
         {"level", offsetof(AnomalyNteSkillSnapshotV1, level)},
         {"input_id", offsetof(AnomalyNteSkillSnapshotV1, input_id)},
         {"cooldown_remaining_seconds", offsetof(AnomalyNteSkillSnapshotV1, cooldown_remaining_seconds)},
         {"cooldown_duration_seconds", offsetof(AnomalyNteSkillSnapshotV1, cooldown_duration_seconds)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteSkillPageRequestV1",
        sizeof(AnomalyNteSkillPageRequestV1),
        alignof(AnomalyNteSkillPageRequestV1),
        {{"struct_size", offsetof(AnomalyNteSkillPageRequestV1, struct_size)},
         {"flags", offsetof(AnomalyNteSkillPageRequestV1, flags)},
         {"generation", offsetof(AnomalyNteSkillPageRequestV1, generation)},
         {"offset", offsetof(AnomalyNteSkillPageRequestV1, offset)},
         {"capacity", offsetof(AnomalyNteSkillPageRequestV1, capacity)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteSkillPageResultV1",
        sizeof(AnomalyNteSkillPageResultV1),
        alignof(AnomalyNteSkillPageResultV1),
        {{"struct_size", offsetof(AnomalyNteSkillPageResultV1, struct_size)},
         {"flags", offsetof(AnomalyNteSkillPageResultV1, flags)},
         {"generation", offsetof(AnomalyNteSkillPageResultV1, generation)},
         {"sequence", offsetof(AnomalyNteSkillPageResultV1, sequence)},
         {"total_skills", offsetof(AnomalyNteSkillPageResultV1, total_skills)},
         {"returned", offsetof(AnomalyNteSkillPageResultV1, returned)},
         {"next_offset", offsetof(AnomalyNteSkillPageResultV1, next_offset)},
         {"reserved", offsetof(AnomalyNteSkillPageResultV1, reserved)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteSkillsServiceV1",
        sizeof(AnomalyNteSkillsServiceV1),
        alignof(AnomalyNteSkillsServiceV1),
        {{"struct_size", offsetof(AnomalyNteSkillsServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyNteSkillsServiceV1, service_version)},
         {"user", offsetof(AnomalyNteSkillsServiceV1, user)},
         {"frame", offsetof(AnomalyNteSkillsServiceV1, frame)},
         {"snapshot_at", offsetof(AnomalyNteSkillsServiceV1, snapshot_at)},
         {"page", offsetof(AnomalyNteSkillsServiceV1, page)},
         {"ability_path_utf8", offsetof(AnomalyNteSkillsServiceV1, ability_path_utf8)},
         {"snapshot_by_handle", offsetof(AnomalyNteSkillsServiceV1, snapshot_by_handle)},
         {"ability_display_name_utf8", offsetof(AnomalyNteSkillsServiceV1, ability_display_name_utf8)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteSkillInvocationRequestV1",
        sizeof(AnomalyNteSkillInvocationRequestV1),
        alignof(AnomalyNteSkillInvocationRequestV1),
        {{"struct_size", offsetof(AnomalyNteSkillInvocationRequestV1, struct_size)},
         {"flags", offsetof(AnomalyNteSkillInvocationRequestV1, flags)},
         {"world", offsetof(AnomalyNteSkillInvocationRequestV1, world)},
         {"character", offsetof(AnomalyNteSkillInvocationRequestV1, character)},
         {"skill", offsetof(AnomalyNteSkillInvocationRequestV1, skill)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteSkillInvocationResultV1",
        sizeof(AnomalyNteSkillInvocationResultV1),
        alignof(AnomalyNteSkillInvocationResultV1),
        {{"struct_size", offsetof(AnomalyNteSkillInvocationResultV1, struct_size)},
         {"flags", offsetof(AnomalyNteSkillInvocationResultV1, flags)},
         {"tick_sequence", offsetof(AnomalyNteSkillInvocationResultV1, tick_sequence)},
         {"accepted", offsetof(AnomalyNteSkillInvocationResultV1, accepted)},
         {"reserved", offsetof(AnomalyNteSkillInvocationResultV1, reserved)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteSkillInvocationServiceV1",
        sizeof(AnomalyNteSkillInvocationServiceV1),
        alignof(AnomalyNteSkillInvocationServiceV1),
        {{"struct_size", offsetof(AnomalyNteSkillInvocationServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyNteSkillInvocationServiceV1, service_version)},
         {"user", offsetof(AnomalyNteSkillInvocationServiceV1, user)},
         {"activate", offsetof(AnomalyNteSkillInvocationServiceV1, activate)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteSnapshotMetricsV1",
        sizeof(AnomalyNteSnapshotMetricsV1),
        alignof(AnomalyNteSnapshotMetricsV1),
        {{"struct_size", offsetof(AnomalyNteSnapshotMetricsV1, struct_size)},
         {"flags", offsetof(AnomalyNteSnapshotMetricsV1, flags)},
         {"tick_sequence", offsetof(AnomalyNteSnapshotMetricsV1, tick_sequence)},
         {"session_event_sequence", offsetof(AnomalyNteSnapshotMetricsV1, session_event_sequence)},
         {"snapshot_tick_count", offsetof(AnomalyNteSnapshotMetricsV1, snapshot_tick_count)},
         {"latest_snapshot_cost_micros", offsetof(AnomalyNteSnapshotMetricsV1, latest_snapshot_cost_micros)},
         {"total_snapshot_cost_micros", offsetof(AnomalyNteSnapshotMetricsV1, total_snapshot_cost_micros)},
         {"max_snapshot_cost_micros", offsetof(AnomalyNteSnapshotMetricsV1, max_snapshot_cost_micros)},
         {"player_refresh_count", offsetof(AnomalyNteSnapshotMetricsV1, player_refresh_count)},
         {"player_cache_hit_count", offsetof(AnomalyNteSnapshotMetricsV1, player_cache_hit_count)},
         {"entity_refresh_count", offsetof(AnomalyNteSnapshotMetricsV1, entity_refresh_count)},
         {"entity_cache_hit_count", offsetof(AnomalyNteSnapshotMetricsV1, entity_cache_hit_count)},
         {"entity_page_request_count", offsetof(AnomalyNteSnapshotMetricsV1, entity_page_request_count)},
         {"entity_page_cache_hit_count", offsetof(AnomalyNteSnapshotMetricsV1, entity_page_cache_hit_count)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteMetricsServiceV1",
        sizeof(AnomalyNteMetricsServiceV1),
        alignof(AnomalyNteMetricsServiceV1),
        {{"struct_size", offsetof(AnomalyNteMetricsServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyNteMetricsServiceV1, service_version)},
         {"user", offsetof(AnomalyNteMetricsServiceV1, user)},
         {"snapshot", offsetof(AnomalyNteMetricsServiceV1, snapshot)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteEscMenuButtonSpecV1",
        sizeof(AnomalyNteEscMenuButtonSpecV1),
        alignof(AnomalyNteEscMenuButtonSpecV1),
        {{"struct_size", offsetof(AnomalyNteEscMenuButtonSpecV1, struct_size)},
         {"flags", offsetof(AnomalyNteEscMenuButtonSpecV1, flags)},
         {"id", offsetof(AnomalyNteEscMenuButtonSpecV1, id)},
         {"label", offsetof(AnomalyNteEscMenuButtonSpecV1, label)},
         {"icon_format", offsetof(AnomalyNteEscMenuButtonSpecV1, icon_format)},
         {"reserved", offsetof(AnomalyNteEscMenuButtonSpecV1, reserved)},
         {"icon_bytes", offsetof(AnomalyNteEscMenuButtonSpecV1, icon_bytes)}},
        false);
    AppendStruct(
        output,
        "AnomalyNteEscMenuButtonServiceV1",
        sizeof(AnomalyNteEscMenuButtonServiceV1),
        alignof(AnomalyNteEscMenuButtonServiceV1),
        {{"struct_size", offsetof(AnomalyNteEscMenuButtonServiceV1, struct_size)},
         {"service_version", offsetof(AnomalyNteEscMenuButtonServiceV1, service_version)},
         {"user", offsetof(AnomalyNteEscMenuButtonServiceV1, user)},
         {"register_button", offsetof(AnomalyNteEscMenuButtonServiceV1, register_button)},
         {"unregister_button", offsetof(AnomalyNteEscMenuButtonServiceV1, unregister_button)}},
        true);
    output.append("  },\n");

    output.append("  \"services\": [\n");
    AppendService(output, ANOMALY_CORE_SERVICE_V1_ID,
        ANOMALY_CORE_SERVICE_V1_VERSION, "AnomalyCoreServiceV1", false);
    AppendService(output, ANOMALY_PLUGIN_STATE_SERVICE_V1_ID,
        ANOMALY_PLUGIN_STATE_SERVICE_V1_VERSION, "AnomalyPluginStateServiceV1", false);
    AppendService(output, ANOMALY_CONFIG_SERVICE_V1_ID,
        ANOMALY_CONFIG_SERVICE_V1_VERSION, "AnomalyConfigServiceV1", false);
    AppendService(output, ANOMALY_STORAGE_SERVICE_V1_ID,
        ANOMALY_STORAGE_SERVICE_V1_VERSION, "AnomalyStorageServiceV1", false);
    AppendService(output, ANOMALY_JSON_SERVICE_V1_ID,
        ANOMALY_JSON_SERVICE_V1_VERSION, "AnomalyJsonServiceV1", false);
    AppendService(output, ANOMALY_PROFILE_SERVICE_V1_ID,
        ANOMALY_PROFILE_SERVICE_V1_VERSION, "AnomalyProfileServiceV1", false);
    AppendService(output, ANOMALY_RUNTIME_INFO_SERVICE_V1_ID,
        ANOMALY_RUNTIME_INFO_SERVICE_V1_VERSION, "AnomalyRuntimeInfoServiceV1", false);
    AppendService(output, ANOMALY_DIAGNOSTICS_SERVICE_V1_ID,
        ANOMALY_DIAGNOSTICS_SERVICE_V1_VERSION, "AnomalyDiagnosticsServiceV1", false);
    AppendService(output, ANOMALY_GAME_LIFECYCLE_SERVICE_V1_ID,
        ANOMALY_GAME_LIFECYCLE_SERVICE_V1_VERSION, "AnomalyGameLifecycleServiceV1", false);
    AppendService(output, ANOMALY_CAMERA_CONTROL_SERVICE_V1_ID,
        ANOMALY_CAMERA_CONTROL_SERVICE_V1_VERSION, "AnomalyCameraControlServiceV1", false);
    AppendService(output, ANOMALY_SCHEDULER_SERVICE_V1_ID,
        ANOMALY_SCHEDULER_SERVICE_V1_VERSION, "AnomalySchedulerServiceV1", false);
    AppendService(output, ANOMALY_IPC_SERVICE_V1_ID,
        ANOMALY_IPC_SERVICE_V1_VERSION, "AnomalyIpcServiceV1", false);
    AppendService(output, ANOMALY_WEBSOCKET_SERVICE_V1_ID,
        ANOMALY_WEBSOCKET_SERVICE_V1_VERSION, "AnomalyWebSocketServiceV1", false);
    AppendService(output, ANOMALY_WEB_SERVICE_V1_ID,
        ANOMALY_WEB_SERVICE_V1_VERSION, "AnomalyWebServiceV1", false);
    AppendService(output, ANOMALY_COMMANDS_SERVICE_V1_ID,
        ANOMALY_COMMANDS_SERVICE_V1_VERSION, "AnomalyCommandsServiceV1", false);
    AppendService(output, ANOMALY_NOTIFICATIONS_SERVICE_V1_ID,
        ANOMALY_NOTIFICATIONS_SERVICE_V1_VERSION, "AnomalyNotificationsServiceV1", false);
    AppendService(output, ANOMALY_SIGNATURE_SERVICE_V1_ID,
        ANOMALY_SIGNATURE_SERVICE_V1_VERSION, "AnomalySignatureServiceV1", false);
    AppendService(output, ANOMALY_SIGNATURE_SERVICE_V2_ID,
        ANOMALY_SIGNATURE_SERVICE_V2_VERSION, "AnomalySignatureServiceV2", false);
    AppendService(output, ANOMALY_SIGNATURE_SERVICE_V3_ID,
        ANOMALY_SIGNATURE_SERVICE_V3_VERSION, "AnomalySignatureServiceV3", false);
    AppendService(output, ANOMALY_HOOK_SERVICE_V1_ID,
        ANOMALY_HOOK_SERVICE_V1_VERSION, "AnomalyHookServiceV1", false);
    AppendService(output, ANOMALY_HOOK_SERVICE_V2_ID,
        ANOMALY_HOOK_SERVICE_V2_VERSION, "AnomalyHookServiceV2", false);
    AppendService(output, ANOMALY_PATCH_SERVICE_V1_ID,
        ANOMALY_PATCH_SERVICE_V1_VERSION, "AnomalyPatchServiceV1", false);
    AppendService(output, ANOMALY_UI_SERVICE_V1_ID,
        ANOMALY_UI_SERVICE_V1_VERSION, "AnomalyUiServiceV1", false);
    AppendService(output, ANOMALY_WINDOW_SERVICE_V1_ID,
        ANOMALY_WINDOW_SERVICE_V1_VERSION, "AnomalyWindowServiceV1", false);
    AppendService(output, ANOMALY_FONT_SERVICE_V1_ID,
        ANOMALY_FONT_SERVICE_V1_VERSION, "AnomalyFontServiceV1", false);
    AppendService(output, ANOMALY_TEXTURE_SERVICE_V1_ID,
        ANOMALY_TEXTURE_SERVICE_V1_VERSION, "AnomalyTextureServiceV1", false);
    AppendService(output, ANOMALY_GPU_TEXTURE_SERVICE_V1_ID,
        ANOMALY_GPU_TEXTURE_SERVICE_V1_VERSION, "AnomalyGpuTextureServiceV1", false);
    AppendService(output, ANOMALY_INPUT_SERVICE_V1_ID,
        ANOMALY_INPUT_SERVICE_V1_VERSION, "AnomalyInputServiceV1", false);
    AppendService(output, ANOMALY_LOCALIZATION_SERVICE_V1_ID,
        ANOMALY_LOCALIZATION_SERVICE_V1_VERSION, "AnomalyLocalizationServiceV1", false);
    AppendService(output, ANOMALY_UE5_BUILD_SERVICE_V1_ID,
        ANOMALY_UE5_BUILD_SERVICE_V1_VERSION, "AnomalyUe5BuildServiceV1", false);
    AppendService(output, ANOMALY_UE5_AHUD_SERVICE_V1_ID,
        ANOMALY_UE5_AHUD_SERVICE_V1_VERSION, "AnomalyUe5AhudServiceV1", false);
    AppendService(
        output, ANOMALY_UE5_FRAMEWORK_SERVICE_V1_ID,
        ANOMALY_UE5_FRAMEWORK_SERVICE_V1_VERSION, "AnomalyUe5FrameworkServiceV1", false);
    AppendService(output, ANOMALY_UE5_PROCESS_EVENT_SERVICE_V1_ID,
        ANOMALY_UE5_PROCESS_EVENT_SERVICE_V1_VERSION, "AnomalyUe5ProcessEventServiceV1", false);
    AppendService(output, ANOMALY_MODS_SERVICE_V1_ID, ANOMALY_MODS_SERVICE_V1_VERSION, "AnomalyModsServiceV1", false);
    AppendService(output, ANOMALY_UE5_ASSETS_SERVICE_V1_ID,
        ANOMALY_UE5_ASSETS_SERVICE_V1_VERSION, "AnomalyUe5AssetsServiceV1", false);
    AppendService(output, ANOMALY_UE5_NAMES_SERVICE_V1_ID,
        ANOMALY_UE5_NAMES_SERVICE_V1_VERSION, "AnomalyUe5NamesServiceV1", false);
    AppendService(
        output, ANOMALY_UE5_OBJECTS_SERVICE_V1_ID,
        ANOMALY_UE5_OBJECTS_SERVICE_V1_VERSION, "AnomalyUe5ObjectsServiceV1", false);
    AppendService(output, ANOMALY_UE5_WORLD_SERVICE_V1_ID,
        ANOMALY_UE5_WORLD_SERVICE_V1_VERSION, "AnomalyUe5WorldServiceV1", false);
    AppendService(output, ANOMALY_UE5_STREAMING_SOURCE_SERVICE_V1_ID,
        ANOMALY_UE5_STREAMING_SOURCE_SERVICE_V1_VERSION,
        "AnomalyUe5StreamingSourceServiceV1", false);
    AppendService(output, ANOMALY_NTE_BUILD_SERVICE_V1_ID,
        ANOMALY_NTE_BUILD_SERVICE_V1_VERSION, "AnomalyNteBuildServiceV1", false);
    AppendService(output, ANOMALY_NTE_SESSION_SERVICE_V1_ID,
        ANOMALY_NTE_SESSION_SERVICE_V1_VERSION, "AnomalyNteSessionServiceV1", false);
    AppendService(output, ANOMALY_NTE_PLAYER_SERVICE_V1_ID,
        ANOMALY_NTE_PLAYER_SERVICE_V1_VERSION, "AnomalyNtePlayerServiceV1", false);
    AppendService(output, ANOMALY_NTE_PLAYER_TELEPORT_SERVICE_V1_ID,
        ANOMALY_NTE_PLAYER_TELEPORT_SERVICE_V1_VERSION, "AnomalyNtePlayerTeleportServiceV1", false);
    AppendService(output, ANOMALY_NTE_PLAYER_HOLD_SERVICE_V1_ID,
        ANOMALY_NTE_PLAYER_HOLD_SERVICE_V1_VERSION, "AnomalyNtePlayerHoldServiceV1", false);
    AppendService(output, ANOMALY_NTE_MAP_LANDMARKS_SERVICE_V1_ID,
        ANOMALY_NTE_MAP_LANDMARKS_SERVICE_V1_VERSION, "AnomalyNteMapLandmarksServiceV1", false);
    AppendService(output, ANOMALY_NTE_NAVIGATION_SERVICE_V1_ID,
        ANOMALY_NTE_NAVIGATION_SERVICE_V1_VERSION, "AnomalyNteNavigationServiceV1", false);
    AppendService(output, ANOMALY_NTE_PICKUP_SERVICE_V1_ID,
        ANOMALY_NTE_PICKUP_SERVICE_V1_VERSION, "AnomalyNtePickupServiceV1", false);
    AppendService(output, ANOMALY_NTE_UI_BUTTONS_SERVICE_V1_ID,
        ANOMALY_NTE_UI_BUTTONS_SERVICE_V1_VERSION, "AnomalyNteUiButtonsServiceV1", false);
    AppendService(output, ANOMALY_NTE_ENTITIES_SERVICE_V1_ID,
        ANOMALY_NTE_ENTITIES_SERVICE_V1_VERSION, "AnomalyNteEntitiesServiceV1", false);
    AppendService(output, ANOMALY_NTE_ACTORS_SERVICE_V1_ID,
        ANOMALY_NTE_ACTORS_SERVICE_V1_VERSION, "AnomalyNteActorsServiceV1", false);
    AppendService(output, ANOMALY_NTE_COMBAT_SERVICE_V1_ID,
        ANOMALY_NTE_COMBAT_SERVICE_V1_VERSION, "AnomalyNteCombatServiceV1", false);
    AppendService(output, ANOMALY_NTE_ACCOUNT_SERVICE_V1_ID,
        ANOMALY_NTE_ACCOUNT_SERVICE_V1_VERSION, "AnomalyNteAccountServiceV1", false);
    AppendService(output, ANOMALY_NTE_SKILLS_SERVICE_V1_ID,
        ANOMALY_NTE_SKILLS_SERVICE_V1_VERSION, "AnomalyNteSkillsServiceV1", false);
    AppendService(output, ANOMALY_NTE_SKILL_INVOCATION_SERVICE_V1_ID,
        ANOMALY_NTE_SKILL_INVOCATION_SERVICE_V1_VERSION,
        "AnomalyNteSkillInvocationServiceV1", false);
    AppendService(output, ANOMALY_NTE_METRICS_SERVICE_V1_ID,
        ANOMALY_NTE_METRICS_SERVICE_V1_VERSION, "AnomalyNteMetricsServiceV1", false);
    AppendService(output, ANOMALY_NTE_ESC_MENU_BUTTON_SERVICE_V1_ID,
        ANOMALY_NTE_ESC_MENU_BUTTON_SERVICE_V1_VERSION,
        "AnomalyNteEscMenuButtonServiceV1", true);
    output.append("  ]\n");
    output.append("}\n");
    return output;
}

bool WriteFile(const char* path, const std::string_view contents) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream) return false;
    stream.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    return stream.good();
}

bool ReadFile(const char* path, std::string& contents) {
    // Git checkouts can use CRLF; compare the JSON text with the LF snapshot.
    std::ifstream stream(path);
    if (!stream) return false;
    contents.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    return stream.good() || stream.eof();
}

void PrintUsage(const char* executable) {
    std::cerr << "Usage: " << executable << " [--write PATH | --check PATH]\n";
}

}  // namespace

int main(const int argc, char* argv[]) {
    const std::string snapshot = BuildSnapshot();
    if (argc == 1) {
        if (_setmode(_fileno(stdout), _O_BINARY) == -1) {
            std::cerr << "Failed to set stdout to binary mode\n";
            return 1;
        }
        std::cout.write(snapshot.data(), static_cast<std::streamsize>(snapshot.size()));
        return std::cout.good() ? 0 : 1;
    }
    if (argc != 3) {
        PrintUsage(argv[0]);
        return 2;
    }

    const std::string_view option(argv[1]);
    if (option == "--write") {
        if (!WriteFile(argv[2], snapshot)) {
            std::cerr << "Failed to write ABI snapshot: " << argv[2] << '\n';
            return 1;
        }
        return 0;
    }
    if (option == "--check") {
        std::string expected;
        if (!ReadFile(argv[2], expected)) {
            std::cerr << "Failed to read ABI snapshot: " << argv[2] << '\n';
            return 1;
        }
        if (expected != snapshot) {
            std::size_t offset = 0u;
            while (offset < expected.size() && offset < snapshot.size() &&
                   expected[offset] == snapshot[offset]) {
                ++offset;
            }
            std::cerr << "ABI snapshot mismatch at byte " << offset << ": " << argv[2] << '\n';
            return 1;
        }
        return 0;
    }

    PrintUsage(argv[0]);
    return 2;
}
