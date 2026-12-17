# 本机网页服务

> **简体中文** · [English](../en/api-reference/web.md)

对应头文件：`anomaly/sdk/services/web.h`。通用约定见 [API 参考总览](README.md)。

## 概述

`anomaly.web` v1 提供由 Runtime 统一拥有的本机回环（`127.0.0.1`）HTTP 端点与静态资源托管，不依赖游戏、UE/NTE 或 Profile。插件通过注册静态资源目录与 API 回调，即可在浏览器中提供交互界面，无需自行管理套接字或 HTTP 监听器。

## Capability 与服务依赖

- **ID**：`ANOMALY_WEB_SERVICE_V1_ID` = `"anomaly.web"`
- **版本**：`ANOMALY_WEB_SERVICE_V1_VERSION` = 1
- **capability**：`web`

服务图中的 `anomaly.internal.web-server` 是可选的监听器初始化任务；其 Ready 状态仅表示初始化任务已结束，不表示网页端点可用。公开服务 `anomaly.web` 只在版本化 provider 成功发布后才可查询。监听或发布失败会记录具体原因，但不会阻止其他无关 Runtime 服务启动。

## 生命周期、路由与安全模型

1. **注册应用**：插件在 Lifecycle 或 Worker 查询服务并调用 `register_application`，传入当前插件包内的相对资源目录（例如 `assets/web`）、回调和用户指针。每个插件 generation 最多注册一个应用。
2. **资源预载**：宿主在 Runtime Worker 预载静态资源，要求目录中存在 `index.html`，最多 64 个文件、总计不超过 8 MiB，并拒绝越界路径遍历与 reparse 点。静态文件只从预载快照提供；预载尚未完成时请求可能短暂返回 `503`。
3. **获取 URL 与会话令牌**：`application_url` 遵循两段式 NUL 结尾缓冲协议，返回格式为 `http://127.0.0.1:<port>/plugins/<plugin-id>/#token=<session-token>`。端口由操作系统分配；令牌仅属于本次注册，**不得写入配置或日志**。
4. **鉴权与同源校验**：静态资源对本机客户端无需令牌；网页从 URL fragment 读取令牌并在所有 `/api/` 请求中附带 `X-Anomaly-Token` 请求头。宿主同时校验 `Host` 以及存在时的 `Origin`，API 响应不开放 CORS。
5. **请求分发**：宿主通过 Runtime Worker Dispatcher 分发经鉴权的 `GET` / `POST` 请求，执行期间持有 PluginScope generation lease。应用内路径包含前导斜杠（如 `/api/state`）。回调不得直接访问 Game / Render 对象：游戏操作应入队等待 Game update 执行，`GET` 应读取已发布快照。
6. **注销与排空**：`unregister_application` 仅可在 Lifecycle / Worker 调用，用于关闭入口并排空已进入的回调。在该应用自己的 HTTP 回调内调用注销会返回 `CONFLICT`，此时应向 Lifecycle 投递停止意图。宿主在停用或热重载时会通过 Scope ledger 自动撤销遗漏注册，确保旧 generation 不再接收请求。

## C ABI 用法示例

```c
#include "anomaly/sdk/services/web.h"
#include <string.h>

static AnomalyStatusV1 ANOMALY_CALL on_api_request(
    void* user, const AnomalyWebRequestV1* request, AnomalyWebResponseV1* response) {
    (void)user;
    static const char kOkJson[] = "{\"ok\":true}";
    if (request->path.size == 10 && memcmp(request->path.data, "/api/state", 10) == 0) {
        const size_t len = sizeof(kOkJson) - 1;
        if (len <= response->body.size) {
            memcpy(response->body.data, kOkJson, len);
            response->body_size = len;
            response->http_status = 200;
            response->content_type = ANOMALY_WEB_CONTENT_TYPE_V1_JSON;
            return (AnomalyStatusV1){ANOMALY_STATUS_V1_OK, 0, {NULL, 0}};
        }
    }
    response->http_status = 404;
    response->content_type = ANOMALY_WEB_CONTENT_TYPE_V1_TEXT;
    response->body_size = 0;
    return (AnomalyStatusV1){ANOMALY_STATUS_V1_OK, 0, {NULL, 0}};
}

// 在 on_load / Worker 中注册并查询 URL：
// AnomalyGenerationHandleV1 app = {0, 0};
// AnomalyStringViewV1 assets = {"assets/web", 10};
// web->register_application(web->user, assets, on_api_request, ctx, &app);
// size_t url_size = 0;
// web->application_url(web->user, app, NULL, &url_size);
// ... 分配 url_size 字节后再次调用 application_url ...
// 停止时在 Lifecycle/Worker 注销：
// web->unregister_application(web->user, app);
```

## 限制与注意事项

- **请求与响应上限**：单个请求体上限为 `ANOMALY_WEB_MAX_REQUEST_BYTES_V1`（64 KiB）；宿主为每次回调提供容量为 `ANOMALY_WEB_MAX_RESPONSE_BYTES_V1`（1 MiB）的可写响应缓冲。
- **缓冲所有权**：每次请求只调用回调一次。插件填写 `body_size`、`http_status`（`200..599`）与 `content_type`（`ANOMALY_WEB_CONTENT_TYPE_V1_JSON` / `ANOMALY_WEB_CONTENT_TYPE_V1_TEXT`），不得替换 `response->body.data` 指针，也不得在回调返回后保留请求或响应引用。
- **业务语义与超时**：HTTP `200` 仅表示传输层成功，业务或游戏操作结果应由插件协议自行定义。请求等待超时返回 `504`；已开始的回调可能已产生副作用，调用方不能据此自动重发状态变更命令。
