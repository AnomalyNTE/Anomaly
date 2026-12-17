# Anomaly SDK 示例

本目录提供 **5 个**可独立编译、可直接加载到 Anomaly 的示例插件，用来演示纯 C ABI v1 和轻量 C++ SDK wrapper 的常见用法。产品内建插件位于仓库根目录的 `plugins/`，不包含在本教学示例集中。

## 示例列表

| 示例 | 语言 | 演示内容 |
| --- | --- | --- |
| `hello_ui` | C11 | ABI v1 生命周期、作用域 Window / Font / Texture / Input 查询、generation handle，以及一个宿主自有窗口 |
| `tick_counter` | C++20 | 游戏更新回调与轻量 C++ SDK wrapper |
| `reliable_config` | C++20 | 通过 Config ABI 读写宿主管理的 JSON 配置；UI 改动先标为 dirty，`on_stop` 时落盘 |
| `nte_inspector` | C++20 | Session 生命周期事件、有界实体浏览、类名解析与 Host 快照 metrics |
| `nte_combat_demo` | C++20 | HP / 护盾计算、客户端可见伤害统计、技能分页与 Game 域技能调用 |

## 构建与运行

这是一个独立的 CMake 工程，使用已安装的 `AnomalySDK` 包。在 `examples/` 目录下执行：

```powershell
cmake -S . -B build `
  -DAnomalySDK_DIR=C:/path/to/sdk/lib/cmake/AnomalySDK
cmake --build build --config RelWithDebInfo
```

构建完成后，这 **5 个可加载插件包**会输出到 `build/packages/` 下，每个包目录内包含 `plugin.dll` 和对应的 `manifest.json`。将需要测试的包目录复制到 Anomaly 的插件目录即可加载。

## 各示例补充说明

- **`hello_ui`**：使用 Manifest schema v2，并显式声明每项资源 capability。它会请求包内相对路径 `assets/hello-ui.ttf` 作为字体（派生插件请放入带合适再分发许可的字体）；文件缺失时字体会进入 `FAILED` 状态，示例只在状态包含 `READY` 标志时才调用 `font.push`。示例使用的 1×1 RGBA 纹理直接来自调用方持有的字节数据，不依赖私有渲染器或图像解码库。
- **`nte_inspector`**：通过唯一的 Entities V1 合同做有界实体浏览，服务不可用时界面会显示 `unavailable`。所有 NTE 服务都是可选的：Profile、Feature、Validator 校验未通过或缺少 capability 都会让服务保持不可用。
- **`nte_combat_demo`**：每帧重新查询动态发布的 combat / skills / skill-invocation 服务。Draw 回调只缓存快照并把用户操作入队，真正的技能调用在下一次 Game 域 `on_update` 中执行；其 manifest 显式声明了独立的写入权限 `nte-skill-invocation`。
