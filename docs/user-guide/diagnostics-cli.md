# 诊断 CLI

> **简体中文** · [English](../en/user-guide/diagnostics-cli.md)

普通用户平时**不需要**使用这个命令行工具——只有在反馈问题、被要求提供诊断信息时，跑一下 `status` 和 `ue` 两条只读命令把结果发出来就够了。

其余命令面向插件开发者和排错人员，用于通过本机命名管道直接向运行中的 Anomaly Runtime 查询信息。

## 快速上手

先在 `Anomaly\logs\anomaly-runtime.log`（或任务管理器）里找到游戏进程 PID，然后打开普通权限终端（无需管理员权限）运行：

```powershell
# 普通用户排错常用（只读）
.\anomaly-cli.exe --pid <PID> status
.\anomaly-cli.exe --pid <PID> ue

# 查看完整帮助与其他只读示例
.\anomaly-cli.exe --help
.\anomaly-cli.exe --pid <PID> modules
.\anomaly-cli.exe --pid <PID> sections .
.\anomaly-cli.exe --pid <PID> scan . .text "48 8B ?? ?? ?? ?? ?? 48 85 C0"
```

使用约定：

- `.` 代表**游戏主模块**。
- 每次调用返回一行 UTF-8 JSON；命令是否成功以 JSON 中的 `ok` 字段为准。
- 参数会以单个空格拼接发送，因此 `scan . .text 48 8B ?? 48 85 C0` 既可加引号也可分开传；参数不得包含换行，整条请求不超过 `64 KiB`。
- `snapshot [filename]` 会将快照写到 `Anomaly` 目录（文件名中的目录部分会被自动剥离）。
- `anomaly-cli.exe` 固定连接当前用户私有的 `\\.\pipe\LOCAL\Anomaly-<PID>`（中完整性标签，普通终端即可访问）。如果你修改了 `anomaly.ini` 中的 `[Analyzer] PipePrefix`，CLI 将无法直接连接。

## 帮助与退出码

`--help`、`-h`、`/?` 与 `help` 会把完整语法写到标准输出并以 `0` 退出；参数非法时帮助输出到标准错误，标准输出保持为空。

| 退出码 | 含义 |
| --- | --- |
| `0` | Runtime 已响应；具体结果看 JSON 中的 `ok` 字段 |
| `2` | 客户端用法错误：`--pid` 缺失或非法、参数无法编码、请求超过 `64 KiB` |
| `3` | 连接失败：`2` 表示该 PID 没有管道，`5` 表示拒绝访问，`231` 表示所有管道实例正忙（同时会打印管道名和排查提示） |
| `4` | 管道读取模式配置失败，或请求写入失败 |
| `5` | 响应读取失败，或标准输出写入失败 |

## 命令参考

参数格式速查：

- `<address>`：`0x` 十六进制或十进制（如 `0x147e40ba0`）；大小与偏移共用同一解析器（`0x10` 等价于 `16`）。
- `<section>`：PE 节区名，例如 `.text`。
- `<pattern>`：十六进制字节序列；`??` 整字节通配，`4?` 固定高半字节，`?F` 固定低半字节。
- `<hex bytes>`：空格分隔的十六进制字节（如 `90 90` 或 `E9 1B 00 00 00`），最多 `4096` 字节。
- `<protection>`：`r`、`rw`、`x`、`rx`、`rwx`，或数字形式的 `PAGE_*` 值。

### 状态与枚举（只读）

| 命令 | 说明 |
| --- | --- |
| `ping` | 返回服务 PID |
| `status` | PID、Runtime 根目录、平台模式与 Runtime 诊断摘要 |
| `modules` | 已加载模块、路径、基址与映像大小 |
| `sections <module\|.>` | PE 节区、基址、大小与 RWX 属性 |
| `regions <module\|.>` | 内存区域状态、保护属性与类型 |
| `help` | 当前 Runtime 支持的命令列表 |

### 扫描与交叉引用（只读）

| 命令 | 说明 |
| --- | --- |
| `scan <module\|.> <section> <pattern>` | 扫描内存中匹配的签名地址（支持 `??`、`4?`、`?F` 通配） |
| `xrefs <module\|.> <target>` | 查找指向 `target` 地址的交叉引用 |

### UE / Profile 状态（只读）

| 命令 | 说明 |
| --- | --- |
| `ue` | 活动 Profile、符号解析结果与 Feature Matrix |
| `ue actors <filter\|*> [limit] [cursor]` | 相关 UE5 Feature 可用时，分页查询 Actor 名称、类别与 Outer |
| `ue objects <filter\|*> [limit] [cursor]` | 相关 UE5 Feature 可用时，分页查询对象名称、类别与 Outer |
| `ue functions <filter\|*> [limit] [cursor]` | 相关 UE5 Feature 可用时，分页查询 UFunction 名称、Owner 与参数元数据 |
| `ue fname <id>` | 将 FName ID 解析为文本 |
| `ue ftext <address>` | 读取指定地址上的 FText 显示字符串 |
| `ue combat` | 战斗桥接状态 |
| `ue buffs` | Buff 快照 |

`<filter>` 为名称或类别子串，`*` 表示不筛选；`limit` 与 `cursor` 用于分页，下一页游标由上一次结果返回。

### 内存读取（只读）

| 命令 | 说明 |
| --- | --- |
| `read <address> <size>` | 读取最多 `1048576` 字节，返回原始字节与解码值 |
| `chain <base> [offset ...]` | 逐级解引用并加偏移（最多 64 级），返回最终地址 |
| `ptr <address>` | 读取一个指针值 |
| `f32 <address> [count]` | 读取 32 位浮点（`count` 默认 `3`） |
| `f64 <address> [count]` | 读取 64 位浮点（`count` 默认 `3`） |
| `rip <instruction> <disp_offset> <instruction_size>` | 计算 RIP 相对指令目标地址，可读时附带该处指针 |
| `snapshot [filename]` | 写入 JSON 快照到 `Anomaly` 目录 |

### 内存修改（危险，仅限调试）

| 命令 | 说明 |
| --- | --- |
| `write <address> <hex bytes>` | 写入已有可写内存页并返回原字节 |
| `patch <address> <hex bytes>` | 临时切为 RWX、写入、刷新指令缓存后恢复原保护 |
| `protect <address> <size> <r\|rw\|x\|rx\|rwx>` | 修改页面保护属性并返回旧保护值 |
| `alloc <size> [protection]` | 在目标进程分配虚拟内存（最大 `268435456` 字节，默认 `rw`） |
| `free <address>` | 释放由 `alloc` 分配的区域 |

> [!TIP]
> `anomaly-cli.exe --help` 输出与本页一致的语法与退出码；实际可用命令以运行中 Runtime 返回的 `help` 为准。

## 进阶：直接调用 JSON 协议

如果你自行编写管道客户端，可以直接发送版本化 JSON 请求（`anomaly-cli.exe` 本身走的是上面的单行文本接口）：

```json
{"protocol":"anomaly.diagnostics","version":1,"type":"request","id":"status-1","command":"status"}
```

响应包含 `protocol`、`version`、`type`、`id` 与 `ok`；成功数据放在 `result`，错误放在带稳定 `code` / `message` 的 `error` 中。`status` 返回的 Runtime 字段包含服务、插件和资源诊断信息，具体字段以当前版本输出为准。

> [!NOTE]
> 该命名管道协议仅用于**诊断**，不是插件间通信通道；插件间通信请使用 [`anomaly.ipc`](../api-reference/ipc.md)。

## 相关

- [NTE Build Profile](nte-profiles.md) — `ue` 命令依赖活动 Profile
- [故障排查](troubleshooting.md) — 连接不上管道或命令报错时查阅
