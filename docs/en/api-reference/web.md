# Loopback web applications

> [简体中文](../../api-reference/web.md) · **English**

Header: `anomaly/sdk/services/web.h`. For shared conventions, see [API reference overview](README.md).

## Overview

`anomaly.web` v1 provides a Runtime-owned loopback (`127.0.0.1`) HTTP listener and static asset hosting with no game, UE/NTE, or Profile dependency. Plugins can serve a browser-based interface by registering a package-relative asset directory and an API callback, without managing sockets or HTTP servers directly.

## Capability and dependencies

- **ID**: `ANOMALY_WEB_SERVICE_V1_ID` = `"anomaly.web"`
- **Version**: `ANOMALY_WEB_SERVICE_V1_VERSION` = 1
- **Capability**: `web`

The service graph's `anomaly.internal.web-server` node represents optional listener initialization. Its Ready state means initialization has completed, not that HTTP endpoints are available. Public `anomaly.web` can only be queried after the versioned provider is published. Listener or publication failure is logged with its reason and does not stop unrelated Runtime services.

## Lifecycle, routing, and security

1. **Register an application**: Call `register_application` from Lifecycle/Worker with a package-relative asset directory (such as `assets/web`), a callback, and its user pointer. Each plugin generation may register at most one application.
2. **Asset preload**: Runtime Worker preloads up to 64 files and 8 MiB in total, requires `index.html`, and rejects path traversal and reparse points. Static files are served only from the preloaded snapshot; requests may briefly return `503` while preload is pending.
3. **Application URL and session token**: `application_url` uses the two-call NUL-terminated string protocol and returns `http://127.0.0.1:<port>/plugins/<plugin-id>/#token=<session-token>`. The OS assigns the port. The token belongs only to this registration; **never persist or log it**.
4. **Authentication and origin checks**: Static assets are accessible to local clients without a token. The page reads the token from the URL fragment and sends `X-Anomaly-Token` on every `/api/` request. Runtime also verifies `Host` and any supplied `Origin`; API responses do not enable CORS.
5. **Request dispatch**: Runtime dispatches each authenticated `GET`/`POST` API request to Worker while holding the plugin's PluginScope generation lease. Paths include a leading slash (such as `/api/state`). Callbacks must never touch Game/Render objects directly: enqueue game work for Game update and serve `GET` requests from already published snapshots.
6. **Unregister and drain**: `unregister_application` is Lifecycle/Worker only. It removes admission and drains callbacks already in flight. Calling it from that application's own HTTP callback returns `CONFLICT`; post a lifecycle intent instead. Scope ledger revocation automatically removes forgotten registrations before generation unload so old generations stop receiving requests.

## C ABI usage example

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

// Register and query URL on on_load / Worker:
// AnomalyGenerationHandleV1 app = {0, 0};
// AnomalyStringViewV1 assets = {"assets/web", 10};
// web->register_application(web->user, assets, on_api_request, ctx, &app);
// size_t url_size = 0;
// web->application_url(web->user, app, NULL, &url_size);
// ... allocate url_size bytes and call application_url again ...
// Unregister on Lifecycle/Worker during stop:
// web->unregister_application(web->user, app);
```

## Limitations and notes

- **Payload limits**: Request bodies are limited to `ANOMALY_WEB_MAX_REQUEST_BYTES_V1` (64 KiB). Runtime supplies a host-owned writable response buffer of `ANOMALY_WEB_MAX_RESPONSE_BYTES_V1` (1 MiB).
- **Buffer ownership**: Each request invokes the callback exactly once. Set `body_size`, `http_status` (`200..599`), and `content_type` (`ANOMALY_WEB_CONTENT_TYPE_V1_JSON` / `ANOMALY_WEB_CONTENT_TYPE_V1_TEXT`) without replacing `response->body.data`. Request and response storage is borrowed only for the callback duration.
- **Business semantics and timeouts**: HTTP `200` does not establish game-level success; define RPC/application outcomes in the plugin's own protocol. A `504` timeout does not prove that an admitted callback had no effect; callers must not automatically retry state-changing commands.
