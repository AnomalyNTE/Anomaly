<div align="center">

<img src="./logo.png" alt="Anomaly" width="256" height="256" />

# Anomaly 异象

**稳定、灵活、开放的《异环》插件平台**

<p align="center">
  由 <a href="https://github.com/DetourWorks/ABCFramework"><strong>ABCFramework</strong></a> 强力驱动
</p>

<a href="https://discord.gg/tfeh8QQ9Vy"><img src="https://img.shields.io/badge/Discord-Join%20the%20community-5865F2?style=for-the-badge&logo=discord&logoColor=white" alt="Join the Anomaly Discord" /></a>

<p align="center">
  <strong>简体中文</strong> · <a href="README.en.md">English</a>
</p>

<p align="center">
  <a href="docs/user-guide/quickstart.md">快速上手</a> ·
  <a href="docs/user-guide/README.md">用户文档</a> ·
  <a href="docs/user-guide/built-in-plugins.md">内建插件</a> ·
  <a href="docs/user-guide/third-party-plugins.md">第三方插件</a> ·
  <a href="docs/developer-guide/README.md">开发者文档</a> ·
  <a href="docs/api-reference/README.md">API 参考</a>
</p>

<p align="center">
  <a href="https://github.com/DetourWorks/ABCFramework"><img src="https://img.shields.io/badge/Powered%20by-ABCFramework-7C3AED" alt="Powered by ABCFramework" /></a>
  <img src="https://img.shields.io/badge/platform-Windows%20x64-0078D6?logo=windows" alt="Platform" />
  <img src="https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus" alt="C++20" />
  <img src="https://img.shields.io/badge/plugin%20ABI-v1-success" alt="Plugin ABI v1" />
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-AGPL--3.0--only-blue" alt="License" /></a>
</p>

<img src="docs/images/launcher-launch-page.zh-CN.png" alt="Anomaly 启动器：启动页的注入模式" width="100%" />

<p align="center">
  <sub>Anomaly 启动器界面</sub>
</p>

</div>

---

## ⚠️ 免责声明与风险提示

> [!NOTE]
> Anomaly 是**面向研究、诊断与插件开发**的工具，不得用于作弊行为。
> 内存读写、Hook、Patch、实体扫描会读取或修改游戏进程的运行状态，可能导致游戏崩溃、数据损坏或账号封禁。
> 日志、崩溃转储、Profile 数据与诊断包**可能包含敏感信息**，发给别人前请先检查并脱敏。

> [!CAUTION]
>
> 根据[《异环》公平游戏宣言](https://yh.wanmei.com/news/gamebroad/20260202/260701.html)：
>
> 严禁使用任何第三方工具破坏游戏公平性。我们将严厉打击使用外挂、加速器、作弊软件、宏脚本等非法工具的行为，这些行为包括但不限于自动挂机、技能加速、无敌模式、瞬移、修改游戏数据等操作。一经查实，我们将视违规严重程度及违规次数，采取包括但不限于扣除违规收益、冻结游戏账号、永久封禁游戏账号等措施。
>
> **请充分了解并自行承担使用本工具可能带来的一切风险。**

## ✨ Anomaly 能做什么

- 🚀 **零侵入启动，自带更新**：默认用「注入模式」把平台挂进游戏，**不会往游戏目录里写任何文件**；习惯放进游戏目录的话，也可以切到「代理模式」。有新版本时在启动器里直接更新就行。
- 🪟 **游戏内一键开关菜单**：进游戏后按 `Insert` 呼出中/英文管理面板，插件的开关、热重载、设置都在这里搞定。
- 🔥 **Mod 热加载，不用重启游戏**：启用、替换或卸掉 Mod 立马生效；外观类直接原地刷新，实在无法原地重绑的资源也可以用「Mod 管理」里的「重新加载世界」兜底。
- 🌐 **内置第三方插件市场**：在 **Plugins > 可用** 里直接搜装社区插件，有新版在 **更新** 里升级，也支持添加自己信任的插件源。
- 🔌 **自带 49 个开箱即用的插件**：涵盖大地图标点、DPS 统计、装备配装、镜头导演与 60 帧录像、创造模式搭场景、车载无损音乐、住宅电视换片，以及各类日常和自动化小工具。所有插件默认关闭，想用哪个开哪个。
- 🧩 **开放的 C ABI 插件生态**：提供纯 C ABI v1 SDK，写插件不需要拉取本体源码，也不用担心 C++ 编译器版本冲突。

## 🚀 三步上手

> [!NOTE]
> 普通玩家**不需要自己编译代码**。到 Release 页面下载 `Anomaly-<版本号>-runtime.zip` 就行。

1. **完整解压** `Anomaly-<版本号>-runtime.zip` 到任意普通文件夹（别在压缩包里直接双击，也别只单独拷出 `AnomalyLauncher.exe`）。
2. 打开 `AnomalyLauncher.exe`，在 **启动** 页确认好官方启动器和游戏目录（直接包含 `HTGame.exe` 的文件夹），保持默认的 **注入模式**：
   - 游戏还没开 → 点 **启动并附加**。
   - 游戏已经在跑 → 点 **注入到运行中的进程**（不用重启游戏）。
3. 进游戏后按 **`Insert`** 呼出管理面板，首次使用勾选同意须知，就能在 **Plugins > 已安装** 里按需开启插件了。

更详细的步骤（含代理模式、自动更新和路径说明）见 [安装与更新](docs/user-guide/installation.md) 和 [快速上手](docs/user-guide/quickstart.md)。

## 🔌 内建插件一览

运行包自带 **49 个**常用插件（默认全部关闭），另有 **6 个**开发调试插件仅在开发者模式下显示。每个插件的详细用法请看 [内建插件指南](docs/user-guide/built-in-plugins.md)。

| 分类 | 代表插件 |
| --- | --- |
| **界面与信息** (7) | 更好的地图、NTE 战斗统计、血量显示、实体边界框 ESP、状态条、坐标显示、UI 按钮 |
| **视觉与外观** (15) | 镜头导演、相机工具、更好的动作、帧率解锁、反虚化、时间控制、换肤器 Lite、传送运镜、角色模型工作室、Mod 管理、自定义 UID 等 |
| **战斗与召唤** (7) | 召唤实验室、NPC 召唤、木桩训练、粉爪战利品显示、快捷大招、无敌模式、无限耐力 |
| **载具与场景** (6) | 创造模式、载具控制、HiFi 载具音乐、更好的电视、场景加载器、空无一人 |
| **装备与实用** (2) | 空幕管理（网页配装器）、随身商店 |
| **自动化与移动** (12) | 自动日常、自动副本、资源点全自动拾取、打怪资源点、自动捡钱包、自动钓鱼、自动出租车、自动抓娃娃、自由飞行、排球一键胜利、999夜脚本、鬼屋一键完成主线 |

<details>
<summary>展开查看全部 49 个内建插件列表</summary>

**界面与信息**

| 插件 | 一句话介绍 |
| --- | --- |
| **坐标显示** | 显示角色与相机坐标、状态和采样信息 |
| **更好的地图** | 大地图标出谕石、21 的赠礼、敌影清剿、城市违规行径，支持筛选、隐藏已完成和点击传送 |
| **实体边界框 ESP** | 给游戏里的实体画 2D/3D 框和文字标签 |
| **血量显示** | 独立显示怪物和角色的血条与具体血量，距离和样式都能调 |
| **NTE 战斗统计** | FF14 风格的 DPS 统计面板，通过随包的独立悬浮窗显示 |
| **状态条** | 液态玻璃风格性能条：FPS、1% Low、时间、CPU/内存/GPU 占用、温度与功耗 |
| **UI 按钮** | 列出当前界面上的按钮，可直接触发点击 |

**视觉与外观**

| 插件 | 一句话介绍 |
| --- | --- |
| **帧率解锁** | 解开帧率上限并记住设置，关掉后自动还原 |
| **灯光渲染距离** | 把房产、创造模式和街景灯光的可见距离调到 1～10 倍（默认 3 倍） |
| **反虚化** | 去掉角色、NPC 和路人的镜头虚化，近距离或抬头看也不会把人物藏起来 |
| **相机工具** | 调视距和 FOV、屏蔽强制转视角、自由相机，还能按自由相机位置加载远处场景 |
| **镜头导演** | 编排关键帧运镜路线（也支持 MCP 控制），拍普通运镜、延时摄影，并导出 60 帧 MP4 |
| **传送运镜** | 把远距离传送黑屏换成 GTA 风格的三段式高空切镜头 |
| **时间控制** | 自由切换并锁定本地时间和天气 |
| **角色模型缩放** | 把角色模型放大或缩小，不影响走路和碰撞 |
| **换肤器 Lite** | 换角色配饰、滑翔翼、觉醒外观、自定义车牌和当前载具外观 |
| **奶龙** | 把自己和附近 NPC 换成奶龙模型，跑远自动还原 |
| **果冻** | 让画面里的人物、车辆像果冻一样弹来弹去，强度和频率可调 |
| **更好的动作** | 调动作速度、暂停、捏关节姿势、导入 MMD 动作与镜头，还能联动 Blender |
| **角色模型工作室** | 按完整角色列表在原地刷出角色模型，支持重复召唤、待机动作和跟随 |
| **Mod 管理** | 游戏内管理 Mod 开关和分类，原地刷新外观或重新加载世界 |
| **自定义 UID** | 自定义左下角显示的 UID 文字、颜色、RGB 渐变和打字机效果，不改账号数据 |

**战斗与召唤**

| 插件 | 一句话介绍 |
| --- | --- |
| **粉爪战利品显示** | 标出粉爪大劫案的战利品和撤离点，支持按价值筛选、循环拾取和跳过入场动画 |
| **快捷大招** | 按住 `Alt+1~4` 自动切人并连按 `Q`，松手即停 |
| **召唤实验室** | 刷出怪物或角色，能改属性、设成队友或敌人，甚至分组打架 |
| **NPC 召唤** | 搜索并刷出当前世界里正在运行的 NPC 模型，用完一键清理 |
| **木桩训练** | 在面板里直接召唤并控制测试木桩 |
| **无敌模式** | 开启后保持满血并免疫伤害，关闭后恢复原状（无独立窗口） |
| **无限耐力** | 开启后自动补满移动耐力，关闭即停（无独立窗口） |

**载具与场景**

| 插件 | 一句话介绍 |
| --- | --- |
| **载具控制** | 浏览并召唤载具，调极速、扭矩、抓地力，保持陆地载具满耐久 |
| **创造模式** | 像搭积木一样摆放场景物体、交互家具和灯光，支持保存布局和分享 `.anobp` 蓝图 |
| **场景加载器** | 浏览游戏场景并直接切换入口、回大世界或开关数据层 |
| **空无一人** | 不让路人和车流刷出来，站桩 NPC 不受影响 |
| **HiFi 载具音乐** | 用本地无损音乐或网易云歌单替换车载音乐，支持 WASAPI 独占和 ASIO |
| **更好的电视** | 把家里电视换成自己的本地视频或 B 站视频，只改内存不动游戏文件 |

**装备与实用工具**

| 插件 | 一句话介绍 |
| --- | --- |
| **空幕管理** | 打开本地网页实时同步装备库存，支持装卸、单人/多人配装优化、鉴定、倒带和养成规划 |
| **随身商店** | 随时浏览、搜索、收藏各商家商品，支持选分店和批量购买 |

**自动化与移动**

| 插件 | 一句话介绍 |
| --- | --- |
| **资源点全自动拾取** | 自动收经验书、礼物、家具、食物、钱包、谕石等资源点 |
| **打怪资源点** | 逐个去打怪宝箱和异像家具材料点自动战斗并记录进度 |
| **自动副本** | 选好副本和难度后自动进本、打怪、领奖、退出，支持循环刷 |
| **自动日常** | 串联自动副本、领一咖舍收益、领每日活跃和环期奖励，随时可停 |
| **自动捡钱包** | 扫描钱包刷新点，按目标数量自动规划路线捡取 |
| **999夜脚本** | 在 999 夜赤龙古堡按设定次数循环刷怪 |
| **鬼屋一键完成主线** | 鬼屋活动主线 18 步一键走完或直达 BOSS 房，支持自动扫物资 |
| **自动钓鱼** | 自动抛竿、提竿、遛鱼，支持连钓、补买鱼饵和自动卖鱼 |
| **自动出租车** | 自动接单送客，还支持排队连刷多个角色的偶遇订单 |
| **自动抓娃娃** | 选好想要的娃娃，手动投币后自动抓取并显示结果 |
| **排球一键胜利** | 比赛里点按钮或按 `X` 直接满星赢下本局 |
| **自由飞行** | `WASD` 穿墙飞行、`Space` 上升、`Ctrl` 下降，快捷键可改 |

</details>

## 📚 文档导航

| 文档集 | 适合谁看 | 里边有什么 |
| --- | --- | --- |
| [📘 用户文档](docs/user-guide/README.md) | 玩家 / 普通用户 | 安装更新、快速上手、内建与第三方插件、Mod 管理、换肤、排障 |
| [🛠️ 开发者文档](docs/developer-guide/README.md) | 插件作者 / 贡献者 | 从源码构建、架构说明、插件开发与发布、贡献规范 |
| [📑 API 参考](docs/api-reference/README.md) | 插件作者 | 纯 C ABI v1 完整接口、服务表、Manifest 和权限说明 |

## ❓ 高频问题

> [!TIP]
> 没找到答案？去 [故障排查与 FAQ](docs/user-guide/troubleshooting.md) 看更全的排查清单。

- **按 `Insert` 没反应？** 去启动器 **设置 → 启动设置** 换一个按键，或者改 `Anomaly\anomaly.ini` 里的 `[Platform] ToggleKey`（默认 `45` 即 `Insert`）。
- **注入模式的按钮是灰的？** 代理模式开着的时候不能同时用注入模式。先去 **启动 → 代理模式** 点 **禁用** 并退出游戏。另外游戏已经在跑时要用 **注入到运行中的进程**，而不是 **启动并附加**。
- **「可用」列表里空空的？** 去 **Plugins > 第三方插件** 确认总开关和插件源都勾上了，再回 **可用** 点刷新。详见 [第三方插件](docs/user-guide/third-party-plugins.md)。
- **某些功能（坐标、ESP、传送等）变灰不可用？** 通常是游戏更新后当前 Profile 还没适配上。去 [NTE Build Profile](docs/user-guide/nte-profiles.md) 看怎么确认状态。

## 💬 社区与求助

**Discord：** [https://discord.gg/tfeh8QQ9Vy](https://discord.gg/tfeh8QQ9Vy)

新版本消息和问题解答通常最先出现在 Discord。

> [!TIP]
> 提问时顺手贴上：**Anomaly 版本**、**遇到问题的插件名**，以及 `Anomaly\anomaly-platform.log` / `Anomaly\logs\anomaly-runtime.log` 里相关的日志片段（记得先检查脱敏），通常一轮就能定位问题。

## 💻 开发者入口

从源码一键构建（Windows x64）：

```powershell
.\build.cmd
```

- [从源码构建](docs/developer-guide/building.md) — 环境准备、`build.cmd` 与发布打包
- [架构概览](docs/developer-guide/architecture.md) — 线程域、服务生命周期与 ABI 边界
- [插件开发](docs/developer-guide/plugin-development.md) — 从零写一个 C/C++ 插件
- [发布第三方插件](docs/developer-guide/plugin-distribution.md) — 打包 ZIP、接入在线插件源
- [贡献指南](docs/developer-guide/contributing.md) — 代码边界、验证方式与协作规范（详见 [`AGENTS.md`](AGENTS.md)）

想另起炉灶写独立插件？可以直接用 [Anomaly 插件模板](https://github.com/AnomalyNTE/Anomaly-Plugin-Template)，也可以参考仓库里的 [5 个独立 SDK 示例](examples/README.md)。

> [!NOTE]
> - 仅支持 **Windows x64**。
> - `anomaly-cli` 里的内存写入/改代码命令只用于自己的测试进程，不属于日常功能。

## 🧾 开源许可与支持

本项目采用 [**GNU Affero General Public License v3.0（AGPL-3.0-only）**](LICENSE) 开源，第三方组件及其许可证见 [`NOTICE`](NOTICE) 与 `third_party/licenses/`。

如果 Anomaly 对你有帮助，欢迎支持项目持续维护：

<p>
  <a href="https://afdian.com/a/bananachicken"><img height="40" style="height:40px;border:0;" src="https://pic1.afdiancdn.com/static/img/welcome/button-sponsorme.png" alt="在爱发电支持我"></a>
  <a href='https://ko-fi.com/L1F621P7S2' target='_blank'><img height='40' style='border:0;height:40px;' src='https://storage.ko-fi.com/cdn/kofi6.png?v=6' alt='Buy Me a Coffee at ko-fi.com' /></a>
</p>

## ❤️ 鸣谢

Anomaly 使用了以下优秀的开源项目（完整许可见 [`NOTICE`](NOTICE) 与 `third_party/licenses/`）：

- **核心框架**：[ABCFramework](https://github.com/DetourWorks/ABCFramework) — 跨引擎插件平台核心框架
- **界面与基础库**：[Dear ImGui](https://github.com/ocornut/imgui)、[MinHook](https://github.com/TsudaKageyu/minhook)（含 HDE32/64）、[nlohmann/json](https://github.com/nlohmann/json)、[JSON schema validator](https://github.com/pboettch/json-schema-validator)、[BLAKE3](https://github.com/BLAKE3-team/BLAKE3)、[miniz](https://github.com/richgel999/miniz)、[Noto Sans CJK](https://github.com/notofonts/noto-cjk)
- **音频解码与输出**：[miniaudio](https://github.com/mackron/miniaudio)、[RtAudio](https://github.com/thestk/rtaudio)（含 ASIO SDK）、[Monkey's Audio SDK](https://www.monkeysaudio.com/)、[dsd2pcm](https://github.com/GiangLH/dsd2pcm)
- **压缩包处理**：[libarchive](https://github.com/libarchive/libarchive)、[XZ Utils liblzma](https://github.com/tukaani-project/xz)、[zlib](https://zlib.net/)
- **灵感来源**：[Dalamud](https://github.com/goatcorp/Dalamud)
