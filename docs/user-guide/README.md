# 用户文档

> **简体中文** · [English](../en/user-guide/README.md)

这里面向日常使用 Anomaly 的玩家：怎么装、怎么开插件、怎么热加载 Mod、怎么换皮肤，以及出问题时先看哪儿。想自己写插件或从源码编译，请看 [开发者文档](../developer-guide/README.md)。

## 推荐阅读顺序

1. [安装与更新](installation.md) — 下载正确的压缩包，用启动器接入游戏和升级版本。
2. [快速上手](quickstart.md) — 进游戏按 `Insert`、同意须知、启用第一个插件。
3. [内建插件](built-in-plugins.md) — 随包自带的 49 个插件分别能干什么、怎么操作。
4. [BetterPose × Blender 联动](better-pose-blender.md) — 把游戏角色骨架和镜头实时连进 Blender 编辑。
5. [第三方插件](third-party-plugins.md) — 在游戏内下载、更新、卸载社区插件，管理插件源。
6. [模组管理](mods.md) — 在启动器和游戏里管理 Mod，无需重启即可生效。
7. [主题与背景](theme.md) — 切换配色（默认奶娃主题）、加背景图和贴纸、用网页编辑器排版。
8. [配置参考](configuration.md) — 修改菜单快捷键、界面语言，以及各类配置文件的位置。
9. [故障排查与 FAQ](troubleshooting.md) — 按 `Insert` 没反应、下载失败、游戏闪退等常见问题的解决办法。
10. [NTE Build Profile](nte-profiles.md) — 为什么游戏更新后部分功能会变灰，以及怎么看适配状态。
11. [诊断 CLI](diagnostics-cli.md) — 需要给开发者提供详细诊断信息时用的命令行工具。

## 常见词大白话解释

看文档或报错信息时，可能会碰到这几个词：

| 词 | 大白话意思 |
| --- | --- |
| **Runtime / Core** | 真正跑在游戏里的核心模块（`Anomaly.Core.dll`），管着菜单和所有插件。 |
| **注入模式** | 默认推荐方式：点一下按钮把 Core 挂进游戏，**不往游戏目录里放任何文件**。 |
| **代理模式** | 传统方式：把 `dwmapi.dll` 放进游戏目录，以后直接点游戏图标也会自动带起 Anomaly。 |
| **插件（Plugin）** | 一个装有 `manifest.json` 和 `plugin.dll` 的文件夹，能在游戏里直接开关和热重载。 |
| **插件源** | 一个在线列表地址（`pluginmaster.json`），告诉 Anomaly「可用」页面里有哪些第三方插件能下。 |
| **Profile** | 给 Anomaly 用的“游戏版本地图”，告诉它坐标、血量、实体这些数据在当前游戏版本里藏在哪儿。 |

> 使用前请先阅读根目录 [README](../../README.md) 里的免责声明。
