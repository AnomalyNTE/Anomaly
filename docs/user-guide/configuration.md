# 配置参考

> **简体中文** · [English](../en/user-guide/configuration.md)

Anomaly 的日常设置在 `Anomaly\anomaly.ini` 中，多数常用项也可以直接在启动器或游戏内界面里改，不需要手改文件。

> [!NOTE]
> 游戏签名与结构偏移**不在** `anomaly.ini` 中，它们存放在 [NTE Build Profile](nte-profiles.md)；`anomaly.ini` 只负责快捷键、语言、性能参数和目录位置。

## 常用设置

### 快捷键

Anomaly 有两个全局快捷键，推荐直接在 **Anomaly Launcher > 启动设置** 中按键录入，也可以手动修改 `anomaly.ini` 中的 `[Platform]`（修改 INI 后需重启 Runtime）：

| 键 | 默认键位 | `anomaly.ini` 字段 | 作用 |
| --- | --- | --- | --- |
| 呼出 / 折叠界面 | `Insert` | `ToggleKey=45` | 展开或折叠所有未锁定的菜单窗口（标题栏锁按钮可让单个窗口保持展开） |
| 一键隐藏 / 恢复全部 | `Delete` | `HideAllKey=46` | 独立隐藏或恢复全部 Anomaly 窗口与叠加内容（含锁定窗口和 ESP） |

两键互不干扰：全隐藏时按 `Insert` 只会记录菜单状态，按 `Delete` 恢复后会显示最新状态；两键同时按下时各自切换。两者不能设成同一个键（若手动改 INI 设成相同键，优先执行菜单切换）。

`ToggleKey` 和 `HideAllKey` 使用 Win32 虚拟键码，常见值如下（完整列表见微软 [Virtual-Key Codes](https://learn.microsoft.com/windows/win32/inputdev/virtual-key-codes)）：

| 键 | 十进制码 |
| --- | --- |
| `Insert`（默认） | `45` |
| `Delete`（全隐藏默认） | `46` |
| `Home` | `36` |
| `End` | `35` |
| `F1` | `112` |

### 语言

在 `[Platform]` 中设置 `Language`，支持三种取值：

- `auto` — 进程启动时按 Windows 系统语言自动选择（默认）。
- `zh-CN` — 简体中文。
- `en-US` — 英文。

> [!NOTE]
> 修改 `Language` 后需要**重启对应进程**才能生效。启动器语言在启动器自己的「设置」页中独立设置，选完立即生效。

### 界面布局与主题

- 游戏内主界面是可拖动、可缩放的浮动窗口，位置与尺寸保存在 `Anomaly\anomaly-imgui.ini`。首次显示时居中为 `1040×700`；主管理窗口没有关闭按钮，旧版本遗留的关闭状态会在启动时自动修复。
- 界面配色在 **设置 > 界面 > 配色** 里选（**默认是奶蛙 / Naiwa**）；背景图与贴纸保存在 `Anomaly\config\themes\`（`layout.json` 通用，`<配色名>.json` 专属）。出厂只带 Naiwa 预设（`naiwa.json` 及其贴纸），其余文件在你首次调整背景或贴纸时才生成。详细用法见[主题与背景](theme.md)。

### 第三方插件源（`plugin-repositories.json`）

日常安装、更新和卸载插件的步骤见[第三方插件](third-party-plugins.md)。插件源地址保存在 `Anomaly\plugin-repositories.json`，运行包自带一个已启用的 GitHub 索引（具体地址以包内文件为准）：

```json
{
  "schemaVersion": 1,
  "enabled": true,
  "allowInsecureSources": false,
  "repositories": [
    {
      "url": "https://example.com/pluginmaster.json",
      "enabled": true
    }
  ]
}
```

- 插件源和下载地址默认必须使用 HTTPS；`file://` 仅用于本地测试，需要显式设置 `"allowInsecureSources": true`。
- 在 **Plugins > 第三方插件** 应用插件源后会立即刷新，无需重启 Runtime；网络失败时仍保留上一次成功获取的列表。
- 安装时会重新下载插件包并校验 ZIP 路径、Manifest ID、版本、游戏、Plugin API 和入口 DLL。卸载仅删除插件包，`Anomaly\config\plugins\` 中的插件设置会保留。

## `anomaly.ini` 完整字段参考

以下是默认配置示例：

```ini
[Platform]
Enabled=1
Visible=0
Embedded=1
AttachToProcessWindow=1
ToggleKey=45
HideAllKey=46
Language=auto
PluginDirectory=plugins

[Performance]
UpdateSlowMilliseconds=2
DrawSlowMilliseconds=4
PlayerSnapshotTickInterval=1
EntitySnapshotTickInterval=1
ActorSnapshotTickInterval=60

[Profiles]
Game=nte
Directory=profiles
LocalDirectory=profiles-local
ManagedDirectory=state/profiles/managed

[Analyzer]
PipePrefix=Anomaly
MaxScanResults=1024
```

### [Platform]

| 字段 | 默认值 | 说明 |
| --- | --- | --- |
| `Enabled` | `1` | 是否启用平台（UI 与插件宿主）。 |
| `Visible` | `0` | 启动时是否自动显示主界面；默认 `0`，进游戏后按 `Insert` 手动呼出。 |
| `Embedded` | `1` | `1` 启用 D3D12 交换链内嵌模式（游戏内直接渲染界面）。 |
| `AttachToProcessWindow` | `1` | 仅在关闭内嵌模式、改用 Win32 回退后端时生效；独立演示程序始终使用普通窗口。 |
| `ToggleKey` | `45` | 呼出 / 折叠界面的虚拟键码（`45` = `Insert`）。 |
| `HideAllKey` | `46` | 隐藏 / 恢复全部窗口与叠加内容的虚拟键码（`46` = `Delete`），不能与 `ToggleKey` 相同。 |
| `Language` | `auto` | UI 语言（`auto` / `zh-CN` / `en-US`）。 |
| `PluginDirectory` | `plugins` | 插件目录（相对 `Anomaly\`）。 |

### [Performance]

| 字段 | 默认值 | 说明 |
| --- | --- | --- |
| `UpdateSlowMilliseconds` | `2` | 判定插件 `on_update` 回调偏慢的阈值（毫秒）。 |
| `DrawSlowMilliseconds` | `4` | 判定插件 `on_draw` 回调偏慢的阈值（毫秒）。 |
| `PlayerSnapshotTickInterval` | `1` | 玩家快照的采样间隔（tick）。 |
| `EntitySnapshotTickInterval` | `1` | 实体快照的采样间隔（tick）。 |
| `ActorSnapshotTickInterval` | `60` | 全关卡 Actor 快照的重扫间隔（tick）。调大可降低开销，调小能让新生成或已销毁的 Actor 更快更新到快照。 |

### [Profiles]

| 字段 | 默认值 | 说明 |
| --- | --- | --- |
| `Game` | `nte` | 当前游戏标识。 |
| `Directory` | `profiles` | 运行包自带的 Profile 目录。 |
| `LocalDirectory` | `profiles-local` | 本地覆盖目录（优先级最高）。 |
| `ManagedDirectory` | `state/profiles/managed` | 更新源下发的 Profile 目录（优先级居中）。 |

Runtime 按 **本地覆盖 > 更新源下发 > 运行包自带** 的顺序选择活动 Profile，详见 [NTE Build Profile](nte-profiles.md)。

### [Analyzer]

| 字段 | 默认值 | 说明 |
| --- | --- | --- |
| `PipePrefix` | `Anomaly` | 诊断命名管道前缀。注意：`anomaly-cli.exe` 固定连接 `Anomaly-<PID>`，修改此项后 CLI 将无法直接连接。 |
| `MaxScanResults` | `1024` | 单次签名扫描返回的最大命中数量。 |

---

## 进阶配置（普通用户无需修改）

以下两项仅面向维护 Profile 更新源或需要串联其他外部 DLL 宿主的高级用户，日常游玩无需改动。

### 签名更新源（`repository.json`）

`Anomaly\repository.json` 控制 Runtime 的 Profile 签名更新源。运行包默认关闭该功能（`"enabled": false`），且不预置更新地址或信任密钥：

```json
{
  "schemaVersion": 1,
  "enabled": false,
  "allowFileSources": false,
  "withdrawalPolicy": "block-new",
  "freshness": {
    "maximumClockSkewSeconds": 300,
    "maximumIndexAgeSeconds": 86400,
    "maximumOfflineAgeSeconds": 604800,
    "downgradePolicy": "reject"
  },
  "sources": [],
  "trustKeys": []
}
```

如需启用，必须同时配置 `sources` 和 `trustKeys`。

### 外部宿主 DLL（`config\hosts.json`）

部分第三方工具必须在游戏创建图形设备之前安装 Hook。为此，Runtime 在 Core 初始化的最前端预留了一个独立的外部 DLL 加载点（与插件系统无关），配置文件为 `Anomaly\config\hosts.json`：

```json
{
  "schemaVersion": 1,
  "hosts": [
    "D:\\Hosts\\example-host.dll",
    "%LOCALAPPDATA%\\ExampleHost\\host.dll",
    { "path": "..\\Example\\plugin-host.dll", "enabled": false }
  ]
}
```

- `schemaVersion`：仅接受 `1`（缺省按 `1` 处理）。
- `hosts`：按数组顺序加载。每项可以是路径字符串，或 `{ "path": ..., "enabled": false }`（暂时停用但保留路径）。
- 路径规则：支持 `%ENV%` 环境变量展开；相对路径以 `Anomaly\` 为基准；同一路径（不区分大小写）只加载一次。
- 文件不存在、`hosts` 为空或全部停用时，会直接跳过，不解析 JSON 也不写日志。
- **生效范围**：仅通过 `dwmapi.dll` 随进程启动引导时生效；运行中注入（`anomaly-inject --pid`）一律跳过（此时图形设备与交换链已创建）。
- **加载方式**：使用 `LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)` 优先从宿主所在目录解析依赖，加载成功后立即以 `GET_MODULE_HANDLE_EX_FLAG_PIN` 锁定不再卸载。单个宿主失败不影响其他条目或 Runtime 启动。
- 请保留宿主原本的文件名，不要改成代理名（如 `dxgi.dll`、`dwmapi.dll`），以免与其他工具冲突。

相关日志记录在 `Anomaly\logs\anomaly-runtime.log`（或 `anomaly-runtime.jsonl` 的 `event_id`）：

| 事件 | 含义 |
| --- | --- |
| `hosts.payload.loaded` | 加载成功（`pinned=true`） |
| `hosts.payload.skipped` | 非进程启动引导，跳过加载 |
| `hosts.payload.missing` / `hosts.payload.failed` | 文件不存在 / `LoadLibrary` 失败 |
| `hosts.config.invalid` | JSON 格式错误或结构不符 |
| `hosts.config.legacy_ignored` | 检测到旧版 `hosts.txt`，已不再读取 |

## 相关

- [NTE Build Profile](nte-profiles.md) — 游戏签名与结构偏移
- [主题与背景](theme.md) — 配色、背景图与贴纸
- [插件的持久化设置](../developer-guide/plugin-development.md) — 插件自身的 JSON 配置位于 `Anomaly\config\plugins\`
