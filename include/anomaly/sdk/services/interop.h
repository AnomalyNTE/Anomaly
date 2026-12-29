/* AUTO-GENERATED from ABCFramework/sdk/templates/services/interop.h.in - DO NOT EDIT DIRECTLY */
#pragma once

#include "anomaly/sdk/base.h"

#define ANOMALY_SIGNATURE_SERVICE_V1_ID "anomaly.interop.signature"
#define ANOMALY_SIGNATURE_SERVICE_V1_VERSION 1u
#define ANOMALY_SIGNATURE_SERVICE_V2_ID ANOMALY_SIGNATURE_SERVICE_V1_ID
#define ANOMALY_SIGNATURE_SERVICE_V2_VERSION 2u
#define ANOMALY_SIGNATURE_SERVICE_V3_ID ANOMALY_SIGNATURE_SERVICE_V1_ID
#define ANOMALY_SIGNATURE_SERVICE_V3_VERSION 3u
#define ANOMALY_SIGNATURE_BATCH_MAX_PATTERNS_V3 128u
#define ANOMALY_SIGNATURE_LAYOUT_MAX_FIELDS_V2 32u
#define ANOMALY_SIGNATURE_LAYOUT_MAX_WITNESSES_V2 32u
#define ANOMALY_HOOK_SERVICE_V1_ID "anomaly.interop.hook"
#define ANOMALY_HOOK_SERVICE_V1_VERSION 1u
#define ANOMALY_PATCH_SERVICE_V1_ID "anomaly.interop.patch"
#define ANOMALY_PATCH_SERVICE_V1_VERSION 1u

#ifdef __cplusplus
extern "C" {
#endif

typedef enum AnomalyHookKindV1 {
    ANOMALY_HOOK_V1_FUNCTION = 1,
    ANOMALY_HOOK_V1_IAT = 2,
    ANOMALY_HOOK_V1_EXPORT = 3,
    ANOMALY_HOOK_V1_VTABLE = 4
} AnomalyHookKindV1;

typedef struct AnomalyHookRequestV1 {
    uint32_t struct_size;
    uint32_t kind;
    uintptr_t target;
    void* detour;
    AnomalyStringViewV1 label;
} AnomalyHookRequestV1;

typedef struct AnomalySignatureServiceV1 {
    uint32_t struct_size;
    uint32_t service_version;
    void* user;
    AnomalyStatusV1 (ANOMALY_CALL *resolve)(
        void* user,
        AnomalyStringViewV1 module_name,
        AnomalyStringViewV1 section_name,
        AnomalyStringViewV1 pattern,
        uintptr_t* address);
} AnomalySignatureServiceV1;

typedef enum AnomalySignatureMemberAccessV2 {
    ANOMALY_SIGNATURE_MEMBER_READ_V2 = 1,
    ANOMALY_SIGNATURE_MEMBER_WRITE_V2 = 2,
    ANOMALY_SIGNATURE_MEMBER_ADDRESS_V2 = 4
} AnomalySignatureMemberAccessV2;

/* Seeds identify fields in the original instructions; they are never fallback values. */
typedef struct AnomalySignatureFieldV2 {
    uint32_t struct_size;
    AnomalyStringViewV1 id;
    uint32_t seed_offset;
    uint32_t alignment;
} AnomalySignatureFieldV2;

typedef struct AnomalySignatureMemberV2 {
    uint32_t struct_size;
    uint32_t field_index;
    int32_t addend; /* instruction member offset = field offset + addend */
    uint32_t width; /* bytes read/written; address-only uses do not access the field */
    uint32_t access; /* AnomalySignatureMemberAccessV2 flags */
} AnomalySignatureMemberV2;

/* Witnesses begin at function entry with the object in RCX (Windows x64). */
typedef struct AnomalySignatureWitnessV2 {
    uint32_t struct_size;
    AnomalyStringViewV1 id;
    AnomalyStringViewV1 pattern;
    const AnomalySignatureMemberV2* members;
    uint32_t member_count;
} AnomalySignatureWitnessV2;

typedef struct AnomalySignatureLayoutRequestV2 {
    uint32_t struct_size;
    AnomalyStringViewV1 module_name;
    AnomalyStringViewV1 section_name;
    const AnomalySignatureFieldV2* fields;
    uint32_t field_count;
    const AnomalySignatureWitnessV2* witnesses;
    uint32_t witness_count;
} AnomalySignatureLayoutRequestV2;

typedef struct AnomalySignatureServiceV2 {
    uint32_t struct_size;
    uint32_t service_version;
    void* user;
    AnomalyStatusV1 (ANOMALY_CALL *resolve)(
        void* user, AnomalyStringViewV1 module_name, AnomalyStringViewV1 section_name,
        AnomalyStringViewV1 pattern, uintptr_t* address);
    /* Lifecycle/Worker only. Caller owns the arrays, in declaration order.
       Counts must equal request counts. For a live plugin context, once the request prefix and output
       counts/pointers are valid, failure clears both arrays. Success publishes
       a complete, validated layout: one offset for every declared field and one address per declared
       witness, where a witness the module no longer contains is published as zero and contributes no
       field evidence. An ambiguous witness fails the call with ANOMALY_STATUS_V1_CONFLICT.
       No handle or host object escapes. */
    AnomalyStatusV1 (ANOMALY_CALL *resolve_layout)(
        void* user, const AnomalySignatureLayoutRequestV2* request,
        uintptr_t* addresses, uint32_t address_count,
        uint32_t* offsets, uint32_t offset_count);
} AnomalySignatureServiceV2;

typedef struct AnomalySignatureServiceV3 {
    uint32_t struct_size;
    uint32_t service_version;
    void* user;
    AnomalyStatusV1 (ANOMALY_CALL *resolve)(
        void* user, AnomalyStringViewV1 module_name, AnomalyStringViewV1 section_name,
        AnomalyStringViewV1 pattern, uintptr_t* address);
    AnomalyStatusV1 (ANOMALY_CALL *resolve_layout)(
        void* user, const AnomalySignatureLayoutRequestV2* request,
        uintptr_t* addresses, uint32_t address_count,
        uint32_t* offsets, uint32_t offset_count);
    /* Lifecycle/Worker only. Each result is independently OK, NOT_FOUND, or
       CONFLICT; addresses are zero unless the corresponding result is OK. */
    AnomalyStatusV1 (ANOMALY_CALL *resolve_batch)(
        void* user, AnomalyStringViewV1 module_name, AnomalyStringViewV1 section_name,
        const AnomalyStringViewV1* patterns, uint32_t count,
        uint32_t* status_codes, uintptr_t* addresses);
} AnomalySignatureServiceV3;

typedef struct AnomalyHookServiceV1 {
    uint32_t struct_size;
    uint32_t service_version;
    void* user;
    AnomalyStatusV1 (ANOMALY_CALL *create)(
        void* user,
        const AnomalyHookRequestV1* request,
        uintptr_t* original,
        AnomalyGenerationHandleV1* handle);
    AnomalyStatusV1 (ANOMALY_CALL *release)(
        void* user, AnomalyGenerationHandleV1 handle);
    AnomalyStatusV1 (ANOMALY_CALL *begin_callback)(
        void* user,
        AnomalyGenerationHandleV1 hook,
        AnomalyGenerationHandleV1* callback_lease);
    AnomalyStatusV1 (ANOMALY_CALL *end_callback)(
        void* user, AnomalyGenerationHandleV1 callback_lease);
} AnomalyHookServiceV1;

typedef struct AnomalyPatchServiceV1 {
    uint32_t struct_size;
    uint32_t service_version;
    void* user;
    AnomalyStatusV1 (ANOMALY_CALL *apply)(
        void* user,
        uintptr_t address,
        AnomalyByteSpanV1 replacement,
        AnomalyStringViewV1 label,
        AnomalyGenerationHandleV1* handle);
    AnomalyStatusV1 (ANOMALY_CALL *release)(
        void* user, AnomalyGenerationHandleV1 handle);
} AnomalyPatchServiceV1;

#ifdef __cplusplus
}
#endif

#ifdef __cplusplus
extern "C" {
#endif
#define ANOMALY_HOOK_SERVICE_V2_ID      ANOMALY_HOOK_SERVICE_V1_ID
#define ANOMALY_HOOK_SERVICE_V2_VERSION 2u

typedef enum AnomalyHookKindV2 {
    ANOMALY_HOOK_V2_FUNCTION      = 1, /* Inline code hook at target (FollowJmp unless NO_FOLLOW_JMP) */
    ANOMALY_HOOK_V2_IAT           = 2, /* PE IAT slot hook: target_module + import_module + symbol_name/ordinal */
    ANOMALY_HOOK_V2_EXPORT        = 3, /* DLL export: module_name + symbol_name -> GetProcAddress -> FollowJmp */
    ANOMALY_HOOK_V2_VTABLE_SLOT   = 4, /* Direct 8-byte function pointer variable / vtable entry slot at target */
    ANOMALY_HOOK_V2_OBJECT_VTABLE = 5, /* Per-object shadow VTable: target=object*, vtable_index, vtable_method_count */
    ANOMALY_HOOK_V2_SIGNATURE     = 6  /* Resolve pattern in module_name/section_name -> FollowJmp (Lifecycle/Worker only, requires interop-signature) */
} AnomalyHookKindV2;

typedef enum AnomalyHookFlagsV2 {
    ANOMALY_HOOK_FLAG_V2_NONE          = 0u,
    ANOMALY_HOOK_FLAG_V2_START_ENABLED = 1u << 0, /* Default is DISABLED (Dalamud-style, eliminates startup race) */
    ANOMALY_HOOK_FLAG_V2_NO_FOLLOW_JMP = 1u << 1  /* Do not resolve JMP/thunk chains for FUNCTION/EXPORT/SIGNATURE */
} AnomalyHookFlagsV2;

/* Higher priority runs OUTERMOST (intercepts call earlier, observes return value later).
 * Equal priority breaks ties in FIFO registration order. */
typedef enum AnomalyHookPriorityV2 {
    ANOMALY_HOOK_PRIORITY_V2_LOWEST  = -1000,
    ANOMALY_HOOK_PRIORITY_V2_LOW     = -100,
    ANOMALY_HOOK_PRIORITY_V2_NORMAL  = 0,
    ANOMALY_HOOK_PRIORITY_V2_HIGH    = 100,
    ANOMALY_HOOK_PRIORITY_V2_HIGHEST = 1000
} AnomalyHookPriorityV2;

typedef struct AnomalyHookSpecV2 {
    uint32_t struct_size;
    uint32_t kind;                 /* AnomalyHookKindV2 */
    uint32_t flags;                /* AnomalyHookFlagsV2 bitmask */
    int32_t  priority;             /* Clamped to [-1000, 1000] for plugins; host reserves outside range */
    uintptr_t target;              /* FUNCTION: code addr; VTABLE_SLOT: void** slot addr; OBJECT_VTABLE: object* */
    void* detour;                  /* Required plugin detour function pointer */
    AnomalyStringViewV1 label;     /* Required safe token identifying this hook */
    AnomalyStringViewV1 module_name;   /* EXPORT/SIGNATURE: target DLL; IAT: host module (empty = main exe) */
    AnomalyStringViewV1 secondary_name;/* IAT: imported DLL name; SIGNATURE: PE section name (e.g. ".text") */
    AnomalyStringViewV1 symbol_or_pattern; /* EXPORT/IAT: symbol name; SIGNATURE: IDA byte pattern */
    uint32_t ordinal_or_index;     /* IAT: hint/ordinal (0 if by name); OBJECT_VTABLE: vtable method index */
    uint32_t vtable_method_count;  /* OBJECT_VTABLE: total virtual methods in vtable (required > ordinal_or_index) */
} AnomalyHookSpecV2;

typedef struct AnomalyHookInfoV2 {
    uint32_t struct_size;
    uint32_t kind;                 /* Resolved AnomalyHookKindV2 */
    uint32_t flags;                /* Output flags (e.g. bit 0 = currently enabled) */
    uint32_t chain_index;          /* 0-based position in target chain at creation time */
    uintptr_t resolved_target;     /* Canonical target address after FollowJmp / symbol / IAT / signature resolution */
    uintptr_t original;            /* Immutable host next_stub callable pointer: invokes next hook in chain or raw original */
    AnomalyGenerationHandleV1 handle;
} AnomalyHookInfoV2;

typedef struct AnomalyHookStateV2 {
    uint32_t struct_size;
    uint32_t enabled;              /* 0 = disabled, 1 = enabled */
    uint32_t chain_index;          /* Current 0-based position among active hooks (UINT32_MAX if disabled) */
    uint32_t chain_length;         /* Total logical hooks currently attached to this target */
    int32_t  priority;
    uint32_t reserved;
    uint64_t in_flight;            /* Approximate live in-flight callback count */
    uintptr_t resolved_target;
} AnomalyHookStateV2;

typedef struct AnomalyHookServiceV2 {
    /* V1 binary-compatible prefix */
    uint32_t struct_size;
    uint32_t service_version;      /* ANOMALY_HOOK_SERVICE_V2_VERSION (2u) */
    void* user;
    AnomalyStatusV1 (ANOMALY_CALL *create)(
        void* user,
        const AnomalyHookRequestV1* request,
        uintptr_t* original,
        AnomalyGenerationHandleV1* handle);
    AnomalyStatusV1 (ANOMALY_CALL *release)(
        void* user, AnomalyGenerationHandleV1 handle);
    AnomalyStatusV1 (ANOMALY_CALL *begin_callback)(
        void* user,
        AnomalyGenerationHandleV1 hook,
        AnomalyGenerationHandleV1* callback_lease);
    AnomalyStatusV1 (ANOMALY_CALL *end_callback)(
        void* user, AnomalyGenerationHandleV1 callback_lease);

    /* V2 additions */
    AnomalyStatusV1 (ANOMALY_CALL *create_v2)(
        void* user,
        const AnomalyHookSpecV2* spec,
        AnomalyHookInfoV2* info);
    AnomalyStatusV1 (ANOMALY_CALL *enable)(
        void* user, AnomalyGenerationHandleV1 handle);
    AnomalyStatusV1 (ANOMALY_CALL *disable)(
        void* user, AnomalyGenerationHandleV1 handle);
    AnomalyStatusV1 (ANOMALY_CALL *state)(
        void* user, AnomalyGenerationHandleV1 handle, AnomalyHookStateV2* out_state);
    /* Read memory with pristine pre-hook bytes overlaid by the host. */
    AnomalyStatusV1 (ANOMALY_CALL *read_original_bytes)(
        void* user, uintptr_t address, AnomalyMutableByteSpanV1 destination);
} AnomalyHookServiceV2;

#ifdef __cplusplus
}
#endif
