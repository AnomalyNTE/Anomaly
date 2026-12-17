# WebSocket broadcast service

> [简体中文](../../api-reference/websocket.md) · **English**

`anomaly.websocket` is a general Runtime service. It is independent of UE, NTE, Profiles, and rendering. Runtime owns the listener, connection lifecycle, and socket I/O; a plugin may only enqueue UTF-8 text frames for broadcast. For shared conventions, see [API reference overview](README.md).

- **ID**: `ANOMALY_WEBSOCKET_SERVICE_V1_ID` = `"anomaly.websocket"`
- **Version**: `ANOMALY_WEBSOCKET_SERVICE_V1_VERSION` = 1
- **Capability**: `websocket` (the service may be marked `optional: true` in the manifest when a plugin can operate without a local consumer)

## Endpoint and transport

- **Listener**: `127.0.0.1:14514` by default; if occupied or reserved, startup tries successive ports through `14530` in order. `server_info` reports the actual bound port, and the port can be changed while running.
- **Transport**: RFC 6455 WebSocket text frames (UTF-8).
- **Scope**: process-local / loopback clients only.
- **Queue**: bounded; `publish_text` returns `CONFLICT` when a frame cannot be admitted.

The service does not assign meaning to JSON payloads and does not dispatch inbound application messages. Protocol producers and consumers define their own message schemas above this transport boundary.

## C ABI

```c
#define ANOMALY_WEBSOCKET_SERVICE_V1_ID "anomaly.websocket"
#define ANOMALY_WEBSOCKET_SERVICE_V1_VERSION 1u

typedef struct AnomalyWebSocketServerInfoV1 {
    uint32_t struct_size;
    uint16_t port;
    uint16_t reserved;
    uint32_t connected_clients;
    uint64_t published_messages;
    uint64_t dropped_messages;
} AnomalyWebSocketServerInfoV1;

typedef struct AnomalyWebSocketServiceV1 {
    uint32_t struct_size;
    uint32_t service_version;
    void* user;
    AnomalyStatusV1 (ANOMALY_CALL *publish_text)(
        void* user, AnomalyStringViewV1 message);
    AnomalyStatusV1 (ANOMALY_CALL *server_info)(
        void* user, AnomalyWebSocketServerInfoV1* info);
    AnomalyStatusV1 (ANOMALY_CALL *set_port)(void* user, uint16_t port);
} AnomalyWebSocketServiceV1;
```

| Function | Description |
| --- | --- |
| `publish_text(message)` | Copies the frame into the Runtime bounded queue and returns before any network I/O; returns `UNAVAILABLE` after Runtime shutdown and `CONFLICT` when the queue is full |
| `server_info(info)` | Reports current listener state; requires a caller-initialized `info->struct_size`, and reports `port = 0` while the listener is unavailable |
| `set_port(port)` | Optional tail field; accepts ports `1..65535` and returns after queueing the change for the Runtime-owned worker |

## Port switching and compatibility

`set_port` is an optional tail field on the V1 service table. A caller must confirm that `struct_size` covers the field before dereferencing it.

- Socket binding runs asynchronously on the Runtime-owned worker; poll `server_info` to observe the active port.
- The worker binds the replacement listener before closing the current listener, so a failed bind leaves the current listener and its port unchanged.
- When multiple changes are queued before the worker processes them, the latest request replaces earlier pending requests.
