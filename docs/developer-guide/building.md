# 从源码构建

> **简体中文** · [English](../en/developer-guide/building.md)

## 环境要求

- **Windows 10 / 11 x64**
- **Visual Studio 2022** C++ 生成工具（MSVC）
- **Windows SDK**
- **CMake 3.22+**
- **PowerShell 7+（`pwsh`）** — 运行 `tools\*.ps1`、测试工具与发布脚本需要

## 唯一受支持的构建路径

> [!IMPORTANT]
> 主仓库只有**一套**受支持的构建路径：CMake Preset `windows-vs2022`（配置）+ `windows-relwithdebinfo`（构建）。CI、发布和本地开发全部走这条路径。**不要**另建 `cmake -S/-B`、NMake、Ninja 或按阶段命名的构建树。构建配置以 [`CMakePresets.json`](../../CMakePresets.json) 为准。

### 一条命令

`build.cmd` 是标准命令序列的薄包装。默认只构建 Runtime、Tools 与 SDK 所需的 target，并把可直接部署的运行包安装到 `GameRuntime` 目录：

```powershell
.\build.cmd
```

| 参数 | 作用 |
| --- | --- |
| （无参数） | 构建 Runtime、Tools、SDK，并安装可直接部署的运行包 |
| `fixtures` | 额外构建开发夹具（`anomaly-platform-preview`、BetterPose 与自动战斗测试程序） |
| `symbols` | 额外生成 linker PDB 并暂存 Symbols 组件（仅用于本地调试） |
| `testplugins` | 额外构建并安装开发者测试插件包（`MapSpawnExporter`、`NteMovementHold`、`NteNavmeshDemo`、`NtePickupDemo`、`TeleportLandmarksProbe`）；归属独立的 `TestPlugins` 组件，发布包永远不含 |
| `package` | 额外把 Tools、SDK（开启 `symbols` 时含 Symbols）安装到 `.build\windows-vs2022\package`，与发布目录结构一致 |

参数支持组合，例如 `.\build.cmd fixtures package`。开发夹具和 PDB 都不属于正式发布组件，默认不构建，只有显式传入参数时才会生成。

### 等价的手动命令

```powershell
cmake --preset windows-vs2022
cmake --build --preset windows-relwithdebinfo --parallel
cmake --install .build\windows-vs2022 --config RelWithDebInfo `
  --prefix .build\windows-vs2022\game-package --component GameRuntime
```

按需在 configure 阶段传入可选开关：
- `-DANOMALY_BUILD_TEST_FIXTURES=ON`（对应 `fixtures`）
- `-DANOMALY_BUILD_SYMBOLS=ON`（对应 `symbols`）
- `-DANOMALY_BUILD_TEST_PLUGINS=ON`（对应 `testplugins`，安装时需额外执行 `--component TestPlugins`）

### 产物位置

| 内容 | 路径 |
| --- | --- |
| 工具与开发夹具（CLI、验证工具等） | `.build\windows-vs2022\bin\RelWithDebInfo` |
| 可直接部署的干净运行包 | `.build\windows-vs2022\game-package` |
| 发布组件暂存目录（`build.cmd package`） | `.build\windows-vs2022\package\{runtime,tools,sdk}` |

运行包目录结构见[安装与更新](../user-guide/installation.md)。CLI 与验证工具留在 `bin`，不会混入游戏运行包。

## 无游戏预览界面

`anomaly-platform-preview.exe` 是开发夹具，需先开启 `ANOMALY_BUILD_TEST_FIXTURES`（运行 `.\build.cmd fixtures`）。启动后它会在独立进程中走与游戏内一致的 Platform 和 PluginManager 路径，方便无游戏调试界面与插件。

- **背景与置顶**：窗口原生菜单栏提供绿色（`#00FF00`）、白色和自定义背景色，不占用画布区域；“窗口”菜单提供“始终置顶”开关，窗口正常出现在任务栏与 Win+Tab 中。默认绿底、不置顶，正常关闭时会把偏好写入 `anomaly.ini` 的 `[Preview] BackgroundColor` 和 `AlwaysOnTop`。
- **插件同步**：预览目录的插件与 `GameRuntime` 安装清单保持同步（含 DLL、manifest、本地化与资源），不包含 `NO_RELEASE` 示例或 `TestPlugins` 测试包。重建预览 target 时会自动刷新镜像并清理已移除的插件包，同时保留现有的 `anomaly.ini`、配置与运行状态。

仅增量重建预览时运行：

```powershell
cmake --preset windows-vs2022 -DANOMALY_BUILD_TEST_FIXTURES=ON
cmake --build --preset windows-relwithdebinfo --target anomaly-platform-preview --parallel
```

修改宿主本地化目录后也要重建预览，确保 EXE 内的消息定义与目录一致；把新目录直接拷给旧 EXE 会因未知 key 校验失败而整体回退英文。

## 发布打包

从同一构建树生成正式发布包：

```powershell
pwsh -NoProfile -File .\tools\package_release.ps1 `
  -BuildDirectory .build\windows-vs2022 `
  -Version 1.0.0 `
  -OutputDirectory .build\release\1.0.0
```

命令会确定性产出三个组件 ZIP 以及校验与元数据文件：

| 组件 ZIP | 内容 |
| --- | --- |
| **Runtime** | 代理、Core、配置、内置 Profile、默认内建插件包与 1 个示例插件包（`NteCombatDemo`）；不含开发者测试插件包（见 `build.cmd testplugins`） |
| **SDK** | 头文件、CMake 包与五个示例（源码 + 独立 CMake 工程） |
| **Tools** | `anomaly-cli.exe`、离线主题编辑器 `theme-editor/index.html` 与 MCP 桥接项目 `anomaly-mcp/`（不含 Python 或依赖） |

同目录还会生成 `SHA256SUMS.txt`、`release-manifest.json` 和三份 SPDX 2.3 `sbom/*.spdx.json`。Tag workflow 发布上述三个 ZIP，并为它们生成 GitHub build provenance attestation。PDB 不随发布分发，本地调试请用 `build.cmd symbols`。

## Tools 包与源码开发工具

`Tools` 发布组件包含以下三项（外加许可证与版权说明）：

| 工具 | 用途 |
| --- | --- |
| `anomaly-cli.exe` | 命名管道诊断客户端 |
| `theme-editor/index.html` | 离线主题布局编辑器 |
| `anomaly-mcp/` | MCP 桥接源码、项目配置与安装说明 |

- `AnomalyLauncher.exe` 随 **Runtime** 分发；`anomaly-platform-preview.exe` 属于开发夹具，仅在 `build.cmd fixtures` 后生成。
- MCP 的安装与客户端配置见随包提供的 `anomaly-mcp/README.md`，仓库源码说明见 [Anomaly MCP](../../tools/anomaly_mcp/README.md)；Python 与依赖需自行准备。
- `anomaly_inspect`、`anomaly-plugin`、`anomaly-profile`、`anomaly_abi_snapshot`、`anomaly_test_host` 和 `anomaly_injector` 均为**仅源码提供的开发工具 target**，不包含在 `Tools` 发布包中，需要时可按 target 单独构建。

## 相关文档

- [架构概览](architecture.md)
- [贡献指南](contributing.md)
- [插件开发](plugin-development.md)
