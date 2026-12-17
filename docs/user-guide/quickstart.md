# 快速上手

> **简体中文** · [English](../en/user-guide/quickstart.md)

按[安装与更新](installation.md)准备好之后，5 步就能开始在游戏里使用 Anomaly。

## 1. 启动游戏

- **注入模式**：打开 `AnomalyLauncher.exe` → **启动 → 注入模式**。游戏还没开就点 **启动并附加**；已经在跑就点 **注入到运行中的进程**（不用重启游戏）。
- **代理模式**：像平时一样启动游戏即可。

进入游戏后，如果 `Anomaly\logs\anomaly-runtime.log` 和 `Anomaly\anomaly-platform.log` 已生成且记录了游戏 PID，说明 Runtime 已经成功加载。

## 2. 按 `Insert` 呼出管理界面

按 **`Insert`** 打开或折叠 Anomaly 主界面（首次居中显示为 `1040×700`，位置与大小保存在 `Anomaly\anomaly-imgui.ini`）。

主界面顶部固定有三个页面：

| 页面 | 用途 |
| --- | --- |
| **Plugins** | 开关/重载已装插件，下载和更新第三方插件，管理插件源。 |
| **Diagnostics** | 查看 Runtime 状态；**Developer** 区域包含服务、Hook、内存和 NTE 兼容性信息。 |
| **Settings** | 调整语言、快捷键等平台与插件设置。 |

> [!IMPORTANT]
> 第一次打开界面会弹出 **首次使用须知**。勾选 **我已阅读并同意以上说明** 并点 **同意并继续** 才会解锁插件功能（结果保存在 `Anomaly\config\platform-settings.json` 的 `interface.notice_accepted_version`）。点 **暂不使用** 会关闭界面，下次打开时继续提示。

> [!NOTE]
> 主窗口刻意没有关闭按钮，防止误关后打不开平台；用 `Insert` 折叠/展开即可（也能恢复异常关闭的主窗口）。如果想让某个窗口在折叠时保持展开，点它标题栏上的锁按钮。

## 3. 启用内建插件

打开 **Plugins** 页即可看到随包附带的内建插件。首次安装时所有插件默认关闭，按需逐个启用即可——如果某个插件有必需依赖，Runtime 会自动一并启用。

- 用管理界面里的 **Open / Hide** 显示或隐藏插件窗口（点了插件窗口右上角的 X 后也能从这里重新打开）。
- 每个插件都是独立目录包，直接放根目录的裸 DLL 或缺少 `manifest.json` 的目录不会被加载。

各内建插件的具体功能见[内建插件](built-in-plugins.md)。

> [!TIP]
> 坐标、实体 ESP、传送等功能依赖游戏 Profile。如果它们显示不可用或降级，先看看 [NTE Build Profile](nte-profiles.md) 里的符号和 Feature 状态。

## 4. 安装第三方插件（可选）

打开 **Plugins > 可用**，找到想装的插件点 **安装**。装好后会出现在 **已安装** 里且默认关闭，看完说明和状态再手动启用。

有新版本时可在 **更新** 里升级，添加或停用插件源在 **第三方插件** 里操作。详见[第三方插件](third-party-plugins.md)。

## 5. 按 `Insert` 切回游戏

再次按 **`Insert`** 折叠界面即可回到游戏。折叠后所有 Anomaly 窗口不再拦截鼠标，但插件的前景绘制（如 ESP 覆盖层）仍会正常显示。

---

**需要命令行诊断？** `tools.zip` 里的 `anomaly-cli.exe` 可通过游戏 PID 连接诊断管道查看状态与模块，详见[诊断 CLI](diagnostics-cli.md)。

## 下一步

- [配置参考](configuration.md) — 修改切换键、语言和性能选项
- [内建插件](built-in-plugins.md) — 了解每个内建插件的用途
- [第三方插件](third-party-plugins.md) — 下载、更新和管理社区插件源
- [故障排查与 FAQ](troubleshooting.md) — 解决界面、插件和 Feature 常见问题
