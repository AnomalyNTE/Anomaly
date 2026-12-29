/* AUTO-GENERATED from ABCFramework/sdk/templates/services/mcp.h.in - DO NOT EDIT DIRECTLY */
#pragma once
#include "anomaly/sdk/base.h"

#define ANOMALY_MCP_SERVICE_V1_ID "anomaly.mcp"
#define ANOMALY_MCP_SERVICE_V1_VERSION 1u

#ifdef __cplusplus
extern "C" {
#endif

typedef enum AnomalyMcpDomainV1 {
    ANOMALY_MCP_DOMAIN_V1_LIFECYCLE = 1,
    ANOMALY_MCP_DOMAIN_V1_WORKER = 2,
    ANOMALY_MCP_DOMAIN_V1_GAME = 3
} AnomalyMcpDomainV1;

typedef enum AnomalyMcpToolFlagsV1 {
    ANOMALY_MCP_TOOL_V1_NONE = 0,
    ANOMALY_MCP_TOOL_V1_READ_ONLY = 1u << 0u,
    ANOMALY_MCP_TOOL_V1_DESTRUCTIVE = 1u << 1u
} AnomalyMcpToolFlagsV1;

typedef struct AnomalyMcpToolSpecV1 {
    uint32_t struct_size;
    uint32_t domain;
    uint32_t flags;
    uint32_t reserved;
    // Local tool name; the host prefixes it with the owning plugin ID.
    AnomalyStringViewV1 name;
    AnomalyStringViewV1 title;
    AnomalyStringViewV1 description;
    // UTF-8 JSON Schema object, copied before register_tool returns.
    AnomalyStringViewV1 input_schema;
} AnomalyMcpToolSpecV1;

// arguments is borrowed for the callback duration. Copy it for asynchronous work.
// Complete exactly once with a standard MCP CallToolResult JSON object.
typedef void (ANOMALY_CALL *AnomalyMcpToolCallbackV1)(
    void* user, AnomalyGenerationHandleV1 request, AnomalyStringViewV1 arguments);

typedef struct AnomalyMcpServiceV1 {
    uint32_t struct_size;
    uint32_t service_version;
    void* user;
    AnomalyStatusV1 (ANOMALY_CALL *register_tool)(
        void* user, const AnomalyMcpToolSpecV1* spec, AnomalyMcpToolCallbackV1 callback,
        void* callback_user, AnomalyGenerationHandleV1* handle);
    AnomalyStatusV1 (ANOMALY_CALL *release_tool)(
        void* user, AnomalyGenerationHandleV1 handle);
    // Result supports text and inline image content, e.g.
    // {"content":[{"type":"image","mimeType":"image/png","data":"<base64>"}]}.
    // The host copies result_json without parsing or I/O on the caller's domain.
    AnomalyStatusV1 (ANOMALY_CALL *complete)(
        void* user, AnomalyGenerationHandleV1 request, AnomalyStringViewV1 result_json);
    // Deferred Game work must check this immediately before applying a change.
    // Expired, cancelled, completed or stopped requests report active = 0.
    AnomalyStatusV1 (ANOMALY_CALL *request_active)(
        void* user, AnomalyGenerationHandleV1 request, int32_t* active);
} AnomalyMcpServiceV1;

#ifdef __cplusplus
}
#endif
