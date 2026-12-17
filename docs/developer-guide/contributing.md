# 贡献指南

> **简体中文** · [English](../en/developer-guide/contributing.md)

欢迎参与贡献。本页概括日常交付流程与不可突破的架构边界。**协作约定的权威来源是仓库根目录的 [`AGENTS.md`](../../AGENTS.md)**，动手前请先通读。

## 交付流程

1. 开始前执行 `git status --short --branch`，保留与当前任务无关的已修改和未跟踪文件。
2. 编辑前先明确改动归属的**模块与公开边界**；以最小改动完成需求，不夹带无关重构或格式化。
3. 行为变更必须在**所属层**补充或更新验证；优先跑最窄的相关验证，仅在跨模块边界或改动构建图 / 公开 ABI / 打包时扩大范围。
4. 完成前执行 `git diff --check`，检查差异，并在说明里写清实际跑过的验证（或未执行原因）。

## 提交规范

**提交不是每项修改的必需步骤**——仅在用户或任务流程明确要求提交时才创建 Git commit。需要提交时，使用 **Conventional Commit** 风格：

```text
fix(plugin): drain callbacks before unload
build(cmake): unify the local preset entry point
docs(sdk): document the config schema migration flow
```

- 只暂存明确文件，**禁止 `git add -A`**。
- 不改写他人的提交，也不用 `reset --hard` 或强制 checkout 隐藏工作。
- `.local/` 仅放本机临时 fixture，严禁暂存、提交或用 `git add -f` 强行加入版本控制。

## 不可突破的代码边界

以下规则源自 [`AGENTS.md`](../../AGENTS.md)，是架构完整性的硬底线：

- **`src/bootstrap/dwmapi/`**：必须在 **Loader Lock 外**工作，仅转发系统导出并异步启动 Core，不放入配置、Hook、UI、扫描或插件加载。
- **`src/runtime/`**：拥有 Session 状态、停止传播、服务生命周期与 Dispatcher 所有权。即使启动中途失败，已启动的服务也必须按依赖**反序**停止。
- **`src/platform/`、`src/services/`、`src/diagnostics/`**：保持**游戏无关**，不依赖 NTE 布局或游戏专用策略。
- **`src/game/ue5/` 与 `src/game/nte/`**：前者负责已验证的通用 UE 符号，后者按来源优先级选择活动 Profile 与 Feature Gate。新增偏移或签名必须配套 **Profile、validator 与降级行为**，禁止硬编码在插件或 UI 中。
- **`src/plugin/`**：负责 Catalog、包、generation、Scope、热重载与故障隔离。每个插件可见资源都要登记在 `PluginScope`，回调不得越出其 generation lease。
- **`src/render/` 与 `src/ui/`**：Render 回调**不得**扫描包、加载 DLL、等待生命周期任务或执行同步文件 / 网络 I/O。
- **`include/anomaly/sdk/`**：公开 DLL 边界只允许纯 C ABI、定宽类型、opaque handle、清晰所有权与 version / `struct_size` 校验。不得暴露 STL、异常、RTTI、裸 UE 对象、`ImGuiContext*` 或内部头文件。
- **Core 手工映射无静态 TLS 规则**：`anomaly_core` 以手工映射方式运行，映像不能携带 loader 管理的静态 TLS。链接进 `anomaly_core` 的代码**禁止**使用 `thread_local`，也禁止会拉入 `_Init_thread_epoch` 的函数级动态初始化局部静态变量；线程本地状态一律使用 [`include/anomaly/thread_local_value.hpp`](../../include/anomaly/thread_local_value.hpp) 的 FLS 封装。任何新链接进 Core 的 target 都必须登记到根 `CMakeLists.txt` 的 `ANOMALY_MANUAL_MAP_TLS_FREE_TARGETS`，并确认构建出的核心映像没有 `.tls` 段且 TLS 目录为空。

完整模块、线程与变更影响图见[架构概览](architecture.md)与 `.agents/architecture.md`。

## 构建与验证

主仓库统一使用 `windows-vs2022`（配置）与 `windows-relwithdebinfo`（构建）preset；`build.cmd` 是同一套 CI 命令的快捷包装。**禁止**新建临时 NMake、Ninja、`build/` 或按阶段命名的主构建树。常用命令见[从源码构建](building.md)。

## 实时目标与数据安全

> [!CAUTION]
> 实时进程工具仅用于明确授权的诊断任务，不能当成日常验证手段。`anomaly-cli` 的 `write` / `patch` / `protect` / `alloc` / `free` 会修改其他进程，必须得到明确授权且目标**只能是自有测试进程**。Profile 重扫与实体扫描即使以读取为主，也需要明确请求和活动 Profile 上下文。

日志、dump、Profile 数据和诊断包都可能包含敏感信息，对外分享前务必审查并脱敏。

## 文档同步

- 用户可见行为变化，同步更新[用户文档](../user-guide/README.md)。
- 公开接口变化，同步更新 [API 参考](../api-reference/README.md)。
- 文档只写稳定接口与流程；易变数据（fingerprint、发布清单等）留在代码和构建产物中，避免文档漂移。
