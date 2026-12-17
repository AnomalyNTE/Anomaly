# 架构概览

> **简体中文** · [English](../en/developer-guide/architecture.md)

本页概述 Anomaly 的整体架构，帮助你在动手前建立清晰的心智模型。实现层的模块归属、依赖与线程边界速查见 `.agents/architecture.md`。

## 设计原则

1. **所有权域独立**：Bootstrap、Runtime、渲染、UE5 集成、NTE 集成与插件宿主各自管理自己的生命周期。
2. **内核与游戏解耦**：Runtime 内核不感知具体游戏；版本相关的签名、偏移与 validator 归属于适配器 Profile。
3. **单一所有权与反序关停**：每个长生命周期资源只有唯一所有者，停止时按依赖反序确定性回收。
4. **纯 C ABI 边界**：公开插件接口只用纯 C ABI，C++ 实现类型绝不跨越 DLL 边界。
5. **线程域隔离**：游戏回调与渲染回调拥有不同的线程亲和性，绝不共用同一条回调路径。
6. **单一当前合同**：一次推进一个可测试模块；仓库只维护当前版本合同，不保留旧 ABI / Manifest / 协议兼容层。

## 组件模型

```mermaid
flowchart TD
    Game["NTE / HTGame.exe"] --> Bootstrap["Bootstrap: dwmapi proxy"]
    Bootstrap --> Runtime["Runtime entry / RuntimeSession"]
    Runtime --> Graph["ServiceGraph"]
    Graph --> Platform["Windows 平台服务"]
    Graph --> Dispatch["Lifecycle / Game / Render / Worker Dispatcher"]
    Graph --> Hook["HookManager"]
    Graph --> Render["D3D11 / D3D12 渲染、输入与 UI"]
    Graph --> PluginHost["插件 Catalog 与 Runtime"]
    Graph --> Diagnostics["日志 / 指标 / 管道 / 恢复"]
    Graph --> Repository["Repository index / 网络 worker / 更新事务"]
    Graph --> UE5["UE5 适配器"]
    UE5 --> NTE["NTE 适配器"]
    NTE --> Profiles["Build Profile 与 validator"]
    PluginHost --> Scope["PluginScope 与资源 ledger"]
    Scope --> SDK["版本化 C 服务表"]
```

## 分层与依赖方向

依赖严格沿声明接口**向下**流动。Runtime 内核向适配器暴露接口，绝不 include NTE 适配器头文件；跨层回调统一经由 Dispatcher 投递，而不是直接伸手操作其他层的所有者。

| 层 | 负责什么 | 禁止依赖 |
| --- | --- | --- |
| Bootstrap | 系统 DLL 转发、Runtime 发现、启动请求 | 配置、扫描、Hook、插件、UI |
| Runtime 内核 | `RuntimeSession`、生命周期状态、`ServiceGraph`、停止传播 | UE5/NTE 符号、Direct3D 细节、插件实现 |
| 平台服务 | 模块、内存、文件、日志、worker 原语 | NTE 语义、插件策略 |
| 插件宿主 | Catalog、兼容性、状态机、Scope、热重载 | Direct3D 后端、固定 NTE 地址 |
| Repository / 更新 | 签名 index、有界 bundle、staging、rollback | 游戏对象、渲染提交、插件回调 |
| 渲染 / 输入 / UI | 交换链生命周期、输入路由、UI 服务 | 插件发现、包 I/O、游戏更新调度 |
| UE5 适配器 | 引擎通用的 world/object/name 与游戏线程锚点 | NTE 专用字段、插件管理 |
| NTE 适配器 | 活动 Profile 选择、Feature Gate、高层 NTE 服务 | Runtime 所有权决策 |
| 插件 | 插件自有状态与回调 | 内部头文件、service graph 变更、Runtime 单例 |

## 线程域

所有公开回调都绑定**唯一线程亲和性**。Dispatcher 任务携带 owner、generation、取消状态与 in-flight lease。Runtime 代码在持有 service graph、插件 catalog 或 hook manager 锁时，**不得**调用任何插件代码。

| 域 | 主要工作 | 禁止工作 |
| --- | --- | --- |
| Bootstrap | 在 loader lock 之外解析并启动 Runtime | 长循环、插件回调 |
| Lifecycle | 服务与插件状态转换、reload 提交、停止 | 直接访问游戏对象或渲染提交 |
| Game | UE5 / NTE tick 与 world 事件 | 包扫描、同步文件 I/O |
| Render | D3D11 / D3D12 提交、UI 绘制、纹理上传 | DLL 加载、插件发现、游戏更新 |
| Worker | 哈希、扫描、解析、压缩、后台计算 | 仅在 game/render 线程有效的指针 |
| Diagnostics | 解析请求、采集快照 | 直接修改 game/render 状态（应改用 dispatch） |

## 所有权与生命周期

`RuntimeSession` 是进程级所有者，统一管理 `ServiceGraph` 与 stop source。服务按依赖顺序启动、按依赖反序停止；哪怕中途某个服务启动失败，已经启动的服务也必须按反序逐一停止。

### 进程单实例与附加协调

- **Core 单实例占有权**：Core 在 `AnomalyStart` 中、启动任何服务或 Hook 前，先取得按 PID 命名的内核对象占有权，防止不同映像在同一进程里各自创建 Runtime。同一 Core 映像内的 session 可以停止后再启动，占有权会跨 session 保留（因为进程级签名与缓存 Hook 仍由该映像持有）。另一个 Core 映像尝试启动时会返回 `ERROR_ALREADY_INITIALIZED`，启动器将其视为“已附加”且不结束游戏。启动日志会记录 Core 映像地址和引导类型，方便区分重复入口。
- **外部映射短期锁与 `attach` 记录**：外部手动映射入口额外持有按目标 PID 命名的短期占有权，覆盖“检查已有映像 → 映射 → 启动”全过程，避免两个启动器或注入器同时通过检查。若启动超时但保留了映像，附加标记也会一并保留，防止再次映射仍在运行的 Core。`anomaly-runtime.log` 的 `attach` 记录包含调用者路径、PID/TID、目标 PID、映像地址和结果，用来区分同一启动器重复调用、多个启动器或其他外部附加入口——不要仅凭出现两份 Runtime 日志就断定用户重复点击。
- **启动器关闭时的停止传播**：启动器关闭时，Controller 的停止请求必须传给游戏捕获与 loader 等待逻辑。捕获应直接在当前工作线程运行，不能另开一个立即 `join` 却未连接停止信号的线程，否则窗口关闭后旧任务仍会在后台捕获下一次启动的游戏。取消只在开始映射前生效；已经发起的远程引导必须等待其完成并返回结果，不能因窗口关闭就释放仍在使用的映像。

### 插件代际与安全卸载

每个插件 generation 都会获得宿主创建的 `PluginScope`，集中登记该插件占用的所有宿主资源（订阅、任务、Hook、命令、UI 回调、纹理、Patch、IPC 端点）。卸载严格按五步执行：

1. 阻止新回调并取消排队中的任务；
2. 按依赖安全顺序回收已登记资源；
3. 等待仍持有当前 generation lease 的回调退出；
4. 调用插件的 `stop` / `unload`；
5. 仅当资源 ledger 与 in-flight 计数都归零后，才卸载 DLL。

如果 drain 超时，该 generation 会被标记为 **quarantine**，其 DLL 保持映射——强行 unmap 后继续执行残留代码，远比保留一个隔离模块危险。

## ABI 边界

已安装的 SDK 仅使用定宽整型字段、C 兼容结构体、函数表、string view 与 opaque handle，**不包含** STL 容器、C++ 异常、RTTI 对象、内部类或所有权不清晰的内存。

插件 ABI 只保留极小的生命周期入口，各项能力通过 `query_service` 获取独立版本化的服务表。调用方在读取服务表前必须校验 `struct_size` 与 `service_version`。跨插件通信走 `anomaly.ipc`，资源绑定到插件 ID 与 generation。完整接口见 [API 参考](../api-reference/README.md)。

## 源码布局

```text
src/bootstrap/dwmapi/   极薄代理入口、导出转发与 Runtime 引导
src/runtime/            RuntimeSession、ServiceGraph 与线程域 Dispatcher
src/services/           结构化日志、可靠存储等游戏无关服务
src/platform/           Windows 模块、内存、Pattern、配置与 Web 服务实现
src/diagnostics/        管道、命令分析、CrashReporter 与恢复
src/hook/               Owner-scoped HookManager 与 MinHook 后端
src/render/             DXGI 桥接、输入、帧调度、UI 资源管理与玻璃效果采样计划
src/render/dx11/        D3D11 设备、即时上下文提交、纹理上传与玻璃效果绘制
src/render/dx12/        D3D12 设备发现、命令队列、同步、纹理传输与玻璃效果绘制
src/ui/                 宿主 UI 服务、管理界面与 Win32 平台宿主
src/plugin/             Catalog、依赖、Scope、Runtime、Shadow 与热重载
src/repository/         Index、签名、bundle、网络 worker 与原子更新事务
src/game/ue5/           Build Profile、Symbol Resolver 与 UE5 适配器
src/game/nte/           NTE Profile 选择、降级与高层服务接线
```

## 运行时目录边界

```text
Game\Binaries\Win64\
  dwmapi.dll                        入口与系统导出跳板
  Anomaly\
    Anomaly.Core.dll                分析、内存 API、D3D11 / D3D12 ImGui、插件宿主
    anomaly.ini                     平台、Profile 目录与开发覆盖配置
    plugin-repositories.json        第三方插件频道与逐频道启用状态
    repository.json                 Profile 更新源与 trust root
    profiles\                       NTE Profile 与迁移模板
    profiles-local\                 最高优先级本地 Profile 覆盖
    state\profiles\managed\         Repository 发布的签名 Profile
    state\repository\               插件频道列表与签名 Index cache
    .anomaly-plugin-transactions\   插件安装的 staging / rollback 临时状态
    state\update-rollback\          插件与 Profile 的上一可用 generation
    config\plugin-enablement.json   全局插件启用默认值与逐插件覆盖
    config\plugins\                 anomaly.config 管理的插件 JSON 设置
    plugins\                        独立插件包、资源与进程隔离缓存
    logs\anomaly-runtime.log        Runtime 与管道服务日志
    anomaly-platform.log            平台与插件日志
    anomaly-imgui.ini               浮动窗口布局
```

日志目录受大小与时间双重限制，不会无限增长：`logs\anomaly-runtime.jsonl` 按体积滚动（单卷 8 MiB，保留 3 个历史文件）；`StructuredLogger` 在启动时和每小时维护周期内按 `PruneLogFiles` 策略清理旧日志——先删最后写入时间超过 3 天的文件，再从最旧的删起，直到目录内 `.log` / `.jsonl` 总大小不超过 48 MiB。当前正在写入的 jsonl 永不删除；新增日志文件只要使用这两个扩展名就会自动纳入清理，其他文件不受影响。

## 架构检查

- 一次干净的 `configure → build → install` 是基本集成门禁。
- ABI Snapshot 冻结 Windows x64 结构体布局与回调签名。
- 新增服务必须显式声明依赖与线程亲和性。
- 新增 NTE 地址必须配套 Build Profile 与 validator。
- 新增插件可见资源必须登记到 `PluginScope` ledger 并实现拆除。
- Present / Draw 路径禁止扫描包、加载 DLL 或驱动游戏更新。

## 设计决策

上文的[设计原则](#设计原则)与分层边界即是核心架构决策：单一所有权、游戏无关的 Runtime 内核、纯 C ABI、线程域隔离、单一当前合同。新增服务、NTE 地址或插件可见资源时，均须满足对应的[架构检查](#架构检查)。
