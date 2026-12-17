# 故障排查与 FAQ

> **简体中文** · [English](../en/user-guide/troubleshooting.md)

按遇到的问题直接找对应解法。排查时最有用的是下面三份日志：

- `Anomaly\logs\anomaly-runtime.log` — Runtime 启动状态、游戏 PID、诊断管道名。
- `Anomaly\logs\anomaly-runtime.jsonl` — 结构化日志，按体积自动滚动（`.1`…`.3` 为历史文件）。
- `Anomaly\anomaly-platform.log` — 界面、插件与平台服务日志。

> [!NOTE]
> 日志会自动清理（超过 3 天或目录超过 48 MiB 时，启动时和运行中每小时清理一次），平时不用手动删。如果要反馈问题，请尽早把日志复制出来保存。

## 安装与启动器

### 选好目录后还是不能安装

逐项核对：

- **游戏目录**必须选**直接包含 `HTGame.exe` 的文件夹**，不是 `Neverness To Everness` 安装根目录。
- `AnomalyLauncher.exe`、`dwmapi.dll` 和 `Anomaly\Anomaly.Core.dll` 必须来自同一个完整解压的 Runtime 包，不能只把启动器单独拷走。
- 更新代理安装前必须先退出游戏，否则旧文件会被占用。

### 启动器提示“存在冲突”

游戏目录里已经有其他工具的 `dwmapi.dll`，或者 `dwmapi.dll` 和 `dwmapi.dll.disabled` 同时存在。启动器不会替你强行覆盖或删除——先确认现有文件属于哪个工具，决定只保留一个（Anomaly 和 RE-UE4SS 不能共用 `dwmapi.dll`）。

### “启动并附加”是灰色的

**启动 → 注入模式**里的 **启动并附加** 只能接管新启动的游戏。只要页面已经检测到正在运行的 `HTGame.exe`，它就会变灰——直接改点 **注入到运行中的进程**，或者先退出游戏再重新启动。

### “注入到运行中的进程”是灰色的

先点状态行旁边的刷新按钮重新扫一遍。如果列出了 `HTGame.exe` 但标记为不可附加，通常是因为游戏是以管理员权限启动的（请用管理员身份运行启动器），或者进程不是 x64。

### 注入到运行中的进程失败

先看弹窗里的 Win32 错误码和失败阶段。失败不会影响正在运行的游戏，你可以：

- 用**管理员身份**重新运行 `AnomalyLauncher.exe` 再试（最常见原因是游戏权限更高）；
- 直接重试一次，或者退出游戏后改用 **启动并附加**；
- 如果游戏从启动起就限制进程句柄，请改用 **代理模式**。

## 界面与渲染

### 按 `Insert` 没反应，界面弹不出来

按顺序检查：

1. **看日志有没有生成**：检查 `Anomaly\logs\anomaly-runtime.log` 是否记录了游戏 PID。没生成说明 Runtime 根本没加载进去（看下方“日志没有生成”）。
2. **确认快捷键没改过**：看 **Anomaly Launcher > 启动设置**，或者检查 `Anomaly\anomaly.ini` 里的 `[Platform] ToggleKey`（Win32 虚拟键码，默认 `45` 即 `Insert`）。
3. **确认平台开关正常**：`anomaly.ini` 的 `[Platform]` 下应为 `Enabled=1`、`Embedded=1`（`Visible=0` 是正常默认值，表示进游戏时先隐藏界面）。
4. **代理模式用户**：确认 `dwmapi.dll` 在 `HTGame.exe` 同级目录，且没被改成 `dwmapi.dll.disabled`，也没有和 RE-UE4SS 冲突。

### 开启 DLSS / 帧生成后黑屏、闪退或报 D3D12 Present 错误

**最快绕过方法**：退出游戏，打开 `Anomaly\anomaly.ini`，在 `[Platform]` 下改为：

```ini
Embedded=0
AttachToProcessWindow=1
```

保存后重新启动游戏。这会切换到独立窗口叠加模式，绕开游戏内嵌渲染链（注意：它的鼠标输入和独占全屏覆盖表现与内嵌模式略有不同）。

**如果要继续排查或反馈问题**：

- 分别测试只开 DLSS 超分辨率、开启帧生成，以及游戏中切换画质/分辨率后的表现，找出具体触发条件。
- 日志里出现 `E_ABORT` 只表示渲染提交被中止，不能单靠它定位具体组件；请一并收集 `Anomaly\logs`、`Anomaly\crashes` 和游戏崩溃报告。

### 日志没有生成 / Runtime 没加载进去

- **代理模式**：确认放进游戏目录的是 Anomaly 的 `dwmapi.dll`（不是系统文件），且游戏启动时确实会加载同级 `dwmapi.dll`。
- **注入模式**：如果游戏从创建进程起就限制句柄访问，注入会被系统拦截，请改用 **代理模式** 安装。

### 和 RE-UE4SS 冲突

Anomaly 和 RE-UE4SS 都使用游戏目录下的 `dwmapi.dll`，同一目录只能放一个，Anomaly 也不会顺带加载 `UE4SS.dll`。想同时用游戏目录里的 RE-UE4SS 时，Anomaly 请改用 **注入模式**。

## 第三方插件下载与更新

### “可用”页面是空的

1. 打开 **Plugins > 第三方插件**，确认总开关和至少一个插件源已开启，且源地址为 HTTPS。
2. 点 **应用**，回到 **可用** 再点右上角刷新。
3. 如果插件源暂时离线，页面可能只显示上次缓存的列表（首次使用没缓存就会空白）。
4. 某个插件单独没出现，通常是它在 `pluginmaster.json` 里缺了必填字段，或者 ID / SemVer 版本号格式不合法。

### 安装或更新失败

先看插件行下方的报错原因，再查 `Anomaly\anomaly-platform.log`。常见报错含义：

- `plugin package URL must use HTTPS` — 下载链接不是 HTTPS 或地址无效。
- `manifest id/version does not match` — 插件列表和 ZIP 内的 `manifest.json` 版本没同步更新。
- `package has no manifest.json at its root` — ZIP 里多套了一层文件夹，`manifest.json` 不在根目录。
- `manifest plugin API does not match` / `not published for this game` — 该插件不支持当前 Runtime 版本或当前游戏。
- **提示缺少依赖** — 安装器不会自动下依赖，请到 **可用** 页把依赖插件单独装上。

更多操作细节见[第三方插件](third-party-plugins.md)。

## 插件运行问题

### 插件加载不出来

- 确认插件是**包含 `manifest.json` 的目录包**（根目录里的裸 DLL 或没有 Manifest 的文件夹不会加载）。
- 在 **Plugins** 页查看该插件的**状态原因**，常见拒绝原因：
  - **unknown capability** — Manifest 写了不存在的 capability。
  - **required service missing mapping / capability** — 必需服务没声明对应的 capability。
  - **DLL 预检冲突** — 和已加载模块同名，或存在无法隔离的原生依赖冲突。

capability 与服务的对应关系见[插件开发](../developer-guide/plugin-development.md)和[Manifest 与 capability](../api-reference/manifest-and-capabilities.md)。

### 插件加载成功了，但部分功能不可用或灰掉

这通常是 [Feature 降级](nte-profiles.md#feature-降级)：当前游戏版本缺少对应 Profile 声明，或符号、内存布局、ABI 校验未通过。插件本身仍会正常运行，只是受影响的功能保持 `unavailable`。

可以在游戏内 **Diagnostics > Developer > NTE Compatibility** 或用 CLI 的 `ue` 命令查看具体哪些 Feature 不可用。

### 重载插件后行为异常

- 修改单个插件包时，只会重载该插件**以及依赖它的下游插件**；想全部重载请点 **Reload all**。
- 如果某个插件的旧版本在重载时没有及时完成收尾，Anomaly 会把旧 DLL 暂时留在内存里直到退出游戏，而不是强行卸载它（强行卸载仍在执行的代码更容易导致游戏崩溃）。遇到这种情况，重启一次游戏即可彻底清理。

## CLI 与诊断

### `anomaly-cli` 连不上

- 确认 `--pid` 填的是**游戏进程**的 PID（可在 `anomaly-runtime.log` 里查）。
- 诊断管道只允许**同一个 Windows 用户**访问。普通权限终端就能连（即使游戏以管理员权限运行，Runtime 也会以中完整性发布管道，无需管理员终端）。
- 如果 PID 正确却报 `pipe connection failed: 5`：先确认用户一致，再检查 `anomaly-cli.exe` 是否被标成了低完整性（例如刚从浏览器下载）。在终端执行下面命令修复后重试：
  ```powershell
  icacls <路径>\anomaly-cli.exe /setintegritylevel Medium
  ```
- 确认 `anomaly.ini` 中的 `[Analyzer] PipePrefix` 和预期一致。

### CLI 命令返回 error

响应里的 `error.code` / `error.message` 是固定错误标识。内存写入类命令要求目标地址所在内存页存在且可写。

## 配置问题

### 改了 `Language` 没生效

修改 `Language` 后需要**重启对应进程**才生效。合法取值只有：`auto`、`en-US`、`zh-CN`。

### 找不到插件保存的设置文件

- 各插件通过 `anomaly.config` 保存的设置：`Anomaly\config\plugins\`
- 插件的全局开关状态：`Anomaly\config\plugin-enablement.json`

## 崩溃与转储

- 崩溃报告器正常启用时，未处理异常会自动生成 `MiniDumpNormal` 和配套 metadata。
- 如果系统的 `DbgHelp` / `DbgCore` 不可用，Anomaly 只会停用崩溃转储并继续启动游戏；日志里的 `crash_reporter.disabled` 会记录具体的加载错误码。

> [!CAUTION]
> 诊断包、崩溃转储和 Profile 数据可能包含本机或账号等敏感信息，发给他人前请先审查并脱敏。

## 还没解决？

- 回头核对[安装与更新](installation.md)、[第三方插件](third-party-plugins.md)和[配置参考](configuration.md)。
- 源码构建与开发问题见[开发者文档](../developer-guide/README.md)。
