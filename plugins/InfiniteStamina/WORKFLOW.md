# 无限耐力单插件工作流（NTE / Anomaly）

版本：1.4.3  
插件 id：`nekoniko.infinite-stamina`  
插件名：`无限耐力`  
开关文案：`真红常驻升腾之焰和无限冲刺`（默认关闭 `always_on=false`、`ui_check=0`）

## v1.4.3 安全优化（默认 OFF 保持不变）

- 防悬空与对象校验：`Refill` 在 `!controller.id`、`!params.result`、`!state` 时清 `eff_count=0 / eff_pawn=0 / eff_state=0` 并调用 `hud_hook::SetWidget(0)`；`eff_addrs` 附带 `eff_owner`/`eff_cls` 类校验并在切换 Pawn/State 时安全还原；`c.hud_set_vis` 调用失败时清空重查；`hud_lookup_failed` 不阻断 `hud_hook::SetWidget` 更新并支持 2s 退避重试。
- `HideStrengthBar` 节流：Widget 仍每 tick 重新反射获取、`0x9DFC0B0` hook 保持不变；Widget 已 Collapsed 且 hook 已安装时按 `hud_last_ms` 300ms 巡检，`hud_vis_off == 0` 时同样 300ms 节流避免逐帧 invoke `SetVisibility`。
- 初始化与判空：`Refill` 使用 `GetPawnParams params{};` 值初始化；`EffOffsetOnClass`/`AddEffAttr`/`ResolveEfficiency` 补齐 `cls`/`attr` 判空。
- UI 同步与日志清理：保持默认关闭 `always_on{false}` / `ui_check=0`，移除 `ui_synced` 改为每帧 `acquire` 读取 `always_on`、勾选变化 `release` 写回；成功路径日志改为 `INFO`（`site mismatch` / 未解析 / `SetVisibility not found` 保持 `WARNING`），移除确认死字段（`notify_strength`/`refill_reported`/`jog_since_ms`/`hud_chain_logged`/`ui_synced`）。

## 功能

- ON：真红常驻升腾之焰形态；Shift 冲刺无限；Ctrl 慢走 90 / 普通跑 700；形态内跳跃 4300、退出恢复 3698。
- OFF（默认）：完全原生玩法；原生冲刺可正常进入/保持升腾之焰；慢走/跑步/跳跃使用游戏原生逻辑。
- 基础无限耐力始终启用（不依赖开关）：`HTPlayerState.StrengthCurrent` 保持 200，不触发 HUD OnRep。

## 构建

```powershell
$envs=[Environment]::GetEnvironmentVariables()
foreach($k in @($envs.Keys | Where-Object { $_ -match 'proxy' })){ [Environment]::SetEnvironmentVariable($k,$null) }
$b='D:\逆向工程\Anomaly\.build\windows-vs2022'
cmake --build $b --config RelWithDebInfo --target anomaly_builtin_infinite_stamina -- /m /nologo
# 产物: $b\bin\RelWithDebInfo\builtin-plugins\InfiniteStamina\plugin.dll
```

## 部署

- 运行目录：`E:\Anomaly\Anomaly\plugins\InfiniteStamina\{plugin.dll,manifest.json,locales\zh-CN.json,profile\compatibility.profile.json}`
- `plugin-enablement.json`：`nekoniko.infinite-stamina=true`；旧 `anomaly.infinite-stamina` 与 `nekoniko.infinite-stamina-b` 均为 false。
- 热重载：覆盖 `plugin.dll` 后在 `E:\Anomaly\Anomaly\plugins` 创建 `.infstam-refresh-<guid>.tmp`，等 1 秒删除。
- 源码/交付镜像：`D:\逆向工程\.source code\无限耐力`（plugin.cpp/manifest.json/locales/profile/plugin.dll/WORKFLOW.md）。

## 无限耐力数据层（保留）

1. `ResolveEfficiency/AddEffAttr/LockEfficiency`：通过 Pawn/PlayerState 引用反射找到所有 AttributeSet（`AbilityAttributeSet`、`CharacterAttribute`、`DefaultMovementAttributeSet`、`FirstJumpMovementAttributeSet`、`SecondJumpMovementAttributeSet`、`HTAbilitySystemComponent.SpawnedAttributes[]`），锁 `StrengthUseEfficiency`（`UGameplayAttributeSet+0x980`）的 BaseValue +8 / CurrentValue +C 为 0；按 `attr+off` 去重；切人/重载重新解析；Stop 恢复原值。
2. `ApplyNoDrainPatch`：`AHTPlayerState::ModifyStrength` 的 RVA `0x85DD5F6`：`0F 84 30 01 00 00` → `90 E9 30 01 00 00`，跳过 `0x85DD5FF` 写 `StrengthCurrent(+0x2734)` 和 `OnRep_StrengthCurrent(0x85DA350)`；16 字节校验由 SEH 保护；热重载已有补丁则接管，Stop 还原原 6 字节。
3. `Refill`：`fabs(current - maximum) > 0.001f` 时写 `StrengthCurrent=maximum`，不调用 OnRep；每 tick 重新反射读取 `PlayerState`。

## HUD 耐力条隐藏（v1.4.1+）

- 定位链：`Pawn.Controller → StrengthBarWidgetComponent → Widget`（`UHTUI_StrengthBar`），每 tick 重新取对象。
- 事件拦截：`ShowStrengthBar` RVA `0x9DFC0B0`，入口 16 字节校验 `40 53 48 83 EC 50 80 B9 C8 0F 00 00 00 48 8B D9`，改 14 字节绝对跳转 + 2 NOP，蹦床保留给其他控件；只对本机控件直接 return。
- 兜底：`Widget.Visibility != Collapsed` 时调用 `/Script/UMG.Widget.SetVisibility(1)`（Collapsed）。
- 禁止：不要改 `0x9DD2FE0/0x9DDE7C0` 入口为 ret（会导致 EXCEPTION_ACCESS_VIOLATION 0x30）。

## 真红 OFF 修复

- `s_off_clean_until = now + 1500ms`：仅在离开形态/ON 后 1.5s 内清理残留 `cm+648=700 / gait=2`，之后不干预 OFF 原生速度。
- `s_off_exit_until = now + 1500ms` + `g_preserved/g_orphans`：仅 ON→OFF 过渡期间调用 `ExitByTags()`，之后 OFF 原生冲刺可正常进入/保持 `state274=2` 升腾之焰。

## 验证

```powershell
Get-Content 'E:\Anomaly\Anomaly\logs\anomaly-runtime.jsonl' -Tail 40 | Select-String '1.4.3|no-drain|eff lock|HUD show hook|STAM|FLOW'
Get-Content 'C:\godmode_pr\shinku_patch.log' -Tail 30
Get-Content 'C:\godmode_pr\shinku_native_flow.log' -Tail 20
```

- 启动：`loaded ABI v1 无限耐力 1.4.3`；`no-drain patch applied at 85DD5F6`；`eff lock resolved: 1 attr set(s)`；`HUD show hook installed at 9DFC0B0`；默认日志 `always=0` / `MODE hold=0 always=0`。
- 数据：`STAM str=200.0/200.0`、`FLOW str=200.0/200.0 mode=OFF`；`hud_blocked` 随冲刺增长。
- 关闭插件：`no-drain patch restored at 85DD5F6`、`eff lock` 原值恢复、HUD hook 16 字节还原。

## 备份/回滚

- `D:\逆向工程\.source code\无限耐力_backup_v1.3.3`（合并前稳定版）
- `D:\逆向工程\.source code\无限耐力_backup_v1.4.0`（HUD 轮询版）
- `D:\逆向工程\.source code\无限耐力_backup_v1.4.1`（HUD Show hook 版）
- `D:\逆向工程\.source code\无限耐力_backup_v1.4.2`（v1.4.2 备份）
