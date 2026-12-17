# Anomaly 文档中心

> **简体中文** · [English](en/README.md)

按你现在的目的选一个入口就行：

## 📘 [用户文档](user-guide/README.md)

**给玩家与普通用户**：安装启动、开关插件、装 Mod、换主题、排障。

- [安装与更新](user-guide/installation.md) — 下载解压、注入/代理模式、启动器更新
- [快速上手](user-guide/quickstart.md) — 进游戏按 `Insert`、启用插件
- [内建插件](user-guide/built-in-plugins.md) — 自带插件分别干什么、怎么用
- [BetterPose × Blender 联动](user-guide/better-pose-blender.md) — 用 Blender 实时调姿势和镜头
- [第三方插件](user-guide/third-party-plugins.md) — 游戏内下载、更新插件与管理插件源
- [模组管理](user-guide/mods.md) — 热加载 Mod、分类整理与在线下载
- [主题与背景](user-guide/theme.md) — 换配色、贴背景图和贴纸、离线布局编辑器
- [配置参考](user-guide/configuration.md) — 修改快捷键、语言与配置文件说明
- [NTE Build Profile](user-guide/nte-profiles.md) — 游戏更新后部分功能变灰时看这里
- [诊断 CLI](user-guide/diagnostics-cli.md) — 用 `anomaly-cli` 查看运行状态
- [故障排查与 FAQ](user-guide/troubleshooting.md) — 进不去、按 `Insert` 没反应、闪退怎么办

## 🛠️ [开发者文档](developer-guide/README.md)

**给插件作者与贡献者**：拉代码编译、理解架构、写插件并发布。

- [从源码构建](developer-guide/building.md) — 环境、`build.cmd`、验证与打包
- [架构概览](developer-guide/architecture.md) — 线程域、服务生命周期与模块边界
- [插件开发](developer-guide/plugin-development.md) — 从零写一个 C/C++ 插件
- [发布第三方插件](developer-guide/plugin-distribution.md) — 打包 ZIP 并接入插件源
- [贡献指南](developer-guide/contributing.md) — 工作流、代码边界与验证要求

## 📑 [API 参考](api-reference/README.md)

**给插件作者查接口**：纯 C ABI v1 完整契约。

- [约定与服务总览](api-reference/README.md)
- [生命周期与 Core 服务](api-reference/lifecycle-and-core.md)
- [平台服务（日志、配置、JSON、Profile、Mod 等）](api-reference/platform-services.md)
- [Interop 与内存](api-reference/interop-and-memory.md)
- [插件间 IPC](api-reference/ipc.md)
- [UI 与 GPU 纹理服务](api-reference/ui-services.md)
- [UE5 服务](api-reference/ue5-services.md)
- [NTE 专用服务](api-reference/nte-services.md)
- [本地 Web 服务](api-reference/web.md)
- [WebSocket 服务](api-reference/websocket.md)
- [Manifest 与 Capability](api-reference/manifest-and-capabilities.md)

---

> 公开 ABI 和 JSON Schema 以仓库里的 `include/anomaly/sdk/` 与 `schemas/` 为准。英文版位于 [`docs/en/`](en/README.md)，与中文版逐页对应。
