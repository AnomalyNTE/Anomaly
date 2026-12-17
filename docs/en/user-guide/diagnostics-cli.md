# Diagnostics CLI

> [简体中文](../../user-guide/diagnostics-cli.md) · **English**

Most users **never** need this command-line tool — if someone asks you for diagnostic info when troubleshooting a bug, you only ever need to run `status` and `ue` and share the output.

The rest of the commands are for plugin developers and advanced debugging over Anomaly's local named pipe.

## Quick start

Find the game process PID in `Anomaly\logs\anomaly-runtime.log` (or Task Manager), then run from a regular terminal (no administrator rights needed):

```powershell
# Everyday troubleshooting (read-only)
.\anomaly-cli.exe --pid <PID> status
.\anomaly-cli.exe --pid <PID> ue

# Full help and other read-only examples
.\anomaly-cli.exe --help
.\anomaly-cli.exe --pid <PID> modules
.\anomaly-cli.exe --pid <PID> sections .
.\anomaly-cli.exe --pid <PID> scan . .text "48 8B ?? ?? ?? ?? ?? 48 85 C0"
```

Conventions:

- `.` means the **game main module**.
- Every call prints one line of UTF-8 JSON; check its `ok` field to see whether the command succeeded.
- Arguments are joined with single spaces before sending, so `scan . .text 48 8B ?? 48 85 C0` works quoted or split. Arguments cannot contain line breaks, and a single request cannot exceed `64 KiB`.
- `snapshot [filename]` writes into the `Anomaly` directory (any folder prefix in `filename` is stripped).
- `anomaly-cli.exe` always connects to the current-user-only pipe `\\.\pipe\LOCAL\Anomaly-<PID>` (medium integrity, so a normal console works). If you changed `[Analyzer] PipePrefix` in `anomaly.ini`, the CLI cannot connect directly.

## Help and exit codes

`--help`, `-h`, `/?`, and `help` print full usage to stdout and exit with `0`. Invalid arguments print help to stderr and leave stdout empty.

| Exit code | Meaning |
| --- | --- |
| `0` | Runtime answered; check the JSON `ok` field for command outcome |
| `2` | Client usage error: missing/malformed `--pid`, unencodable argument, or request over `64 KiB` |
| `3` | Connection failed: `2` = no pipe for that PID, `5` = access denied, `231` = all pipe instances busy (also prints the pipe name and a hint) |
| `4` | Failed to configure pipe read mode or write the request |
| `5` | Failed to read the response or write stdout |

## Command reference

Argument syntax:

- `<address>`: `0x`-prefixed hex or decimal (e.g. `0x147e40ba0`). Sizes and offsets use the same parser (`0x10` equals `16`).
- `<section>`: PE section name, e.g. `.text`.
- `<pattern>`: hex bytes; `??` matches any byte, `4?` fixes the high nibble, `?F` fixes the low nibble.
- `<hex bytes>`: space-separated hex bytes (e.g. `90 90` or `E9 1B 00 00 00`), up to `4096` bytes.
- `<protection>`: `r`, `rw`, `x`, `rx`, `rwx`, or a numeric `PAGE_*` value.

### Status and enumeration (read-only)

| Command | Result |
| --- | --- |
| `ping` | Service PID |
| `status` | PID, Runtime root directory, platform mode, and Runtime diagnostics summary |
| `modules` | Loaded modules, paths, base addresses, and image sizes |
| `sections <module\|.>` | PE sections, base addresses, sizes, and RWX flags |
| `regions <module\|.>` | Memory region state, protection, and type |
| `help` | Command list supported by the running Runtime |

### Scanning and cross-references (read-only)

| Command | Result |
| --- | --- |
| `scan <module\|.> <section> <pattern>` | Signature hit addresses in memory (`pattern` supports `??`, `4?`, and `?F` wildcards) |
| `xrefs <module\|.> <target>` | Cross-references pointing to `target` |

### UE / Profile status (read-only)

| Command | Result |
| --- | --- |
| `ue` | Active Profile, symbol resolution results, and Feature Matrix |
| `ue actors <filter\|*> [limit] [cursor]` | Paged read-only query of Actor names, classes, and Outers (when UE5 Feature is available) |
| `ue objects <filter\|*> [limit] [cursor]` | Paged read-only query of object names, classes, and Outers (when UE5 Feature is available) |
| `ue functions <filter\|*> [limit] [cursor]` | Paged read-only query of UFunction names, Owners, and parameter metadata (when UE5 Feature is available) |
| `ue fname <id>` | Resolves an FName ID to text |
| `ue ftext <address>` | Reads the FText display string at that address |
| `ue combat` | Combat bridge status |
| `ue buffs` | Buff snapshot |

`<filter>` matches a substring of the name or class (`*` disables filtering); pass `limit` and the `cursor` returned from the previous page to paginate.

### Memory reads (read-only)

| Command | Result |
| --- | --- |
| `read <address> <size>` | Reads up to `1048576` bytes and returns raw bytes plus decoded values |
| `chain <base> [offset ...]` | Dereferences step by step with offsets (up to 64) and returns the final address |
| `ptr <address>` | Reads a single pointer value |
| `f32 <address> [count]` | Reads 32-bit floats (`count` defaults to `3`) |
| `f64 <address> [count]` | Reads 64-bit floats (`count` defaults to `3`) |
| `rip <instruction> <disp_offset> <instruction_size>` | Computes a RIP-relative instruction's target address, plus the pointer stored there if readable |
| `snapshot [filename]` | Writes a JSON snapshot to the `Anomaly` directory |

### Memory modification (dangerous — debugging only)

| Command | Result |
| --- | --- |
| `write <address> <hex bytes>` | Writes to an existing writable page and returns the original bytes |
| `patch <address> <hex bytes>` | Temporarily switches to RWX, writes, flushes the instruction cache, and restores protection |
| `protect <address> <size> <r\|rw\|x\|rx\|rwx>` | Changes page protection and returns the previous protection |
| `alloc <size> [protection]` | Allocates virtual memory in the target process (up to `268435456` bytes, default `rw`) |
| `free <address>` | Frees a region returned by `alloc` |

> [!TIP]
> `anomaly-cli.exe --help` prints the same grammar and exit codes as this page. The live `help` response from the Runtime is always authoritative for the exact command list.

## Advanced: calling the JSON protocol directly

Custom pipe clients can send versioned JSON requests instead of the single-line text format used by `anomaly-cli.exe`:

```json
{"protocol":"anomaly.diagnostics","version":1,"type":"request","id":"status-1","command":"status"}
```

Responses include `protocol`, `version`, `type`, `id`, and `ok`, with success payloads in `result` and errors in `error` (carrying a stable `code` and `message`). The Runtime fields in `status` cover service, plugin, and resource diagnostics and follow the current version's output.

> [!NOTE]
> This pipe protocol is for **diagnostics** only, not plugin-to-plugin IPC. Plugins should use [`anomaly.ipc`](../api-reference/ipc.md).

## Related

- [NTE Build Profile](nte-profiles.md) — `ue` depends on the active Profile
- [Troubleshooting](troubleshooting.md) — pipe connection or command errors
