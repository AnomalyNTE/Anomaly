# 插件开发

> **简体中文** · [English](../en/developer-guide/plugin-development.md)

本页带你用 Anomaly SDK 从零开发一个插件。完整接口签名见 [API 参考](../api-reference/README.md)，本页聚焦开发流程与关键边界。仓库 [`examples/`](../../examples/README.md) 提供了五个可直接构建的示例。

如果要新建独立插件仓库，推荐从 [Anomaly 插件模板](https://github.com/AnomalyNTE/Anomaly-Plugin-Template) 起步：在 GitHub 点击 **Use this template**，按说明替换插件 ID、名称、作者与 capability。模板已内置 CMake 工程、Manifest、本地化目录与可运行的 UI Gallery 示例。

## 核心概念

每个插件都是一个**目录包**：

```text
Anomaly\plugins\MyPlugin\
  manifest.json     声明 ID、版本、API 范围、依赖、所需服务与 capability
  plugin.dll        导出 AnomalyPluginEntryV1
  assets\           （可选）资源
  locales\          （可选）本地化目录
  profile\          （可选）签名、布局与兼容配置
  dependency.dll    （可选）native 依赖
```

- 加载时，整个包会被复制到**不可变影子代际**，资源、native 依赖与 DLL 共享同一快照。
- 放在 `plugins\` 根目录下的裸 DLL，以及缺少 `manifest.json` 的目录**不会被加载**。
- 插件通过导出 `AnomalyPluginEntryV1` 并填写 `AnomalyPluginDescriptorV1` 接入宿主；ABI v1 入口只负责**生命周期**和 **`query_service`**。

## 1. 安装 SDK

独立插件仓库只需已安装的 SDK，不需要 Runtime 源码或 import library：

```powershell
cmake --install C:\path\to\anomaly-build --prefix C:\AnomalySDK --component SDK
```

## 2. 最小插件工程与兼容 Profile

```cmake
cmake_minimum_required(VERSION 3.22)
project(MyPlugin LANGUAGES CXX)
find_package(AnomalySDK CONFIG REQUIRED)
anomaly_add_plugin(my_plugin
  SOURCES plugin.cpp
  MANIFEST manifest.json
  PACKAGE_NAME MyPlugin)
```

`anomaly_add_plugin` 固定输出 `plugin.dll`，自动把 `manifest.json` 和同级 `locales/`、`assets/`、`profile/` 目录复制到包中，并生成安装规则（默认装到 `<prefix>/Anomaly/plugins/<PACKAGE_NAME>`，归属 `GameRuntime` 组件）。两个可选关键字可调整安装行为：
- `NO_RELEASE`：只构建，不生成安装规则；
- `TEST_PLUGIN`：归属独立的 `TestPlugins` 组件，仅在 `ANOMALY_BUILD_TEST_PLUGINS=ON` 时构建与安装。

其他自定义目录（如 `data\`）需在 CMake 中显式复制。源码入口为 `<anomaly/sdk/anomaly_sdk.h>`（C）或 `<anomaly/sdk/cpp.hpp>`（C++，提供 `Host`、`ServiceRef`、`UiWindow` 等轻量封装）。

### 兼容 Profile（`profile/`）

`profile/` 是所有插件共用的兼容配置目录，由 CMake 自动打包。相关功能优先合并到同一个 JSON 文件中，通过 `symbols` 与 `candidates` 组织不同符号和版本候选，格式必须符合 [`plugin-profile.schema.json`](../../schemas/plugin-profile.schema.json)。

- **数据放 Profile，校验留代码**：签名、入口字节、相对调用位置、偏移种子与版本差异写在 profile 中，不能硬编码到 C++；代码保留调用约定、语义合同与布局校验。
- **通过宿主加载**：在 `manifest.json` 声明 `anomaly.profile`、`anomaly.json` v1 和 `json` capability。启动时在 Lifecycle/Worker 域调用 `anomaly::sdk::LoadProfile`，路径不带 `profile/` 前缀。宿主从当前 DLL generation 的包快照读取文件并统一校验路径与 schema，插件不得自行打开文件或解析 JSON。返回的 `Profile` 是插件自有快照（临时 JSON 句柄已释放），后续回调只读该快照。

```cpp
#include <anomaly/sdk/profile.hpp>

const auto loaded = anomaly::sdk::LoadProfile(host, "my-plugin.profile.json",
    {"my-game", "Game.exe", ".text", "my-plugin-v1"});
if (!loaded) { /* 记录 loaded.error()，停用依赖功能 */ return; }
const auto& profile = loaded.value();
// 校验所需 layout/values 与实现一致，再解析地址和安装 Hook。
const auto symbol = anomaly::sdk::ResolveProfileSymbol(signature, core, profile, "query");
if (!symbol) { /* 记录 symbol.error，停用依赖功能 */ return; }
```

公共 resolver 会校验唯一候选、可选 E8 相对调用与精确入口字节，多匹配或入口变化会被拒绝。`contract` 表示语义合同，不是 Build identity。

需要缓存解析结果时，直接使用同一公开头文件中的 `ProfileSnapshot`（纯 C++ 辅助类，底层仍只走纯 C ABI，无需引用 Anomaly 源码）：

```cpp
anomaly::sdk::ProfileSnapshot compatibility;  // 插件 Context 成员
if (!compatibility.Load(api, "my-plugin.profile.json",
        {"my-game", "Game.exe", ".text", "my-plugin-v1"},
        {"owned-entry"}, true, "layout-selector")) return;
const auto offset = compatibility.Value("actor.component", 65536, alignof(void*));
const auto address = compatibility.Address("query");
if (!address) return;  // 普通符号允许独立失败，由调用方决定降级策略。
```

关键参数与生命周期规则：
- `known_entries`：声明地址来自受控对象或虚表的符号，仅跳过全局扫描；实际使用前仍需调用 `MatchesEntry(core, name, address)` 校验入口字节。
- `batch_signatures=true`：优先走 V3 批量扫描，服务不可用或批量请求失败时回退 V1；单个签名冲突仍会拒绝。
- `layout_symbol`（可省略）：指定时必须已声明且唯一解析成功，其命中候选的 `values` 会覆盖公共 `layout`。SDK 不预设游戏名、模块名或布局符号名。
- **替换与借用规则**：`Load` 仅在成功时替换快照；失败会保留旧快照，但调用方必须处理失败，不能当作新配置生效。`Selected`、`Pattern`、`Document` 返回借用视图，有效期到下一次成功加载、赋值或销毁为止。`Pattern` 在单候选未解析时仍可能返回学习种子，这不代表地址或布局可用。初始化完成后回调只能只读访问快照，不能与 `Load` 并发。
- **分阶段校验**：需要分阶段解析时，可用 `ProfileScanCache` 先批量扫描指定符号，再逐个 `Resolve`；合同校验、字段范围检查与入口校验分别共用 `LoadProfile(..., ProfileContract)`、`Profile::Value` 和 `MatchesProfileEntry`。

新增 `profile/` 目录后需重新 configure 再构建；配置更新随新的包 generation 生效，不写回 profile。完整 C ABI 与字段见 [profile 服务](../api-reference/platform-services.md#anomalyprofile)，单文件范例见 [`SummonLab/profile/compatibility.profile.json`](../../plugins/SummonLab/profile/compatibility.profile.json)。

## 3. 生命周期与入口

下面是最简文本显示插件（改编自 [`examples/tick_counter`](../../examples/tick_counter/plugin.cpp)）：

```cpp
#include "anomaly/sdk/cpp.hpp"

namespace {
const AnomalyUiServiceV1* g_ui{};

AnomalyStatusV1 ANOMALY_CALL Load(const AnomalyHostApiV1* host, void** context) {
    const auto ui = anomaly::sdk::Host(host).Query<AnomalyUiServiceV1>(
        ANOMALY_UI_SERVICE_V1_ID, ANOMALY_UI_SERVICE_V1_VERSION);
    if (!ui) return {ANOMALY_STATUS_V1_UNAVAILABLE, 0, {}};
    g_ui = ui.get();
    *context = &g_ui;
    return anomaly::sdk::Ok();
}
AnomalyStatusV1 ANOMALY_CALL Start(void*) { return anomaly::sdk::Ok(); }
AnomalyStatusV1 ANOMALY_CALL Stop(void*, std::uint32_t) { return anomaly::sdk::Ok(); }
void ANOMALY_CALL Unload(void*) { g_ui = nullptr; }
void ANOMALY_CALL Draw(void*, const AnomalyUiServiceV1* ui) {
    if (ui == nullptr) ui = g_ui;
    anomaly::sdk::UiWindow window(ui, "My Plugin");
    if (!window) return;
    ui->text(ui->user, anomaly::sdk::StringView("Hello from a plugin"));
}
}  // namespace

ANOMALY_SDK_EXPORT AnomalyStatusV1 ANOMALY_CALL AnomalyPluginEntryV1(
    AnomalyPluginDescriptorV1* descriptor) {
    if (descriptor == nullptr || descriptor->struct_size < sizeof(*descriptor))
        return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    *descriptor = {
        sizeof(*descriptor), ANOMALY_PLUGIN_API_V1_MAJOR, ANOMALY_PLUGIN_API_V1_MINOR,
        anomaly::sdk::StringView("example.my-plugin"),
        anomaly::sdk::StringView("My Plugin"),
        anomaly::sdk::StringView("Me"), anomaly::sdk::StringView("1.0.0"),
        Load, Start, Stop, Unload, /*on_update*/ nullptr, Draw,
        /*on_overlay*/ nullptr};
    return anomaly::sdk::Ok();
}
```

生命周期回调及其线程亲和性：

| 回调 | 时机 | 线程域 |
| --- | --- | --- |
| `on_load` | 加载后查询服务、注册资源 | Lifecycle |
| `on_start` | 激活插件 | Lifecycle |
| `on_update(delta)` | 每 tick 逻辑更新 | Game |
| `on_draw(ui)` | 每帧绘制插件窗口 | Render |
| `on_overlay(ui)` | 每帧绘制持久覆盖层（窗口关闭时仍调用） | Render |
| `on_stop(deadline)` | 停止并提交状态 | Lifecycle |
| `on_unload` | 卸载前释放资源 | Lifecycle |

Render 回调必须保持纯绘制路径。游戏语义服务查询、cursor 推进、分页、名称解析与统计应放在 Game 域 `on_update` 中，整理成插件自有的不可变展示快照；`on_draw` 与 `on_overlay` 只在短锁内复制快照，锁外调用 UI。持久世界标记用 `on_overlay`，常规窗口内容用 `on_draw`。[`nte_combat_demo`](../../examples/nte_combat_demo/plugin.cpp) 演示了这一边界：仅在新伤害到达时解析来源与参与者，静止帧不重复调用 NTE 服务。

完整入口与描述符定义见[生命周期与 Core 服务](../api-reference/lifecycle-and-core.md)。

## 4. 查询服务并优雅降级

服务通过 `query_service` 获取，当前统一使用版本 1。C++ 封装 `Host::Query` 会自动校验 `struct_size`、`api_major` 和 `service_version`，失败返回空 `ServiceRef`：

```cpp
const auto config = anomaly::sdk::Host(host).Query<AnomalyConfigServiceV1>(
    ANOMALY_CONFIG_SERVICE_V1_ID, ANOMALY_CONFIG_SERVICE_V1_VERSION);
if (!config) { /* 该服务不可用，走降级逻辑 */ }
```

> [!IMPORTANT]
> 插件必须能处理服务不可用。UI 服务可能尚未就绪；NTE 服务在缺少活动 Profile 或 Feature 校验失败时也会返回 `UNAVAILABLE`。调用前检查 `struct_size`，调用后检查返回 status。

未授权的服务返回 `ANOMALY_STATUS_V1_PERMISSION_DENIED`，与尚未就绪的 `ANOMALY_STATUS_V1_UNAVAILABLE` 区分。

## 5. Manifest v2

每个插件都必须包含 `manifest.json`：

```json
{
  "schemaVersion": 2,
  "id": "example.my-plugin",
  "name": "My Plugin",
  "description": "Shows current player and session diagnostics.",
  "author": "Me",
  "license": "MIT",
  "version": "1.0.0",
  "entry": "plugin.dll",
  "api": {"major": 1, "minMinor": 0, "maxMinor": 0},
  "games": ["nte"],
  "builds": ["nte-*"],
  "loadPhase": "game-ready",
  "services": [
    {"id": "anomaly.ui", "minVersion": 1},
    {"id": "anomaly.config", "minVersion": 1}
  ],
  "capabilities": ["ui", "configuration"]
}
```

完整字段规范见[Manifest 与 capability](../api-reference/manifest-and-capabilities.md)与 [`schemas/plugin-manifest.schema.json`](../../schemas/plugin-manifest.schema.json)。

- `id`：固定两段小写 kebab 标签 `<作者>.<插件名>`（例如 `CCYellowStar` 写作 `ccyellowstar`）。不允许多于两段，`local` / `builtin` / `plugin` 前缀及反域名写法会被校验拒绝。
- `description`：管理界面“关于”区域的英文回退简介，中文翻译放在本地化目录的 `plugin.description`。
- `builds`：构建兼容性声明（支持 `nte-*` 或精确 fingerprint）。当前生产 Runtime 不计算 fingerprint，也不会用它拦截加载，不能当作运行时安全检查。
- `license`：单个 SPDX identifier（公开分发必填）。

### 文本本地化

所有用户可见文案都应通过 [`anomaly.localization`](../api-reference/lifecycle-and-core.md#anomalylocalization) 获取（共用 `ui` capability），C++ 使用 `anomaly::sdk::Localizer`：

```cpp
#include "anomaly/sdk/localization.hpp"

anomaly::sdk::Localizer localizer;  // 服务不可用时自动返回英文回退

// 在 on_load 中查询一次：
localizer = anomaly::sdk::Localizer(host);

const std::string title = localizer.Text("window.title", "My Plugin");
const std::array arguments{std::string_view(std::to_string(count))};
const std::string status =
    localizer.Format("status.cached", "Cached {0} entries", arguments);
```

本地化文件放在与 `manifest.json` 同级的 `locales/<locale>.json`：

```json
{
  "schemaVersion": 1,
  "locale": "zh-CN",
  "messages": {
    "window.title": "我的插件",
    "plugin.description": "展示当前玩家与会话诊断",
    "status.cached": "已缓存 {0} 条"
  }
}
```

- `key` 仅允许 `[a-z0-9._-]`、长度 ≤ 255，消息不能为空。
- 占位符 `{0}`..`{7}` 必须与英文回退**完全一致**，否则宿主静默回退英文；字面花括号写成 `{{` / `}}`。
- 宿主使用 `window.title` 作为管理界面显示名、`plugin.description` 作为简介，缺失时才回退到 manifest 的 `name` / `description`（manifest 保持英文回退）。
- 在 `manifest.services` 中声明 `{"id": "anomaly.localization", "minVersion": 1}`。
- 进程运行期间语言固定（切换需重启游戏），因此文案可在产生位置直接解析，不必延迟到绘制阶段。
- 用仓库脚本一次性校验 key 覆盖、占位符掩码、残留中文字面量与 manifest 回退语言：
  `pwsh -NoProfile -File tools/check_plugin_i18n.ps1 -Plugin <插件名>`（省略 `-Plugin` 检查全部插件）。

## 6. Capability 与授权

**每个非可选 required service 都必须声明对应 capability**，否则包会在 DLL 映射前被拒绝。声明未知 capability，或存在未映射 / 缺少对应 capability 的 required service，都会导致无法加载。`anomaly.core` 本身无需 capability。

完整映射表见[Manifest 与 capability · capability 映射](../api-reference/manifest-and-capabilities.md#capability-映射)。

原始内存访问是**独立授权**：
- `read_memory` 需要 `memory-read`
- `write_memory` 需要 `memory-write`

缺少授权时返回 `PERMISSION_DENIED`。

> [!NOTE]
> capability 用于约束服务可见性与资源归属，**不是**同进程 native 代码的安全沙箱。新插件应优先使用语义 NTE snapshot 服务，避免直接读取游戏对象内存。

### 周围拾取

需要拾取周围 `PropBox_`、`InteractBox_` 或随机物品 Actor 时，声明 `nte-pickup` capability 并查询 `anomaly.nte.pickup`。在 Game Update 中提交 `AnomalyNtePickupRequestV1`，在 Draw/UI 中读取 `AnomalyNtePickupSnapshotV1`。提交成功只表示请求已排队，确认计数与 2 秒截止时间由宿主维护；状态为 `QUEUED` 或 `CHECKING` 时不要重复提交。

插件不得自行扫描 GObjects/World、解析 `BPGetInteractEntries` 或 `BPCanTryInteract`，也不得直接调用 UE `ProcessEvent`、修改 UFunction flags 或读取 `bInteractFinish`。这些逻辑归属 NTE 适配器的 Profile gate 与线程域，避免实体 generation、对象生命周期和确认逻辑在插件间分叉。确认时优先复用实体缓存和直接状态字节，仅在截止时调用一次 `BPCanTryInteract`。

### 点击游戏 UI 按钮

需要点击游戏界面按钮（如打开界面、领取奖励）时，声明 `nte-ui-buttons` capability 并查询 `anomaly.nte.ui-buttons`。标准流程：`request_scan` → 等请求 `COMPLETE` → `find` 按名称 / 文字 / 所在界面定位按钮 → `request_click` → 等请求 `COMPLETE` 并检查 `status`。多步操作按此顺序串联，界面变化后重新扫描。宿主在点击前会重新检查按钮是否被遮挡；返回 `CONFLICT` 表示此刻不可点击，应等待或重扫，不要加 `FORCE` 强行点击。

禁止自行扫描 GObjects 找按钮、直接调用按钮 UFunction 或模拟鼠标点击——绕过 Slate 命中测试去点被遮挡按钮会让游戏状态失常。服务合同见 [`anomaly.nte.ui-buttons`](../api-reference/nte-services.md#anomalynteui-buttons)。

### 地图地标传送

需要列出地图可传送地标时，声明 `nte-map-landmarks` capability 并查询 `anomaly.nte.map-landmarks`。地标目录由宿主从活动 Profile 验证的 `TeleportPoint` DataTable 构建；插件只消费 `TeleportID`、所属世界、世界坐标、有效目的坐标、楼层与类型，不自行扫描 GObjects、解析 DataTable 或调用 `ProcessEvent`。

目录用 `sequence` 标识不可变版本。插件缓存一次完整枚举，只在 `sequence()` 变化时重新读取，并校验每次 `snapshot_at()` 返回的 `snapshot.sequence` 与目标序列一致。选中状态保存 `sequence + index`，不要缓存 UE 指针或把 UI 文本反推为 ID：

```cpp
const auto sequence = service->sequence(service->user);
if (sequence != 0 && sequence != cached_sequence) {
    std::vector<AnomalyNteMapLandmarkSnapshotV1> next;
    const auto count = service->count(service->user);
    next.reserve(count);
    bool complete = true;
    for (std::uint32_t index = 0; index < count; ++index) {
        AnomalyNteMapLandmarkSnapshotV1 item{sizeof(item)};
        const auto status = service->snapshot_at(service->user, index, &item);
        if (status.code != ANOMALY_STATUS_V1_OK || item.sequence != sequence) {
            complete = false;
            break;
        }
        next.push_back(item);
    }
    if (complete && service->sequence(service->user) == sequence) {
        landmarks = std::move(next);
        cached_sequence = sequence;
    }
}
```

`on_draw`（Render 域）只负责展示选项并把选中的 `sequence`、`index` 和 mode 写入插件待处理状态；`on_update`（Game 域）在开发者模式确认后构造 `AnomalyNteMapLandmarkTeleportRequestV1` 并调用 `teleport`。若目录已刷新，旧请求返回 `NOT_FOUND`，插件刷新列表并提示重新选择，切勿猜测新索引。

仓库内的 `plugins/TeleportLandmarksProbe` 是该模式的开发者调试示例：它只依赖 `anomaly.ui` 与 `anomaly.nte.map-landmarks`，不含任何签名、偏移、原始内存读取或 UE 调用代码。

## 7. 签名恢复、布局学习与资源所有权

### Signature v1（地址自动恢复）

在允许同步状态 I/O 的调用域中，`anomaly.interop.signature` v1 会自动记录成功命中的指令，并在原签名零匹配时尝试恢复。知识保存在插件 state 目录的 `signature-knowledge/signatures.json`，插件原有签名、源码、manifest 与 C ABI 无需改动。Game/Render 回调会跳过学习与恢复路径，因此请在启动阶段解析签名。原签名多匹配仍返回 `CONFLICT`，证据不足或无法唯一恢复仍返回 `NOT_FOUND`。

原始签名接口只返回地址、没有布局校验合同，因此只通配 RIP 相对地址和相对分支操作数，保留对象成员与栈位移字节（原 pattern 已有通配符保持不变）。学习窗口零匹配时，框架会尝试从原 pattern 的完整指令重新推导，无需手写备用 pattern。已编译进 DLL 的常量偏移无法被签名恢复替换，窗口外或未受约束的布局变化也无法由此校验；绕过该服务自行扫描的插件不享受恢复能力。

### Signature v2（地址与字段偏移联合学习）

需要自动学习字段偏移的插件可选用 signature v2：在 manifest 中将该服务的 `minVersion` 设为 `2`，并包含 `anomaly/sdk/signature.hpp`。签名与偏移种子从公共 profile 加载，启动阶段调用一次框架 API，后续回调只读本地快照。假设已验证的 `profile` 包含单候选的 `pause` / `resume`：

```cpp
const AnomalySignatureFieldV2 fields[]{
    anomaly::sdk::FieldSeed("PlayingID", profile.layout.at("PlayingID"), 4),
    anomaly::sdk::FieldSeed("Paused", profile.layout.at("Paused")),
};
inline constexpr AnomalySignatureMemberV2 members[]{
    anomaly::sdk::MemberUse(0, 4, ANOMALY_SIGNATURE_MEMBER_READ_V2),
    anomaly::sdk::MemberUse(1, 1, ANOMALY_SIGNATURE_MEMBER_WRITE_V2),
};
const AnomalySignatureWitnessV2 witnesses[]{
    anomaly::sdk::Witness("pause", profile.symbol("pause").candidates.front().pattern, members),
    anomaly::sdk::Witness("resume", profile.symbol("resume").candidates.front().pattern, members),
};
const anomaly::sdk::LayoutSchema schema{
    profile.module, profile.section, fields, witnesses};

// Lifecycle / Worker；signature 是已查询的 AnomalySignatureServiceV2。
auto resolved = anomaly::sdk::ResolveLayout(signature, schema);
if (resolved) {
    const auto& layout = resolved.value();
    const auto pause_address = layout.address("pause");
    const auto paused_offset = layout.offset("Paused");
    // 将地址与偏移存入插件 Context，后续访问使用 paused_offset。
}
// 失败时通过 resolved.error() 报告原因，并停用依赖该组布局的功能。
```

框架会校验对象来源、访问宽度、对齐、唯一匹配与多提取点一致性，整组通过后才发布并学习。若某个函数因游戏更新失效（原签名与学习记录均未命中），结果中该地址为 0，其余字段与地址照常发布：为同一字段声明第二个独立读取点（如 `pause` 之外的另一处访问）即可在单点失效时保住该字段；需要该地址的 Hook 自行用 `resolve` 再找一次，仍失败则只跳过该 Hook。种子绝不是失败兜底值。完整限制、C ABI 输出所有权与错误码见[Interop 与内存](../api-reference/interop-and-memory.md#版本-2同时解析地址与字段布局)。HiFi 插件已接入 `PlayingID`、`Paused`、`PlayerType`、`CurrentID`、`OwnedIDs`，核心播放与可选专辑分组解析，专辑组失败时保留原有降级行为。

### 代际资源所有权

所有由 Platform / Interop / IPC 创建的 handle 都**绑定到插件 generation**：
- Scheduler / IPC 中尚未开始的工作会在 stop / reload 时自动取消。
- tracked Patch 在 release / stop / reload 时自动恢复原字节；可恢复的 Patch 必须使用 `anomaly.interop.patch`。
- function Hook 的 detour 必须用 `begin_callback` / `end_callback` 包裹；当前仅支持 function kind。
- 插件回调首次故障后停止后续调用；失败的 stop 代际保持隔离。

宿主分配的内存必须由宿主 allocator 释放；公开边界禁止传递 C++ STL、异常、`ImGuiContext*`、裸 `UObject*` 或宿主内部对象。

## 8. 本地开发循环

```powershell
cmake -S . -B build -DAnomalySDK_DIR=C:\AnomalySDK\lib\cmake\AnomalySDK
cmake --build build --config Debug
anomaly-plugin validate build\package\MyPlugin
anomaly-plugin pack build\package\MyPlugin --output .\dist
anomaly-test-host --plugin .\dist\example.my-plugin --reload 10 --ticks 60
```

> [!NOTE]
> `anomaly-plugin` 和 `anomaly-test-host` 是**从 Anomaly 仓库源码按需构建的开发工具**，不包含在发布的 `Tools.zip` 中（详见[从源码构建 · Tools 包与源码开发工具](building.md#tools-包与源码开发工具)）。

`anomaly-test-host` 是**无游戏**的离线夹具：它会加载插件包并执行多轮 tick 与热重载，用来验证生命周期和降级逻辑。因为没有真实游戏适配器，NTE 服务会保持 `UNAVAILABLE`，但插件本身必须能干净地加载与卸载。

## 9. 部署与热重载

把通过 TestHost 验证的包复制到 `Anomaly\plugins\<包目录>`。文件监控（带防抖）会自动：

1. 校验新代际；
2. 停止旧 Scope；
3. 仅重载**变更包及其依赖闭包中的下游包**。

也可在管理界面点击 **Reload all** 显式全量重载。激活前会预检 static / 受支持的 delay-load import、private CRT / system DLL 以及同名已加载模块；动态 `LoadLibrary` 加载的模块不在预检范围内，插件需自行避免进程级 DLL 名称冲突。

## 10. 分发

- `manifest.json` 的 `license` 填写单个 SPDX identifier；资产或 native 依赖的独立许可证随包附带。
- Debug 与 Release 构建必须满足同一 ABI 契约。
- 优先使用语义 snapshot 服务；确需原始内存访问时再显式声明 `memory-read` / `memory-write`。

如果想让用户直接在 **Plugins > 可用** 中一键安装，需要把目录包压成根目录结构正确的 ZIP 并发布 `pluginmaster.json`。详见[发布第三方插件](plugin-distribution.md)。

## 示例一览

| 示例 | 演示内容 |
| --- | --- |
| [`hello_ui`](../../examples/hello_ui/plugin.c) | 纯 C 的 scoped Window / Font / Texture / Input / Hotkey 与宿主托管 UI；资源未就绪时降级绘制 |
| [`tick_counter`](../../examples/tick_counter/plugin.cpp) | C++ RAII + Game 线程 Tick |
| [`reliable_config`](../../examples/reliable_config/plugin.cpp) | 通过 Config ABI 注册 JSON Schema、读取配置并在 `on_stop` 原子提交 |
| [`nte_inspector`](../../examples/nte_inspector/plugin.cpp) | Session 生命周期事件、有界 EntityPage、类名解析与宿主快照指标 |
| [`nte_combat_demo`](../../examples/nte_combat_demo/plugin.cpp) | Game 域增量消费角色伤害事件，Render 域仅绘制本地快照 |

## 相关文档

- [API 参考](../api-reference/README.md) — 完整接口签名
- [发布第三方插件](plugin-distribution.md) — ZIP、插件源与发布流程
- [架构概览 · ABI 边界](architecture.md#abi-边界)
- [贡献指南](contributing.md)
