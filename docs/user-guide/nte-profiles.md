# NTE Build Profile

> **简体中文** · [English](../en/user-guide/nte-profiles.md)

## Profile 是什么？为什么游戏更新后部分功能会变灰？

像读取玩家坐标、扫描场景实体、传送这类功能，都需要知道游戏内存里关键数据的“门牌号”（签名与结构偏移）。Anomaly 把这些门牌号统一存放在 **Build Profile** 里，而不写死在代码或 `anomaly.ini` 中。

游戏每次大更新后，内存里的部分门牌号可能会变化。Anomaly 在启动时会逐项核对 Profile 里的每个符号和结构；**核对失败的功能会自动变灰并安全停用**（称为 Feature 降级），而不会强行读写错误内存导致崩溃：

- Core、主界面、诊断工具，以及不依赖 NTE 数据的插件**照常运行**。
- 只有受失效符号影响的具体 Feature 会保持 `unavailable`。
- 将这些服务声明为 `optional` 的插件依然能正常加载，只是对应按钮或子功能暂时不可用。
- 修改类服务（如玩家传送）要求最严格，必须同时通过引擎 ABI / 反射、依赖签名与 Game-thread 校验才会启用（禁止不安全的 Pawn 虚表回退）。

## 如何查看当前兼容状态

有两种方式可以一眼看清当前用了哪份 Profile、哪些符号通过了、哪些功能可用：

1. **游戏内界面**：打开 **Diagnostics > Developer > NTE Compatibility**，直接查看活动 Profile、符号解析结果和 Feature Matrix。
2. **命令行**：运行诊断工具的 `ue` 命令（详见 [诊断 CLI · `ue` 命令](diagnostics-cli.md#ue--profile-状态只读)）。

## Profile 从哪里加载

Profile 目录位于 `Anomaly\` 下（路径可在 [`[Profiles]` 配置](configuration.md#profiles) 中调整），Runtime 按以下优先级选择**唯一一份**活动 Profile：

| 目录 | 优先级 | 来源 |
| --- | --- | --- |
| `profiles-local\` | 最高 | 本地手动覆盖 |
| `state\profiles\managed\` | 中 | 签名更新源下发的 Profile |
| `profiles\` | 最低 | 运行包自带（当前为 `profiles\nte\nte-current.json`） |

> [!IMPORTANT]
> Runtime 只按游戏 ID 和上述来源优先级选定 Profile，启动时**不会**计算游戏 EXE 的 PE fingerprint，也不会按版本号强行匹配。当前随包附带的 `nte-current.json` 同时包含 `1.5` 与 `1.6` 候选布局，启动时通过唯一签名与入口校验自动选出匹配当前游戏的布局。

## 小更新时的自动恢复

在正常启动、符号校验通过后，Runtime 会自动把已验证的指令特征缓存到 `state/signatures/<game>/signatures.json`（插件签名则各自缓存在对应插件 state 目录的 `signature-knowledge/signatures.json`）。当游戏发布小补丁导致原签名失效时，Runtime 会先尝试用这份缓存自动重新定位，并对恢复出的结果重新执行全部安全校验；若出现多匹配、证据不足或校验不通过，功能会保守地保持降级而绝不盲目猜测。恢复命中的符号会在 CLI `ue` 输出中标记 `signatureRecovered` 和 `activePattern`。这一机制无法覆盖函数被大幅重写或结构大幅变动的情况，遇到大版本更新仍需更新 Profile。

## 开发者：校验与维护 Profile

> [!NOTE]
> `anomaly-profile.exe` 是**源码构建的开发者工具**，不包含在面向普通用户的 `Tools.zip` 发布包中。普通用户不需要运行以下命令。

开发者维护新版本 Profile 时，可用源码构建出的 `anomaly-profile.exe` 离线记录验证指纹或校验 JSON 格式（`fingerprint` 仅用于归档验证记录，Runtime 启动时不会调用它）：

```powershell
# 1.（可选）离线生成 PE / .text 诊断指纹
.\anomaly-profile.exe fingerprint C:\path\to\HTGame.exe nte

# 2. 从模板复制一份 Profile
Copy-Item .\Anomaly\profiles\nte\nte-build-profile.json.example `
          .\Anomaly\profiles\nte\nte-current.json

# 3. 填入经过验证的签名后校验格式
.\anomaly-profile.exe validate .\Anomaly\profiles\nte\nte-current.json
```

新增游戏版本候选时请保留仍受支持的旧版候选，把差异字段写入对应候选的 `values`（`layoutCandidates[].comment` 仅作人工备注，不参与选择）。

> [!NOTE]
> 当前 NTE 布局见随包提供的 [`profiles/nte/nte-current.json`](../../profiles/nte/nte-current.json)，模板见 [`profiles/nte/nte-build-profile.json.example`](../../profiles/nte/nte-build-profile.json.example)，完整 Schema 见 [`schemas/build-profile.schema.json`](../../schemas/build-profile.schema.json)。

## 相关

- [配置参考 · [Profiles]](configuration.md#profiles)
- [诊断 CLI · `ue` 命令](diagnostics-cli.md#ue--profile-状态只读)
- [故障排查](troubleshooting.md)
