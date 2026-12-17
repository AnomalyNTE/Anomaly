# NTE Build Profile

> [简体中文](../../user-guide/nte-profiles.md) · **English**

## What is a Profile, and why do features gray out after a game update?

Features like reading player coordinates, listing world entities, or teleporting need to know where key game data lives in memory (signatures and structure offsets). Anomaly keeps all of that in a **Build Profile** instead of hardcoding it in code or `anomaly.ini`.

After a major game update, some of those memory locations can shift. Every time Anomaly starts, it validates every symbol and layout declared in the active Profile. **Anything that fails validation safely grays out** (Feature degradation) rather than reading bad memory and crashing your game:

- Core, UI, Diagnostics, and plugins that do not depend on NTE **keep working normally**.
- Only the specific Adapter services backed by failed symbols stay `unavailable`.
- Plugins that mark those services as `optional` still load; only the affected actions are disabled.
- Mutation services (such as player teleport) have the strictest gate: engine ABI/reflection, dependent signatures, and the Game-thread check must all pass together (no unsafe Pawn-vtable fallback).

## How to check compatibility status

You can inspect the active Profile, symbol results, and Feature Matrix in two ways:

1. **In-game UI**: open **Diagnostics > Developer > NTE Compatibility**.
2. **Command line**: run the `ue` command with `anomaly-cli.exe` (see [Diagnostics CLI · `ue` command](diagnostics-cli.md#ue--profile-status-read-only)).

## Where Profiles are loaded from

Profile directories live under `Anomaly\` (configurable under [`[Profiles]`](configuration.md#profiles)). The Runtime selects **one** active Profile using this priority order:

| Directory | Priority | Source |
| --- | --- | --- |
| `profiles-local\` | Highest | Local override (placed manually by you) |
| `state\profiles\managed\` | Middle | Signed Profile delivered by an update source |
| `profiles\` | Lowest | Profile bundled with the runtime package (`profiles\nte\nte-current.json`) |

> [!IMPORTANT]
> The Runtime picks a Profile solely by game ID and source priority — it does **not** compute a game PE fingerprint or match by version string at startup. The bundled `nte-current.json` carries both `1.5` and `1.6` layout candidates and automatically picks the right one through unique signature and entry-byte validation.

## Automatic recovery across minor patches

Whenever a symbol resolves cleanly, the Runtime caches learned instruction signatures in `state/signatures/<game>/signatures.json` (and per-plugin signatures in each plugin's `signature-knowledge/signatures.json`). If a minor game patch breaks an original pattern, the Runtime automatically tries to recover using that cache and re-runs every safety validator on the recovered target; if there are multiple matches, insufficient evidence, or a validation failure, the feature stays safely degraded instead of guessing. Recovered symbols are flagged with `signatureRecovered` and `activePattern` in the CLI `ue` output. This cannot cover major function rewrites or structural changes, which still require an updated Profile.

## For developers: validating and maintaining a Profile

> [!NOTE]
> `anomaly-profile.exe` is a **source-built developer tool** and is **not** included in `Tools.zip`. Regular users do not need to run these commands.

When maintaining Profiles from source, `anomaly-profile.exe` validates JSON syntax/schema and can generate an offline PE fingerprint for documentation (`fingerprint` is for validation records only; the Runtime never calls it at startup):

```powershell
# 1. (Optional) generate an offline PE / .text diagnostic fingerprint
.\anomaly-profile.exe fingerprint C:\path\to\HTGame.exe nte

# 2. Copy a Profile from the template
Copy-Item .\Anomaly\profiles\nte\nte-build-profile.json.example `
          .\Anomaly\profiles\nte\nte-current.json

# 3. Validate after filling in verified signatures
.\anomaly-profile.exe validate .\Anomaly\profiles\nte\nte-current.json
```

When adding a new game version, keep still-supported older candidates and place differing offsets in each candidate's `values` (`layoutCandidates[].comment` is for human reference only and does not affect selection).

> [!NOTE]
> See the bundled [`profiles/nte/nte-current.json`](../../../profiles/nte/nte-current.json) for current NTE layouts, [`profiles/nte/nte-build-profile.json.example`](../../../profiles/nte/nte-build-profile.json.example) as a starting template, and [`schemas/build-profile.schema.json`](../../../schemas/build-profile.schema.json) for the full schema.

## Related

- [Configuration reference · [Profiles]](configuration.md#profiles)
- [Diagnostics CLI · `ue` command](diagnostics-cli.md#ue--profile-status-read-only)
- [Troubleshooting](troubleshooting.md)
