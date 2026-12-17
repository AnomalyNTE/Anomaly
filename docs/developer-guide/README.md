# 开发者文档

> **简体中文** · [English](../en/developer-guide/README.md)

这部分面向**插件作者**和**框架贡献者**。如果只是想日常使用 Anomaly，请移步 [用户文档](../user-guide/README.md)。

## 推荐阅读顺序

1. [从源码构建](building.md) — 环境要求、用 `build.cmd` 一键编译、测试验证与发布打包。
2. [架构概览](architecture.md) — 线程怎么分、服务谁来管、哪些边界不能跨。
3. [插件开发](plugin-development.md) — 用纯 C ABI v1 SDK 从零写一个插件（Manifest、权限、生命周期、Profile 与热重载）。
4. [发布第三方插件](plugin-distribution.md) — 打成标准 ZIP、写 `pluginmaster.json` 插件源、上线验证。
5. [贡献指南](contributing.md) — 日常协作流程、代码红线与最小验证要求。

查具体函数签名、结构体字段和错误码，直接看 [API 参考](../api-reference/README.md)。

## 快速直达

| 你想做什么 | 先看这里 |
| --- | --- |
| 拉代码并编译出运行包 | [从源码构建](building.md) |
| 搞懂项目里每个目录归谁管 | [架构概览](architecture.md) · `.agents/architecture.md` |
| 从零写一个插件 | [插件开发](plugin-development.md) · [插件模板](https://github.com/AnomalyNTE/Anomaly-Plugin-Template) · [5 个 SDK 示例](../../examples/README.md) |
| 让玩家在「可用」页里直接下载你的插件 | [发布第三方插件](plugin-distribution.md) |
| 查纯 C ABI 与 JSON Schema | [API 参考](../api-reference/README.md) · `include/anomaly/sdk/` · `schemas/` |
| 给主仓库提 PR | [贡献指南](contributing.md) · [`AGENTS.md`](../../AGENTS.md) |
