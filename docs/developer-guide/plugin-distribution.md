# 发布第三方插件

> **简体中文** · [English](../en/developer-guide/plugin-distribution.md)

本页紧接[插件开发](plugin-development.md)：当插件已经能够正常编译和运行，接下来如何把它发布到 Anomaly 的 **Plugins > 可用** 页面。

在线分发涉及发布端与使用端两份 JSON：

```text
发布端
  pluginmaster.json                 插件索引，列出版本与 ZIP 下载地址
  插件 ZIP                           包含 manifest.json、plugin.dll 与资源
  图标                              可选，供 IconUrl 直接访问

使用端
  Anomaly\plugin-repositories.json  记录一个或多个 pluginmaster.json 地址
```

发布者托管 `pluginmaster.json`；用户在界面里添加它的 URL 后，Runtime 会把地址写入 `plugin-repositories.json`。插件列表、ZIP 与图标全部通过 HTTPS 分发——它们不走 Profile 使用的 `repository.json` 签名索引，也不需要打成 `.anomaly-package`。

## 1. 先在本地把包测通

假设 CMake 已将目录包输出到 `build\package\MyPlugin`：

```powershell
anomaly-plugin validate .\build\package\MyPlugin
anomaly-plugin pack .\build\package\MyPlugin --output .\dist\packed
anomaly-test-host --plugin .\dist\packed\example.my-plugin --reload 10 --ticks 60
```

> [!NOTE]
> `anomaly-plugin` 和 `anomaly-test-host` 是**从 Anomaly 仓库源码按需构建的开发工具**，不包含在发布的 `Tools.zip` 中（详见[从源码构建 · Tools 包与源码开发工具](building.md#tools-包与源码开发工具)）。

`anomaly-plugin pack` 会按 Manifest ID 生成目录并写入 `package.sha256`。它产出的是目录包，还不是可供在线下载的 ZIP。具体构建与 TestHost 用法见[插件开发 · 本地开发循环](plugin-development.md#8-本地开发循环)。

## 2. 打包下载 ZIP

压缩的是包目录**里面的内容**，不要把最外层文件夹套进去：

```powershell
$Packed = '.\dist\packed\example.my-plugin'
$Zip = '.\dist\example.my-plugin-1.2.0.zip'
Compress-Archive -Path "$Packed\*" -DestinationPath $Zip -Force
```

打开 ZIP 后，根目录必须直接看到以下结构：

```text
manifest.json
plugin.dll
package.sha256
assets\               可选
locales\              可选
profile\              可选
其他 native DLL       可选
```

如果多套了一层目录，安装器会直接拒绝（因为 `manifest.json` 不在 ZIP 根目录）：

```text
example.my-plugin\    ← 错误：不能多套这层目录
  manifest.json
  plugin.dll
```

发布前最后核对一次 `manifest.json`：
- `id` 是稳定的点分小写 ID，后续版本切勿修改。
- `version` 是合法 SemVer，与本次发布版本一致。
- `games` 包含 `nte`，`api.major` 与目标 Runtime 一致。
- `entry` 指向 ZIP 内实际存在的 DLL。
- `license`、依赖、服务与 capability 填写完整。

## 3. 编写 pluginmaster.json

`pluginmaster.json` 的根节点必须是 JSON 数组，每个插件 ID 通常只放最新一条记录：

```json
[
  {
    "Name": "My Plugin",
    "InternalName": "example.my-plugin",
    "Version": "1.2.0",
    "Author": "Example Author",
    "Punchline": "在游戏内显示一项实用信息",
    "Description": "说明插件解决什么问题、怎么使用以及已知限制",
    "Games": ["nte"],
    "ApiMajor": 1,
    "Tags": ["ui", "utility"],
    "RepoUrl": "https://github.com/example/my-plugin",
    "IconUrl": "https://example.com/my-plugin/icon.png",
    "DownloadLinkInstall": "https://github.com/example/my-plugin/releases/download/v1.2.0/example.my-plugin-1.2.0.zip",
    "DownloadLinkUpdate": "https://github.com/example/my-plugin/releases/download/v1.2.0/example.my-plugin-1.2.0.zip",
    "AcceptsFeedback": true
  }
]
```

字段名区分大小写，不允许注释或尾随逗号。同一索引收录多个插件时，直接往数组里追加对象，不要在外面套 `plugins` 等包装键。可参考 [Anomaly 插件模板的 `pluginmaster.json`](https://raw.githubusercontent.com/AnomalyNTE/Anomaly-Plugin-Template/main/pluginmaster.json) 查看可直接被 Runtime 读取的线上示例。

### 必填字段

| 字段 | 要求 |
| --- | --- |
| `Name` | 展示给用户的插件名，不能为空 |
| `InternalName` | 必须与 `manifest.json` 的 `id` 完全一致 |
| `Version` | 必须与 `manifest.json` 的 `version` 完全一致，且为合法 SemVer |
| `DownloadLinkInstall` | 可直接下载 ZIP 的 HTTPS 地址 |

### 建议字段

| 字段 | 用途 |
| --- | --- |
| `Author` | 作者或维护者 |
| `Punchline` | 列表里的一句话简介，直说用途 |
| `Description` | 完整功能、用法与已知限制 |
| `Games` | 当前应为 `["nte"]`，用于在下载前判断兼容性 |
| `ApiMajor` | 当前为 `1`，用于在下载前判断兼容性 |
| `Tags` | 分类短标签 |
| `RepoUrl` | 源码、Issue 或项目主页 |
| `IconUrl` | 插件图标的 HTTPS 直链 |
| `AcceptsFeedback` | 是否接受用户反馈 |

解析器也兼容 `DownloadLinkUpdate`。目前安装和更新都使用 `DownloadLinkInstall`，因此可省略或与 `DownloadLinkInstall` 保持一致。

缺必填字段的单条记录会被跳过；若整个文件不是合法 JSON 数组，该插件源会刷新失败。完整字段合同以 [`include/anomaly/plugin_list.hpp`](../../include/anomaly/plugin_list.hpp) 为准。

### 与 manifest.json 的对应关系

身份、版本和 API 主版本会在安装时强校验，游戏兼容范围也应保持同步：

| `pluginmaster.json` | `manifest.json` / 发布产物 | 要求 |
| --- | --- | --- |
| `InternalName` | `id` | 必须完全一致 |
| `Version` | `version` | 必须完全一致，使用 SemVer |
| `Games` | `games` | 两处都应包含目标游戏（当前为 `nte`） |
| `ApiMajor` | `api.major` | 应完全一致，并与目标 Runtime 的 Plugin API 主版本匹配 |
| `DownloadLinkInstall` | 发布的 ZIP | 必须是直接返回该版本 ZIP 的 HTTPS URL |

`Name`、`Author` 和简介字段仅用于在线目录展示；安装后以包内 `manifest.json` 为准。发新版时至少同步更新 Manifest 的 `version`、索引的 `Version` 和 ZIP 下载链接。

## 4. 托管在线插件源

索引可以放在 GitHub 仓库、GitHub Pages 或任意返回直链文件的 HTTPS 静态站点。以 GitHub 为例，推荐如下分工：

```text
example/anomaly-plugins
  pluginmaster.json       提交到默认分支，URL 长期稳定
  assets/my-plugin.png    可选图标

example/my-plugin
  Releases/v1.2.0
    example.my-plugin-1.2.0.zip
```

URL 必须使用原始内容或直接下载链接：

| 用途 | URL 示例 |
| --- | --- |
| 插件源 | `https://raw.githubusercontent.com/example/anomaly-plugins/main/pluginmaster.json` |
| 图标 | `https://raw.githubusercontent.com/example/anomaly-plugins/main/assets/my-plugin.png` |
| 插件 ZIP | `https://github.com/example/my-plugin/releases/download/v1.2.0/example.my-plugin-1.2.0.zip` |
| 项目主页 | `https://github.com/example/my-plugin` |

不要把 `https://github.com/example/anomaly-plugins/blob/main/pluginmaster.json` 当作插件源——那是返回 HTML 的网页，不是原始 JSON。ZIP 同样要用 Release asset 下载地址，不能填 Release 详情页。

上传后从公网 URL 实测拉取，确认索引可解析、目标条目存在且下载结果是有效 ZIP：

```powershell
$IndexUrl = 'https://raw.githubusercontent.com/example/anomaly-plugins/main/pluginmaster.json'
$PluginId = 'example.my-plugin'

$Entries = @(Invoke-RestMethod -Uri $IndexUrl)
$Entry = $Entries | Where-Object { $_.InternalName -eq $PluginId }
if ($null -eq $Entry) { throw "plugin is missing from the online index: $PluginId" }

Invoke-WebRequest -Uri $Entry.DownloadLinkInstall -OutFile .\dist\online-package.zip
Expand-Archive .\dist\online-package.zip .\dist\online-package -Force
Test-Path .\dist\online-package\manifest.json
```

最后一行必须返回 `True`。再对解压目录执行 `anomaly-plugin validate`，可一次性排查 Manifest 与包结构问题。

## 5. 在 Runtime 中配置插件源

用户侧推荐在 **Plugins > 第三方插件** 点击“添加插件源”，填入 `pluginmaster.json` 的 HTTPS 地址并应用。Runtime 会生成等价的 `Anomaly\plugin-repositories.json`：

```json
{
  "schemaVersion": 1,
  "enabled": true,
  "allowInsecureSources": false,
  "repositories": [
    {
      "url": "https://raw.githubusercontent.com/example/anomaly-plugins/main/pluginmaster.json",
      "enabled": true
    }
  ]
}
```

| 字段 | 含义 |
| --- | --- |
| `schemaVersion` | 固定为 `1` |
| `enabled` | 第三方插件功能总开关；为 `false` 时不刷新任何源 |
| `allowInsecureSources` | 公开分发保持 `false`；仅本地 `file://` 测试时临时设为 `true` |
| `repositories` | 插件源列表，每项包含索引 URL 与独立启用开关 |
| `repositories[].url` | `pluginmaster.json` 的 HTTPS 直链 |
| `repositories[].enabled` | 是否刷新该插件源 |

多个源只需在 `repositories` 中追加对象。应用后切回 **Plugins > 可用** 刷新即可；无需把 `pluginmaster.json` 复制到 Runtime 目录，也不要把插件源写进 `repository.json`。

## 6. 发布新版本的推荐顺序

1. 升级 `manifest.json` 版本号并构建 Release 包。
2. 运行 `anomaly-plugin validate` 和 `anomaly-test-host`。
3. 生成 ZIP 并核对根目录结构。
4. 将 ZIP 上传到不可变的版本地址（如 GitHub Release asset）。
5. 用浏览器重新下载一次，确认返回的是 ZIP 而不是登录页或 HTML 错误页。
6. 最后更新 `pluginmaster.json` 的版本号与下载地址。

先传 ZIP、最后改索引，可避免用户在文件尚未就绪时刷到新版本。切勿覆盖旧版本 URL——不可变链接更便于排障，也让用户明确自己装的是哪一版。

## 7. 本地测试插件源（`file://`）

`file://` 仅用于受控本地测试。先退出游戏，再临时修改 `Anomaly\plugin-repositories.json`：

```json
{
  "schemaVersion": 1,
  "enabled": true,
  "allowInsecureSources": true,
  "repositories": [
    {
      "url": "file:///C:/work/my-plugin/repository/pluginmaster.json",
      "enabled": true
    }
  ]
}
```

本地 `pluginmaster.json` 里的 `DownloadLinkInstall` 同样可用 `file:///C:/.../plugin.zip`。重启 Runtime 后在 **Plugins > 可用** 刷新，完整验证安装、启用、更新和卸载。测完务必把 `allowInsecureSources` 改回 `false`；公开分发必须全部走 HTTPS。

## 8. 安装器会检查什么

用户点击安装后，Runtime 依次执行：

1. 下载 ZIP，并限制压缩包与解压后的体积上限。
2. 拒绝绝对路径、`..` 路径穿越、大小写重复条目等危险路径。
3. 解析 ZIP 根目录的 `manifest.json`。
4. 核对插件 ID、版本、目标游戏与 Plugin API。
5. 确认入口 DLL 存在于包内。
6. 通过 staging 与备份目录替换旧版本；失败时自动保留原安装。

这些属于格式与一致性校验，不是代码安全审计。平面 `pluginmaster.json` 源目前没有发布者签名，也不会校验 `package.sha256`。发布者应保护源仓库权限、使用不可变 Release 资源，并公开源码与更新说明，方便用户核验来源。

## 常见发布问题

| 现象 | 先查什么 |
| --- | --- |
| 插件没出现在“可用”列表 | `pluginmaster.json` 是否为数组；四个必填字段是否齐全；ID 和版本格式是否合法 |
| 整个插件源刷新失败 | URL 是否直接返回 JSON（而非 GitHub `blob` 页、登录页或 404 HTML）；JSON 是否含注释、尾随逗号或错误层级 |
| 插件显示不兼容 | `Games`、`ApiMajor` 是否与 Manifest 及目标 Runtime 匹配 |
| 下载后安装失败 | `DownloadLinkInstall` 是否直接返回 ZIP；ZIP 根目录是否直接包含 `manifest.json`；ID、版本和入口 DLL 是否一致 |
| 新版本没出现在“更新” | 新 `Version` 是否严格高于已安装版本；索引和 Manifest 是否同步更新 |
| 本地 `file://` 被拒绝 | 是否开启了 `allowInsecureSources`；索引与 ZIP 是否都写成完整 `file:///` URI |

## 相关文档

- [插件开发](plugin-development.md)
- [Manifest 与 capability](../api-reference/manifest-and-capabilities.md)
- [第三方插件用户指南](../user-guide/third-party-plugins.md)
- [配置参考](../user-guide/configuration.md)
