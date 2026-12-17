# Publishing third-party plugins

> [简体中文](../../developer-guide/plugin-distribution.md) · **English**

This page picks up where [Plugin development](plugin-development.md) leaves off: once your plugin builds and runs, here is how to publish it to Anomaly's **Plugins > Available** page.

Online distribution uses two JSON files — one on the publisher side and one on the consumer side:

```text
Publisher side
  pluginmaster.json                 plugin index listing versions and ZIP download URLs
  plugin ZIP                        contains manifest.json, plugin.dll, and assets
  icon                              optional, fetched directly via IconUrl

Consumer side
  Anomaly\plugin-repositories.json  lists one or more pluginmaster.json URLs
```

Publishers host `pluginmaster.json`; users add its URL in the UI and the Runtime saves it to `plugin-repositories.json`. The index, ZIPs, and icons are all served over HTTPS. They do not use the signed `repository.json` index used by Profiles, and they must not be packed as `.anomaly-package`.

## 1. Validate the package locally first

Assuming CMake placed the directory package at `build\package\MyPlugin`:

```powershell
anomaly-plugin validate .\build\package\MyPlugin
anomaly-plugin pack .\build\package\MyPlugin --output .\dist\packed
anomaly-test-host --plugin .\dist\packed\example.my-plugin --reload 10 --ticks 60
```

> [!NOTE]
> `anomaly-plugin` and `anomaly-test-host` are **source-built developer tools** compiled on demand from the Anomaly repository — they are not bundled in `Tools.zip` (see [Building from source · Tools package and source-only dev tools](building.md#tools-package-and-source-only-dev-tools)).

`anomaly-plugin pack` creates a directory named after the manifest ID and generates `package.sha256`. Its output is still a directory, not the ZIP used for online downloads. For build and TestHost details, see [Plugin development · Local development loop](plugin-development.md#8-local-development-loop).

## 2. Create the download ZIP

Zip the **contents** of the package directory — do not wrap the outer folder inside the archive:

```powershell
$Packed = '.\dist\packed\example.my-plugin'
$Zip = '.\dist\example.my-plugin-1.2.0.zip'
Compress-Archive -Path "$Packed\*" -DestinationPath $Zip -Force
```

The root of the ZIP must look like this:

```text
manifest.json
plugin.dll
package.sha256
assets\               optional
locales\              optional
profile\              optional
other native DLLs     optional
```

Wrapping an extra top-level folder makes the archive uninstallable because `manifest.json` is no longer at the root:

```text
example.my-plugin\    <- wrong: do not add this outer folder
  manifest.json
  plugin.dll
```

Double-check `manifest.json` before publishing:
- `id` is a stable dotted lowercase ID — never rename it across releases.
- `version` is valid SemVer and matches the release you are publishing.
- `games` includes `nte`, and `api.major` matches the target Runtime.
- `entry` points to a DLL that exists in the ZIP.
- `license`, dependencies, services, and capabilities are complete.

## 3. Write pluginmaster.json

The root of `pluginmaster.json` must be a JSON array, typically with one current entry per plugin ID:

```json
[
  {
    "Name": "My Plugin",
    "InternalName": "example.my-plugin",
    "Version": "1.2.0",
    "Author": "Example Author",
    "Punchline": "Shows one useful piece of information in game.",
    "Description": "Explain what problem the plugin solves, how to use it, and any known limitations.",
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

Field names are case-sensitive; comments and trailing commas are not allowed. For multiple plugins in one catalog, append more objects to the same array rather than wrapping the root in a `plugins` key. See the [Anomaly Plugin Template's `pluginmaster.json`](https://raw.githubusercontent.com/AnomalyNTE/Anomaly-Plugin-Template/main/pluginmaster.json) for a live example readable by the Runtime.

### Required fields

| Field | Requirement |
| --- | --- |
| `Name` | User-facing plugin name; must not be empty |
| `InternalName` | Must match `id` in `manifest.json` exactly |
| `Version` | Must match `version` in `manifest.json` exactly and be valid SemVer |
| `DownloadLinkInstall` | Direct HTTPS URL to the plugin ZIP |

### Recommended fields

| Field | Purpose |
| --- | --- |
| `Author` | Author or maintainer |
| `Punchline` | Short one-line catalog summary |
| `Description` | Full feature summary, usage, and known limitations |
| `Games` | Currently `["nte"]`; used for pre-download compatibility filtering |
| `ApiMajor` | Currently `1`; used for pre-download compatibility filtering |
| `Tags` | Short category tags |
| `RepoUrl` | Source repository, issue tracker, or homepage |
| `IconUrl` | Direct HTTPS URL to the plugin icon |
| `AcceptsFeedback` | Whether the plugin accepts user feedback |

The parser also accepts `DownloadLinkUpdate`. Both installs and updates currently download from `DownloadLinkInstall`, so you may omit `DownloadLinkUpdate` or keep it identical.

Entries missing required fields are skipped; if the file is not a valid JSON array, the entire source fails to refresh. See [`include/anomaly/plugin_list.hpp`](../../../include/anomaly/plugin_list.hpp) for the exact field contract.

### Alignment with manifest.json

Identity, version, and API major version are verified on install; keep game compatibility aligned too:

| `pluginmaster.json` | `manifest.json` / artifact | Requirement |
| --- | --- | --- |
| `InternalName` | `id` | Must match exactly |
| `Version` | `version` | Must match exactly (SemVer) |
| `Games` | `games` | Both should include the target game (currently `nte`) |
| `ApiMajor` | `api.major` | Should match and align with the target Runtime's Plugin API major version |
| `DownloadLinkInstall` | published ZIP | Must be a direct HTTPS URL to that version's ZIP |

`Name`, `Author`, and description fields drive catalog display; after installation, the packaged `manifest.json` is authoritative. When bumping a version, update the manifest `version`, catalog `Version`, and ZIP URL together.

## 4. Host the online plugin source

Host the index in a GitHub repository, on GitHub Pages, or on any HTTPS static host serving raw files directly. On GitHub, a clean split looks like:

```text
example/anomaly-plugins
  pluginmaster.json       committed to the default branch at a stable URL
  assets/my-plugin.png    optional icon

example/my-plugin
  Releases/v1.2.0
    example.my-plugin-1.2.0.zip
```

Always use raw content or direct download URLs:

| Purpose | Example URL |
| --- | --- |
| Plugin source | `https://raw.githubusercontent.com/example/anomaly-plugins/main/pluginmaster.json` |
| Icon | `https://raw.githubusercontent.com/example/anomaly-plugins/main/assets/my-plugin.png` |
| Plugin ZIP | `https://github.com/example/my-plugin/releases/download/v1.2.0/example.my-plugin-1.2.0.zip` |
| Homepage | `https://github.com/example/my-plugin` |

Do not use `https://github.com/example/anomaly-plugins/blob/main/pluginmaster.json` — that returns HTML, not raw JSON. Likewise, point `DownloadLinkInstall` at the Release asset download URL, not the Release HTML page.

After uploading, verify from the public URL that the index parses, your entry is present, and the download extracts cleanly:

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

The final line must print `True`. Run `anomaly-plugin validate` on the extracted folder to catch both manifest and layout issues at once.

## 5. Configure the Runtime to use the source

On the user side, open **Plugins > Third-party plugins**, click **Add source**, paste the HTTPS URL of `pluginmaster.json`, and apply. The Runtime writes the equivalent `Anomaly\plugin-repositories.json`:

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

| Field | Meaning |
| --- | --- |
| `schemaVersion` | Always `1` |
| `enabled` | Master switch for third-party plugins; `false` disables all source refreshes |
| `allowInsecureSources` | Keep `false` for public use; set `true` only during local `file://` testing |
| `repositories` | List of plugin sources, each with its URL and per-source toggle |
| `repositories[].url` | Direct HTTPS URL of `pluginmaster.json` |
| `repositories[].enabled` | Whether to refresh this source |

Add more objects to `repositories` for multiple sources. Return to **Plugins > Available** and refresh — never copy `pluginmaster.json` into the Runtime folder, and never put plugin sources in `repository.json`.

## 6. Release checklist (in order)

1. Bump `manifest.json` version and build the Release package.
2. Run `anomaly-plugin validate` and `anomaly-test-host`.
3. Build the ZIP and verify its root layout.
4. Upload the ZIP to an immutable versioned URL (such as a GitHub Release asset).
5. Download it in a browser to confirm it serves the ZIP rather than a login or HTML error page.
6. Update `pluginmaster.json` with the new version and URL last.

Uploading the ZIP before editing the index prevents users from seeing an update before the download exists. Never overwrite an existing versioned URL — immutable URLs make troubleshooting straightforward and keep versions unambiguous.

## 7. Test a plugin source locally (`file://`)

`file://` is strictly for controlled local testing. Quit the game first, then temporarily edit `Anomaly\plugin-repositories.json`:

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

`DownloadLinkInstall` in your local `pluginmaster.json` can also point to `file:///C:/.../plugin.zip`. Restart the Runtime, refresh **Plugins > Available**, and exercise install, enable, update, and uninstall. Set `allowInsecureSources` back to `false` afterward; all public distribution must use HTTPS.

## 8. What the installer checks

When a user clicks install, the Runtime:

1. Downloads the ZIP and enforces archive and extracted-size limits.
2. Rejects unsafe ZIP paths (absolute paths, `..` traversal, case-colliding targets).
3. Parses `manifest.json` at the ZIP root.
4. Verifies plugin ID, version, game, and Plugin API compatibility.
5. Confirms the entry DLL exists inside the package.
6. Swaps out the old version via staging and backup directories, preserving the previous install on failure.

These are format and consistency checks, not a security audit. Flat `pluginmaster.json` sources currently have no publisher signatures and do not verify `package.sha256`. Publishers should secure their catalog repository, publish immutable Release assets, and share source code and release notes so users can verify provenance.

## Common publishing issues

| Symptom | What to check first |
| --- | --- |
| Plugin missing from "Available" | Is `pluginmaster.json` a JSON array? Are all four required fields present? Are ID and version valid? |
| Entire source fails to refresh | Does the URL serve raw JSON (not a GitHub `blob` page, login wall, or 404 HTML)? Any comments, trailing commas, or wrong nesting? |
| Plugin marked incompatible | Do `Games` and `ApiMajor` match both the manifest and target Runtime? |
| Install fails after download | Does `DownloadLinkInstall` serve the ZIP directly? Is `manifest.json` at the ZIP root? Do ID, version, and entry DLL match? |
| New version missing from "Updates" | Is the new `Version` strictly higher than the installed version? Were both catalog and manifest updated? |
| Local `file://` rejected | Is `allowInsecureSources` enabled? Do both the index and ZIP use full `file:///` URIs? |

## Related

- [Plugin development](plugin-development.md)
- [Manifest and capabilities](../api-reference/manifest-and-capabilities.md)
- [Third-party plugins user guide](../user-guide/third-party-plugins.md)
- [Configuration reference](../user-guide/configuration.md)
