# 安装与更新

> **简体中文** · [English](../en/user-guide/installation.md)

普通用户不需要自己编译源码，下载 Runtime 压缩包、完整解压，再用启动器接入游戏即可。

Anomaly 提供两种接入方式：

- **注入模式（推荐，默认）**：直接把 Core 注入 `HTGame.exe`，**不往游戏目录写任何文件**，干净且不和游戏目录里的其他工具冲突。
- **代理模式（可选）**：把 `dwmapi.dll` 和 `Anomaly\` 放进游戏目录，以后直接从游戏快捷方式启动就能自动生效。

> [!CAUTION]
> Anomaly 会进入游戏进程并读取或修改运行状态。使用前请先阅读仓库根目录 [README](../../README.md) 中的免责声明。

## 1. 下载并解压 Runtime 包

发布页通常会提供多个压缩包，日常使用只需要这一个：

```text
Anomaly-<版本号>-runtime.zip
```

> `sdk.zip` 给插件开发者使用，`tools.zip` 包含诊断 CLI、离线主题编辑器和 MCP 桥接程序，都不能代替 Runtime。
>
> 如果需要接入 Anomaly MCP，请额外下载 `Anomaly-<版本号>-tools.zip`，按里面的 `anomaly-mcp/README.md` 配置桥接程序（Python 和依赖需自行准备，发布包不附带；源码说明见 [Anomaly MCP](../../tools/anomaly_mcp/README.md)）。

将 Runtime ZIP **完整解压**到一个普通文件夹中。不要直接在压缩包里双击运行，也不要只把 `AnomalyLauncher.exe` 单独拷出来——启动器运行时需要同级的 `dwmapi.dll` 和 `Anomaly\` 目录。

解压后的主要文件如下：

```text
AnomalyLauncher.exe          启动器（负责注入、安装与更新）
dwmapi.dll                   代理模式使用的入口 DLL
Anomaly\
  Anomaly.Core.dll           Runtime 主程序
  anomaly.ini
  repository.json
  plugin-repositories.json
  assets\
  locales\
  profiles\
  plugins\                   随包提供的内建插件
```

从源码构建时，等价目录在 `.build\windows-vs2022\game-package`，详见[从源码构建](../developer-guide/building.md)。

## 2. 接入游戏

### 方式 A：注入模式（推荐）

注入模式不会改动游戏目录，平时也无需把 `AnomalyLauncher.exe` 复制到游戏目录里；但请保持解压文件夹完整，注入时会直接读取其中的 Core 和 Profile。

1. 如果旧版 `AnomalyLauncher.exe` 还在运行，先关闭它。
2. 运行解压出来的 `AnomalyLauncher.exe`（弹出 UAC 提示时点允许）。
3. 在顶部的 **启动** 页面检查两个路径（自动识别不对时，点右侧按钮重选）：
   - **启动器目录**：国服选择官方 `NTELauncher.exe`；国际服支持 `NTE*Launcher.exe`，包括台服 `NTETWLauncher.exe`。启动器会从已保存路径、运行中的启动器、注册表和常见安装位置发现启动器，再在附近查找实际包含 `HTGame.exe` 的游戏目录。
   - **游戏目录**：指向**直接包含 `HTGame.exe` 的文件夹**，不要选游戏安装根目录。常见路径如下：
     ```text
     Neverness To Everness\Client\WindowsNoEditor\HT\Binaries\Win64\
     ```
4. 保持默认的 **注入模式**，按游戏当前状态点击对应按钮：
   - **游戏还没开**：点 **启动并附加**，启动器会拉起官方启动器并自动附加到这次新启动的 `HTGame.exe`。
   - **游戏已经在运行**：点 **注入到运行中的进程**，直接注入而不重启游戏（就算注入失败，游戏也会继续正常运行）。
5. 进入游戏后，按 **`Insert`** 呼出 Anomaly 界面。

> [!TIP]
> - **启动并附加** 和 **注入到运行中的进程** 互斥：检测到正在运行的 `HTGame.exe` 时，前者不可点；游戏未运行时，后者不可点。
> - **注入模式** 和 **代理模式** 也互斥：如果之前装过代理，注入按钮会被禁用，请先到 **启动 → 代理模式** 点 **禁用**。
> - 如果游戏从启动起就限制进程句柄导致注入失败，请改用下面的**代理模式**。

### 方式 B：代理模式（可选）

如果你希望以后直接从游戏快捷方式启动就自动加载 Anomaly，可以使用代理模式。缺点是会在游戏目录写入 `dwmapi.dll` 和 `Anomaly\`，且无法与 RE-UE4SS 等同名 `dwmapi.dll` 代理共存。

1. 先退出游戏和官方启动器。
2. 打开 `AnomalyLauncher.exe` 的 **启动** 页面，确认游戏目录指向 `HTGame.exe` 所在文件夹，然后切到 **代理模式**。
3. 等状态显示“未安装”后点击 **安装**，看到状态变为“已启用”再关闭启动器。
4. 像平时一样启动游戏，进入后按 **`Insert`** 呼出界面。

安装完成后，`Win64\` 目录下至少会多出：

```text
Win64\
  HTGame.exe
  dwmapi.dll
  Anomaly\
    Anomaly.Core.dll
```

#### 暂时停用与卸载（代理模式）

- **暂时停用**：退出游戏，在 **启动 → 代理模式** 点 **禁用**，启动器会把 `dwmapi.dll` 改名为 `dwmapi.dll.disabled`；想恢复时点 **启用**。改动只对**下一次**启动生效，不会卸载当前游戏里的 Runtime。
- **彻底卸载**：退出游戏，在 **启动 → 代理模式** 点 **卸载** 并确认删除范围。这会删掉游戏目录里的 `dwmapi.dll`（或 `dwmapi.dll.disabled`）以及整个 `Anomaly\` 目录（包括配置、插件和运行数据）。只想临时关掉请用 **禁用**。

#### 不用启动器，手动复制

干净安装也可以手动完成：退出游戏，把 Runtime 包里的 `dwmapi.dll` 和整个 `Anomaly\` 目录复制到 `HTGame.exe` 旁边即可。

如果游戏目录里本来就有 `dwmapi.dll`，请先确认它属于哪个工具，不要直接覆盖来历不明的文件。升级已有安装时建议交给启动器处理，避免覆盖你的配置和自定义插件。

#### 与 RE-UE4SS 冲突或手动清理

Anomaly 和 RE-UE4SS 都占用游戏目录下的 `dwmapi.dll`，不能同时存在。如果目录里有不认识的 `dwmapi.dll`，或者 `dwmapi.dll` 与 `dwmapi.dll.disabled` 同时存在，启动器会提示“存在冲突”且不会替你覆盖。

需要手动清理时：

1. 退出游戏和启动器。
2. 删除确认属于 Anomaly 的 `dwmapi.dll` 或 `dwmapi.dll.disabled`（不要误删其他工具的文件）。
3. 删除游戏目录里的 `Anomaly\`（需要保留配置或自装插件请先备份）。
4. 如果想把启动器记住的路径也一起清掉，删除解压目录里的 `AnomalyLauncher.json`。

### 确认已成功接入

游戏启动后，如果下面两份日志正常生成并记录了游戏 PID，就说明 Runtime 已经成功加载：

- `Anomaly\logs\anomaly-runtime.log`：Core 启动状态、游戏 PID、诊断管道信息。
- `Anomaly\anomaly-platform.log`：界面、插件和平台服务日志。

`Anomaly\logs\` 下的结构化日志会按体积滚动，最后写入超过 3 天或让目录超过 48 MiB 的旧日志会被自动清理，平时无需手动删除；如果需要留存排查证据，请尽早复制出来。

如果按 `Insert` 没反应，先看这两份日志有没有生成，再按[故障排查与 FAQ](troubleshooting.md)逐项排查。

## 3. 更新版本

### 方式 A：启动器自动更新（推荐）

打开 `AnomalyLauncher.exe` 时，启动器会自动检查 GitHub 最新版本，无需手动找包：

1. 发现新版本时会弹出更新窗口，显示当前版本、新版**更新说明**，以及 **跳过此版本** 和 **更新到 x.y.z** 两个按钮。
2. 只有点击 **更新到 x.y.z** 才会开始下载 `Anomaly-<版本号>-runtime.zip`（可随时点 **取消**，取消不算失败），下载完成后自动解压覆盖当前目录并重启启动器。
3. 点 **跳过此版本** 后不会再为这一版弹窗（记录在 `AnomalyLauncher.json` 中），但顶部模式栏（启动 / 模组 / 设置）仍会显示“发现新版本 x.y.z”，点击可随时重新打开更新窗口；也可以在 **设置 → 更新** 里手动点 **检查更新**（遇到 GitHub HTTP 403 限流时，页面会直接提示并给出发布页链接）。
4. 不想让启动器自动联网，在 **设置 → 更新** 关掉 **自动检查更新** 即可。

自动更新只替换新版自带的文件，你的个人文件会原样保留：

- `AnomalyLauncher.json`
- `Anomaly\anomaly.ini`、`repository.json`、`plugin-repositories.json`
- `Anomaly\config\`、`state\`、`logs\`、`crashes\`

> [!NOTE]
> 自动更新**只更新当前解压目录**。如果你用**代理模式**把 Anomaly 装进了游戏目录，重启新版启动器后，还需要去 **启动 → 代理模式** 再点一次 **更新**。

#### 加速镜像、校验与网盘备选

- **检查更新**会先直连 GitHub，失败或限流时依次尝试以下 gh-proxy 镜像，并把成功地址记到 `AnomalyLauncher.json` 的 `update.endpoint` 供下次优先使用：
  ```text
  https://v4.gh-proxy.org/<原始地址>
  https://gh-proxy.org/<原始地址>
  https://v6.gh-proxy.org/<原始地址>
  https://cdn.gh-proxy.org/<原始地址>
  https://axisnow.gh-proxy.org/<原始地址>
  ```
- **安装包下载不走镜像**：直接从本仓库 release 公布的 `github.com` 地址下载，校验文件大小和 **SHA-256**（GitHub asset digest）通过后才解压，校验结果记入 `Anomaly\logs\launcher-update.log`。缺少大小或有效 SHA-256 的包不会自动安装，需从发布页手动下载。
- **连不上 `github.com` 怎么办**：更新弹窗下方提供 **夸克网盘**（`https://pan.quark.cn/s/81a25f50de52?pwd=gGdV`）和 **百度网盘**（`https://pan.baidu.com/s/1x5PpiYT8GM2z0_axmcAJ9w?pwd=hfs5`）两个国内源按钮，下载同一版本的 Runtime ZIP 后按下面的手动更新步骤操作即可。

### 方式 B：手动更新 / 更新代理模式安装

如果是从网盘或发布页手动下载了新版 ZIP，或者需要更新游戏目录里的代理安装：

1. **不要直接覆盖旧的解压目录**，把新版 Runtime ZIP 完整解压到一个新文件夹。
2. 退出游戏。
3. 运行新版 `AnomalyLauncher.exe`，确认已选中正确的 `HTGame.exe` 所在目录。
4. 如果使用注入模式，直接从这个新目录接入游戏即可；如果使用代理模式，等状态显示“可更新”后点击 **更新**。

启动器会比对新旧 `Anomaly.Core.dll` 的 SHA-256，Core 有变化时才会显示“可更新”。更新代理安装时会自动保留：

- `anomaly.ini`、仓库配置和 `config\` 下的用户设置；
- `state\`、`logs\`、`crashes\` 中的运行数据；
- 你自己添加的插件和其他非官方自带文件；
- 代理当前的启用/禁用状态。

新版自带的 Core、Profile 和内建插件会被替换成新版本（如果你手动改过内建文件，会被覆盖；长期改动请放在自定义插件或本地配置中）。安装和更新通过临时目录与备份目录切换，万一失败会自动尽量恢复原状，不需要先手工卸载旧版。

## 下一步

- [快速上手](quickstart.md)：第一次进入游戏与呼出界面
- [第三方插件](third-party-plugins.md)：在游戏内下载、更新和卸载社区插件
- [配置参考](configuration.md)：修改切换键、语言和 Profile 目录
- [NTE Build Profile](nte-profiles.md)：了解为什么部分依赖游戏结构的功能可能暂不可用
