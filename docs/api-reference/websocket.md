# WebSocket 广播服务

> **简体中文** · [English](../en/api-reference/websocket.md)

`anomaly.websocket` 是通用 Runtime 服务，不依赖 UE、NTE、Profile 或渲染器。Runtime 拥有监听器、连接生命周期与套接字 I/O；插件只能将 UTF-8 文本帧入队以向本机客户端广播。通用约定见 [API 参考总览](README.md)。

- **ID**：`ANOMALY_WEBSOCKET_SERVICE_V1_ID` = `"anomaly.websocket"`
- **版本**：`ANOMALY_WEBSOCKET_SERVICE_V1_VERSION` = 1
- **capability**：`websocket`（若插件可在没有本机消费端的情况下运行，可在 manifest 中将该服务标记为 `optional: true`）

## 端点与传输

- **监听地址**：默认 `127.0.0.1:14514`；若端口被占用或保留，启动时会依次尝试直至 `14530`。实际绑定端口通过 `server_info` 查询，并支持在运行期间修改端口。
- **传输协议**：RFC 6455 WebSocket 文本帧（UTF-8）。
- **访问范围**：仅限本机回环客户端。
- **队列策略**：有界队列；当队列已满无法接纳新帧时，`publish_text` 返回 `CONFLICT`。

本服务不对 JSON 载荷赋予业务语义，也不分发入站应用消息。消息协议与数据结构由生产端和消费端在传输边界之上自行约定。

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

| 函数 | 说明 |
| --- | --- |
| `publish_text(message)` | 将文本帧复制到 Runtime 有界队列后立即返回，不等待网络 I/O；Runtime 关闭后返回 `UNAVAILABLE`，队列已满返回 `CONFLICT` |
| `server_info(info)` | 读取当前服务器状态；调用方须先初始化 `info->struct_size`。监听器不可用时 `port` 返回 `0` |
| `set_port(port)` | 可选尾字段；接受 `1..65535`，将端口变更请求入队后立即返回，由 Runtime Worker 执行实际绑定 |

## 端口切换与版本兼容

`set_port` 是 V1 服务表尾部的可选字段，调用前必须确认 `struct_size` 覆盖该字段再解引用。

- 端口绑定在 Runtime 拥有的 Worker 上异步执行，调用方应轮询 `server_info` 以观察当前生效的端口。
- Worker 会先绑定新端口的监听器，再关闭旧监听器；若新端口绑定失败，原监听器及其端口保持不变。
- 若在 Worker 处理前连续入队了多次端口变更，最新一次请求会覆盖先前尚未执行的请求。
